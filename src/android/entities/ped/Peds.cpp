#include "entities/ped/Peds.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <strings.h>

#include "common/api/protocol/PedWire.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::peds {

namespace {

using game::Cmd;
using game::CVector;
using game::Field;
using proto::WirePedState;

// the mobile CPed (aml-psdk 2.10 for arm64 = 2.11.311's code, 22.11.2026)
constexpr int kMatrix = 0x18, kPlacement = 0x08, kArea = 0x4B, kMoveSpeed = 0x68, kMoveState = 0x550;
constexpr int kFlags1 = 0x585, kFlags3 = 0x587;  // bInVehicle 1; bIsDucking 4
constexpr int kHealth = 0x6AC, kArmour = 0x6B4, kRotation = 0x6C4, kPedVehicle = 0x708, kPedType = 0x720;
constexpr int kWeapons = 0x730, kWeaponSize = 0x20, kWeaponSlot = 0x8DC;
constexpr int kCarDriver = 0x5A0, kCarPassengers = 0x5A8, kCarMaxPassengers = 0x5EC;
constexpr uint64_t kCarTaskGraceMs = 6000;  // the copy's own walk to the door and in, or out, before a warp (the PC's)
constexpr int kModel = 0x32, kPlayerData = 0x540, kFlags2 = 0x588;  // CPed::m_pPlayerData; bFadeOut 8 (the PC's 0x470)
constexpr float kShownWithin = 120.0f;
// ours within this of another player are announced, beyond the second they go from its game (the PC's SyncIn, SyncOut;
// in a car the phone's vehicle range, so a car is never seen there without its driver)
constexpr float kFootIn = 120.0f, kFootOut = 150.0f, kCarIn = 120.0f, kCarOut = 160.0f;
constexpr int kSpecialFirst = 290, kSpecialLast = 299;  // special characters: their slot filled by the name sent
// G_DAMAGE's kinds (the PC's Damage.cpp)
// KILLED_BY_YOU: the receiver's hit killed the sender's person (piece: a headshot); GANG_KILL: a partner killed an enemy
// gang member (weapon: its ped type) for the host's gang wars; TARGET_PED_BY_CAR: a car of the sender's ran it down (a
// u16 of the car follows, as TARGET_PED_BY_PED's attacker)
enum : uint8_t { TARGET_PED = 1, TARGET_VEHICLE = 2, TARGET_PLAYER = 3, TARGET_PLAYER_BY_PLAYER = 4, KILLED_BY_YOU = 5, GANG_KILL = 6,
                 TARGET_PED_BY_PED = 7, TARGET_PED_BY_CAR = 8 };
constexpr int WEAPON_LAST_MELEE = 15, WEAPON_PISTOL = 22, WEAPON_SNIPERRIFLE = 34, WEAPON_MINIGUN = 38, WEAPON_SPRAYCAN = 41,
              WEAPON_EXTINGUISHER = 42, WEAPON_RAMMEDBYCAR = 49, WEAPON_RUNOVERBYCAR = 50, WEAPON_EXPLOSION = 51,
              WEAPON_UZI_DRIVEBY = 52;
constexpr int PED_TYPE_COP = 6, PED_TYPE_GANG1 = 7, PED_TYPE_GANG3 = 9, PED_TYPE_MEDIC = 18, PED_TYPE_FIREMAN = 19;
constexpr int kMoney = 0x932;  // CPed::m_nMoneyCount, uint16 (CPed::CreateDeadPedMoney of this build)
// CPed::m_pIntelligence (CCam::Process_AimWeapon reads [ped+0x538]); CWeapon::m_nAmmoInClip
constexpr int kIntelligence = 0x538, kWeaponClip = 0x08;
// CTaskSimpleUseGun of the arm64 build (its constructor): m_pTarget 0x28, m_vecTarget 0x30
constexpr int kGunTarget = 0x28, kGunTargetAt = 0x30;
// CTaskSimpleGangDriveBy of the arm64 build (its constructor): m_nFrequencyPercentage 0x1B, m_nAttackTimer 0x1E,
// m_pTargetEntity 0x48, m_vecCoords 0x50 (the PC's 0x13, 0x16, 0x34, 0x38)
constexpr int TASK_SIMPLE_GANG_DRIVEBY = 1022;
constexpr int kDriveByRate = 0x1B, kDriveByTimer = 0x1E, kDriveByTarget = 0x48, kDriveByAt = 0x50;
// its "no line of sight to the target" (1 from the constructor; LineOfSightClearForAttack 0x62062C, REA)
constexpr int kDriveByNoSight = 0x24;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void* (*WeaponInfo)(int, int8_t) = nullptr;
void* (*GetTaskUseGun)(void*) = nullptr;  // CPedIntelligence::GetTaskUseGun
void* (*FindActiveTask)(void*, int) = nullptr;     // CTaskManager::FindActiveTaskByType
void (*ClearTasks)(void*, bool, bool) = nullptr;  // CPedIntelligence::ClearTasks(primary, secondary)
bool (*o_damageEvent)(void*, void*, int, int, int, int) = nullptr;  // CWeapon::GenerateDamageEvent (hooked below)

void* DriveByTask(void* ped) {
    void* intel = Field<void*>(ped, kIntelligence);
    return intel && FindActiveTask ? FindActiveTask((uint8_t*)intel + 8, TASK_SIMPLE_GANG_DRIVEBY) : nullptr;  // its tasks at +8
}
int CurrentWeapon(void* ped) {
    int slot = Field<int8_t>(ped, kWeaponSlot);
    return slot >= 0 && slot < 13 ? Field<int32_t>(ped, kWeapons + slot * kWeaponSize) : 0;
}

struct NetPed {
    uint16_t id = 0, model = 0;
    uint8_t owner = 0, type = 4;
    int handle = -1;
    WirePedState st;
    uint64_t recvMs = 0, taskMs = 0, sentMs = 0, warpMs = 0;
    CVector taskTarget{};
    int taskMode = 0, weapon = 0;
    std::string special;  // a special character's file name (models 290-299)
    // a copy's gun task (1 aims, 2 fires) and what it was given; ours: the clip, to see its shots
    int gunMode = 0, gunTargetHandle = -1, lastClip = -1, lastWeapon = 0;
    CVector gunTarget{};
    uint64_t gunTaskMs = 0, lastShotMs = 0;
    // handed by its owner to a third game a moment ago: kept for that game's announcement (TakeHanded), until then
    uint64_t handedUntil = 0;
    uint8_t handedTo = 0xFF;
    uint64_t askedMs = 0;  // we asked its owner for it (AskForTheirs)
    // its owner's action animation on it (the PC's): the one shown (an overlay or the full-body one) and the full-body one
    // under it (the stance a punch plays over), of this ped (made again: shown again); its time (going back: a restart)
    void* animPed = nullptr;
    int animBlock = -1, baseBlock = -1;
    uint32_t animKey = 0, baseKey = 0;
    float animTime = 0.0f;
    bool animFull = false;  // a full-body action holds it: no walking tasks, its place kept by hand
    // the car its enter task walks it to, since when; its leave task's time; its body moved after its owner's (the PC's)
    uint16_t enterVeh = 0;
    uint64_t enterTaskMs = 0, leaveTaskMs = 0, corpseMs = 0;
    bool hanging = false;  // in the air in its game (a fall): held there, not dropped and put back up
    int ropeHandle = -1;   // the copy (its script handle) that went down a SWAT rope of its own, until both are down
    float ropeTop = 0.0f;  // the height that rope hangs from
    // our player's last hit on the copy (its loot falls here if it dies of it), our car's last knock of it (the PC's)
    uint64_t lastHitMs = 0, lastRamMs = 0;
    uint8_t hitWeapon = 0, hitPiece = 0, hitDir = 0;
    bool dying = false;  // dying here of our hit: the damage hook lets it through
    uint64_t duckMs = 0;  // its crouch last changed
    uint64_t jackWaitMs = 0;  // a player's jack here pulls it out of its car: since when it waits for that (the PC's)
    uint64_t unshownSince = 0;  // alive in its owner's game, not made here since then (Unshown)
    bool unshownTold = false;
    int blip = 0;  // a gang war's attacker: on our radar as on its owner's
};

// a bullet or a blow: the shooter's game sees where it hits (the PC's IsDirect)
bool IsDirect(int weapon) {
    return weapon <= WEAPON_LAST_MELEE || (weapon >= WEAPON_PISTOL && weapon <= WEAPON_SNIPERRIFLE) || weapon == WEAPON_MINIGUN ||
           weapon == WEAPON_UZI_DRIVEBY;
}
bool IsCollision(int weapon) { return weapon == WEAPON_RAMMEDBYCAR || weapon == WEAPON_RUNOVERBYCAR; }

std::map<uint16_t, NetPed> g_byId;
std::map<uint16_t, uint8_t> g_hitBy;  // our person's net id: the player whose hit reached it last
int g_decisions = -1;
uint16_t g_nextId = 1;

uint8_t MyId() { return net::Net().MyId(); }
bool Ours(const NetPed& np) { return np.owner == MyId(); }
void* PedOf(const NetPed& np) { return np.handle >= 0 ? GetPed(np.handle) : nullptr; }
CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, kPlacement);
}
bool InCar(void* ped) { return (Field<uint8_t>(ped, kFlags1) & 1) && Field<void*>(ped, kPedVehicle); }
// The people an interior brings (InteriorGroup_c::SetupPeds: a police station's officers, a shop's customers) keep area 0
// inside: they count as in the interior of a player near them, ours or another's (the owner who walked out took them out
// with it: they vanished for the player who stayed inside). Interiors lie high above the map; a few stand at street level
// (the Atrium, the Lil' Probe Inn), whose street people stay outside (the PC's AreaOf).
int8_t AreaOf(void* ped) {
    if (int8_t area = game::TrueArea(ped)) return area;
    CVector p = PosOf(ped);
    // A script that shows an interior by SET_AREA_VISIBLE alone leaves its people in area 0 as it leaves our CJ (HEIST2's
    // dam hall, at street level): near us they are in the interior we tell the others (PlayerArea). Counted as outside,
    // the dam's guards never went to the partner moved into the hall (the PC's, 07.12).
    if (void* me = FindPlayerPed(-1); me && Field<int8_t>(me, kArea) == 0)
        if (int8_t shown = game::PlayerArea(me); shown != 0) {
            CVector m = PosOf(me);
            if (std::hypot(p.x - m.x, p.y - m.y, p.z - m.z) < 150.0f) return shown;
        }
    return p.z < 500.0f ? 0 : players::InteriorNear(p.x, p.y, p.z, 80.0f);
}
uint8_t Byte(float v) { return v <= 0.0f ? 0 : v < 1.0f ? 1 : v > 255.0f ? 255 : (uint8_t)v; }

NetPed* FindByPed(void* ped) {
    if (!ped) return nullptr;
    for (auto& [id, np] : g_byId)
        if (np.handle >= 0 && GetPed(np.handle) == ped) return &np;
    return nullptr;
}

// What a script other than the host's story mission makes, the same script makes in the other game for its own player
// (Ammu-Nation's seller, the range's shooters, a casino's dealers, the gym's boxers, an airport's guard): announced as
// well, each player saw two of everyone on the same spots (the PC's HookSetCharCreatedBy and MarkLocal). Each game keeps
// its own: a mission's person (CPed::SetCharCreatedBy 2) a script of the game makes (CurrentScript, not a command of
// ours) that is not the story mission we send (as the host) nor Big Smoke's courier (BCESAR2, BCESAR3, as the host); a
// burglary house's resident (InteriorManager_c::GetPedsInteriorGroup) outside the host's story mission. A side job's
// (its script's m_bIsMission 0x12C: a taxi fare, the vigilante's criminals) is shown out in the street, the gym's opponent
// in its ring; a girlfriend's (GF*) wherever she is, and a game that has her itself shows no copy of her (OwnGirl).
}  // namespace
// the header's (app sets them): out of the anonymous namespace, else the mod refers to symbols nobody defines and the
// loader refuses it (23.11)
bool (*missionSending)() = nullptr;
bool (*hostStoryRuns)() = nullptr;
namespace {
struct Local {
    bool sideJob = false, inCarToo = false;
};
std::map<int, Local> g_local;  // by handle
std::set<int> g_hiddenTwins;
void (*o_setCreatedBy)(void*, uint8_t) = nullptr;
void* (*PedsInteriorGroup)(void*, void*) = nullptr;  // InteriorManager_c::GetPedsInteriorGroup
void* g_interiorMan = nullptr;
int (*GetPedRefFn)(void*) = nullptr;

// Another character into a special slot a copy wears (a cutscene, a mission): CStreaming::RequestSpecialModel deletes the
// slot's model while the copy still has it on. The copies of the others' people in it go (made again in a slot of their
// own), the players' copies go back to CJ first and get their look again (the PC's MakeWay); the slot is the game's now.
void (*o_requestSpecial)(int, const char*, int) = nullptr;
void Delete(NetPed& np);
void H_requestSpecial(int model, const char* name, int flags) {
    game::SpecialNamed(model, name);  // for the others: our person in that slot goes out by this name (Announce)
    if (name && model >= kSpecialFirst && model <= kSpecialLast && !game::SpecialHolds(model, name)) {
        game::SpecialTaken(model);
        for (auto& [id, np] : g_byId)
            if (void* p = !Ours(np) ? PedOf(np) : nullptr; p && Field<int16_t>(p, 0x32) == model) {
                Delete(np);
                LOGI("Copy %04X makes way: its special slot %d takes %s", id, model, name);
            }
        players::MakeWayFor(model);
    }
    o_requestSpecial(model, name, flags);
}

// Every task a script gives takes one of 128 records (CPedScriptedTaskRecord::ms_scriptedTasks, 0x28 bytes each here:
// the opcode 0, the event 0x08, the task 0x10, the ped 0x18) until the ped is done with it; the copies get theirs by
// our commands too. With all of them taken the game writes the new one in front of the array and crashes later (the PC's
// HookGetVacantSlot). Then finished records go first (CPedScriptedTaskRecord::Process); failing that, the first one goes
// (a script may see that ped's task as over) and the log tells which commands hold them.
int (*o_vacantSlot)() = nullptr;
void (*TaskRecordsProcess)() = nullptr;
void (*TaskRecordFlush)(void*) = nullptr;
uint8_t* g_taskRecords = nullptr;
int H_vacantSlot() {
    int i = o_vacantSlot();
    if (i >= 0 || !g_taskRecords || !TaskRecordsProcess || !TaskRecordFlush) return i;
    TaskRecordsProcess();
    if ((i = o_vacantSlot()) >= 0) return i;
    static uint64_t loggedAt = 0;
    if (NowMs() - loggedAt > 10000) {
        loggedAt = NowMs();
        std::map<int, int> byOpcode;
        int copies = 0;
        for (int k = 0; k < 128; ++k) {
            const uint8_t* r = g_taskRecords + k * 0x28;
            ++byOpcode[Field<int32_t>(r, 0x00) & 0xFFFF];
            if (void* p = Field<void*>(r, 0x18); p && FindByPed(p) && !Ours(*FindByPed(p))) ++copies;
        }
        std::string s;
        for (auto& [op, n] : byOpcode) s += Format(" %04X:%d", op, n);
        LOGW("All 128 scripted task records are taken (%d by copies), by opcode:%s", copies, s.c_str());
    }
    TaskRecordFlush(g_taskRecords);  // CPedScriptedTaskRecordData::Flush of the first
    return 0;
}

}  // namespace

// A task given by script that the ped has not taken up yet: its event waits (a ped the game does not process now, out
// where its collision is not loaded). Another one would only take another record: the copies of the host's people did
// that every 250 ms, and all 128 were theirs within half a minute (25.11.2026, two players' logs), so each mission task
// after them took the first record away from someone (the PC's TaskPending).
bool TaskPending(void* ped) {
    if (!g_taskRecords || !ped) return false;
    for (int k = 0; k < 128; ++k) {
        const uint8_t* r = g_taskRecords + k * 0x28;
        if (Field<void*>(r, 0x18) == ped && Field<void*>(r, 0x08)) return true;  // m_ped, m_event
    }
    return false;
}

namespace {

// A gang war's start or end gives every gang member in the pool but Grove a task (CGangWars::TellGangMembersTo): the copies
// of the other games' gangsters among them got one of their own beside their owner's. They are civilians for it (the
// PC's HookTellGangMembersTo).
void (*o_tellGang)(int) = nullptr;
void H_tellGang(int ending) {
    std::vector<std::pair<void*, int32_t>> copies;
    for (auto& [id, np] : g_byId)
        if (void* p = !Ours(np) ? PedOf(np) : nullptr; p && Field<int32_t>(p, kPedType) != 4) {
            copies.push_back({p, Field<int32_t>(p, kPedType)});
            Field<int32_t>(p, kPedType) = 4;  // PED_TYPE_CIVMALE
        }
    o_tellGang(ending);
    for (auto& [p, type] : copies) Field<int32_t>(p, kPedType) = type;
}

void MarkLocal(void* ped, bool sideJob, bool inCarToo) {
    int h = GetPedRefFn ? GetPedRefFn(ped) : -1;
    if (h < 0) return;
    g_local[h] = {sideJob, inCarToo};
    void* s = game::CurrentScript();
    LOGD("Ped %d (model %d) made by %.8s stays this game's", h, (int)Field<int16_t>(ped, 0x32), s ? (const char*)s + 0x10 : "a house");
}

void H_setCreatedBy(void* ped, uint8_t by) {
    o_setCreatedBy(ped, by);
    if (by != 2 || !ped) return;  // PED_MISSION
    void* s = game::CurrentScript();
    bool storyRuns = hostStoryRuns && hostStoryRuns();
    if (!storyRuns && PedsInteriorGroup && g_interiorMan && PedsInteriorGroup(g_interiorMan, ped)) {
        MarkLocal(ped, false, false);
        return;
    }
    if (!s || game::OwnCommandRunning()) return;
    const char* name = (const char*)s + 0x10;
    bool mission = Field<uint8_t>(s, 0x12C) != 0;  // m_bIsMission
    bool story = mission && net::Net().IsHost() && missionSending && missionSending();
    bool courier = net::Net().IsHost() && (!strncasecmp(name, "bcesar2", 8) || !strncasecmp(name, "bcesar3", 8));
    if (story || courier) return;
    MarkLocal(ped, mission, !strncasecmp(name, "gf", 2));
}

bool LocalGirl(int model) {
    for (auto& [h, l] : g_local)
        if (void* p = l.inCarToo ? GetPed(h) : nullptr; p && Field<int16_t>(p, 0x32) == model && Field<float>(p, kHealth) > 0.0f) return true;
    return false;
}

// our gym's opponent in the ring (GYMLS, GYMSF, GYMLV): fighting our player (TASK_COMPLEX_KILL_PED_ON_FOOT) close by
bool GymOpponent(void* ped, void* me) {
    static auto* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    bool gym = false;
    for (void* s = active ? *active : nullptr; s && !gym; s = Field<void*>(s, 0x00))
        gym = Field<uint8_t>(s, 0x12C) && !strncasecmp((const char*)s + 0x10, "gym", 3);
    if (!gym || !me) return false;
    void* intel = Field<void*>(ped, 0x538);
    CVector a = PosOf(ped), b = PosOf(me);
    return intel && FindActiveTask && FindActiveTask((uint8_t*)intel + 8, 1000) &&
           (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z) < 8.0f * 8.0f;
}

// "Ryder": the host's JFUD deletes the pizzeria's cashier for the mission, which puts its own one 0.9 m away, and ours
// stood calm beside the copy: two people in one place (the PC's 28.10). Our local one is hidden while a copy of the host's
// mission person (a mission type, 24 and on) of its model stands on it, shown again when they part (HideTwins).
void HideTwins() {
    for (auto it = g_hiddenTwins.begin(); it != g_hiddenTwins.end();) it = g_local.count(*it) ? std::next(it) : g_hiddenTwins.erase(it);
    bool mission = !net::Net().IsHost() && hostStoryRuns && hostStoryRuns();
    for (auto& [h, l] : g_local) {
        void* own = GetPed(h);
        if (!own || l.sideJob) continue;
        bool twin = false;
        CVector p = PosOf(own);
        for (auto& [id, np] : g_byId) {
            void* c = mission && np.owner == net::Net().HostId() && np.type >= 24 ? PedOf(np) : nullptr;
            if (!c || Field<int16_t>(c, 0x32) != Field<int16_t>(own, 0x32)) continue;
            CVector q = PosOf(c);
            twin = twin || (q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y) + (q.z - p.z) * (q.z - p.z) < 1.5f * 1.5f;
        }
        if (twin == (g_hiddenTwins.count(h) != 0)) continue;
        if (twin) {
            Field<uint64_t>(own, 0x28) &= ~(uint64_t)0x80;  // CEntity::bIsVisible
            g_hiddenTwins.insert(h);
            LOGI("Ped %d (model %d) of this game hidden: a copy of the host's mission person stands on it", h, (int)Field<int16_t>(own, 0x32));
        } else {
            Field<uint64_t>(own, 0x28) |= 0x80;
            g_hiddenTwins.erase(h);
        }
    }
}

// The game keeps its ped pool only 8 short of full (CPopulation::RemovePedsIfThePoolGetsFull): with a crowd a game sat
// between that and our reserve, a copy waited for good, and CREATE_CHAR of a full pool gives the game's constructor no
// ped. The other game's passers-by leave room for its mission's people (the PC's: the soldiers of "Robbing Uncle Sam",
// announced last, never came): a copy takes the place of our own random ped the other game has no copy of, out of view,
// the farthest (FreeRandomPed), or a mission's person's of a copy of the other game's passers-by (EvictRandomCopy).
constexpr int kKeepPeds = 12;
bool FreeRandomPed(void* me) {
    static auto canDelete = game::Fn<bool (*)(void*)>("_ZN4CPed12CanBeDeletedEv");
    static auto onScreen = game::Fn<bool (*)(void*)>("_ZN7CEntity14GetIsOnScreenEv");
    static auto removePed = game::Fn<void (*)(void*)>("_ZN11CPopulation9RemovePedEP4CPed");
    if (!me || !canDelete || !onScreen || !removePed) return false;
    void* far = nullptr;
    float farD = 0.0f;
    CVector mine = PosOf(me);
    for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
        void* p = GetPed(h);
        if (!p || p == me || Field<void*>(p, kPlayerData) || players::CopyOf(p) >= 0 || InCar(p) || Field<uint8_t>(p, 0x548) != 1 ||  // m_nCreatedBy: the game's
            FindByPed(p) || !canDelete(p) || onScreen(p))
            continue;
        CVector q = PosOf(p);
        if (float d = std::hypot(q.x - mine.x, q.y - mine.y); d > farD) farD = d, far = p;
    }
    if (!far) return false;
    LOGD("Ped pool full: our passer-by %.0f m away makes room for a copy", farD);
    removePed(far);
    return true;
}
void Delete(NetPed& np);
bool EvictRandomCopy(void* me) {
    static auto onScreen = game::Fn<bool (*)(void*)>("_ZN7CEntity14GetIsOnScreenEv");
    if (!me || !onScreen) return false;
    NetPed* far = nullptr;
    float farD = 0.0f;
    CVector mine = PosOf(me);
    for (auto& [id, np] : g_byId) {
        void* p = !Ours(np) ? PedOf(np) : nullptr;
        if (!p || np.type >= 24 || (np.model >= kSpecialFirst && np.model <= kSpecialLast) || InCar(p) || onScreen(p)) continue;
        CVector q = PosOf(p);
        if (float d = std::hypot(q.x - mine.x, q.y - mine.y); d > farD) farD = d, far = &np;
    }
    if (!far) return false;
    LOGD("Ped pool full: the copy %04X %.0f m away makes room for a mission's", far->id, farD);
    Delete(*far);
    return true;
}

// One alive in its owner's game and not made here for 5 s: why, once, for the first 30 of a session (the PC's
// NoteUnshown: the partner of "Robbing Uncle Sam" saw none of the soldiers on Ryder, and the counts could not tell why)
int g_unshownTold = 0;
bool Unshown(NetPed& np, const char* why) {
    uint64_t now = NowMs();
    if (!np.unshownSince) np.unshownSince = now;
    if (np.unshownTold || now - np.unshownSince < 5000 || g_unshownTold >= 30) return false;
    np.unshownTold = true;
    ++g_unshownTold;
    LOGI("Ped %04X of player %d (model %d, type %d) not shown for 5 s: %s", np.id, np.owner, np.model, np.type, why);
    return false;
}

bool Spawn(NetPed& np) {
    void* me = FindPlayerPed(-1);
    const auto& p = np.st.pos;
    if (!me) return false;
    CVector mine = PosOf(me);
    bool inCar = np.st.flags & WirePedState::F_IN_VEHICLE;
    if (!inCar && std::hypot(p.x - mine.x, p.y - mine.y) > kShownWithin) return false;
    if (inCar && !vehicles::VehicleOf(np.st.vehNetId)) return Unshown(np, "its vehicle is not here");  // made in its seat then
    bool special = np.model >= kSpecialFirst && np.model <= kSpecialLast;
    if (LocalGirl(np.model)) return false;  // ours of her is here: no copy (OwnGirl)
    // a special character in the slot of this game that holds it or a free one (its owner's number may be our script's)
    int model = special ? game::SpecialModelFor(np.special.c_str()) : np.model;
    // a person's model in this game (CModelInfo of type 7, the PC's IsPedModel): another player's mod numbers its own
    // people, and a number this game gives a car or a thing made a person of it
    if (!special && game::ModelType(model) != 7) return Unshown(np, "a model this game has no person of (another player's mods)");
    if (special ? model < 0 : !game::ModelReady(model))
        return Unshown(np, special ? "a special character's model (no slot here)" : "its model is not in memory yet or not in this game");
    bool missionPed = np.type >= 24 || special;  // PED_TYPE_MISSION1 on
    if (!game::PoolRoom("_ZN6CPools11ms_pPedPoolE", missionPed ? kKeepPeds : kKeepPeds + 6) && !FreeRandomPed(me) &&
        !(missionPed && EvictRandomCopy(me)))
        return Unshown(np, "the ped pool is full");
    if (g_decisions < 0) Cmd(0x060A).I(0).Out(&g_decisions).Run();  // LOAD_CHAR_DECISION_MAKER m_empty: its owner decides
    // Of its owner's type where the class stays a civilian's (CREATE_CHAR makes a CCivilianPed for all but cops, medics and
    // firemen, whose classes bring their own AI: a copy of a cop policed our player by itself): gang members, dealers,
    // criminals, hookers and bums keep theirs, so this game's gangs and theirs fight; a woman stays one, the rest are
    // civilian men (the PC's SpawnMirror). Taken over, a cop's copy is made a cop (HandleOwner).
    bool typed = (np.type >= 7 && np.type <= 17) || (np.type >= 20 && np.type <= 22);
    int type = typed ? np.type : np.type == 5 ? 5 : 4;
    Cmd(0x009A).I(type).I(model).F(p.x).F(p.y).F(p.z - 1.0f).Out(&np.handle).Run();  // CREATE_CHAR
    if (!special) game::ModelNotNeeded(model);
    else game::SpecialWorn(model);  // worn: its reference keeps it
    if (np.handle < 0 || !GetPed(np.handle)) {
        np.handle = -1;
        return Unshown(np, "CREATE_CHAR made none");
    }
    np.unshownSince = 0, np.unshownTold = false;
    // bullets and blows reach the damage hook below (sent to its owner), the rest of this game's damage none
    Cmd(0x02AB).I(np.handle).I(0).I(1).I(1).I(1).I(0).Run();  // SET_CHAR_PROOFS
    // its loot falls in its owner's game, or here only when our player killed it (the PC's): a script's person drops its
    // weapons by itself, and both games had one
    Cmd(0x087E).I(np.handle).I(0).Run();  // SET_CHAR_DROPS_WEAPONS_WHEN_DEAD false
    if (g_decisions >= 0) Cmd(0x060B).I(np.handle).I(g_decisions).Run();
    Cmd(0x0173).I(np.handle).F(np.st.heading * 57.29578f).Run();  // SET_CHAR_HEADING
    np.weapon = 0;
    return true;
}

void Delete(NetPed& np) {
    void* ped = PedOf(np);
    if (ped) Cmd(0x009B).I(np.handle).Run();  // DELETE_CHAR (its blip goes with it)
    np.handle = -1, np.blip = 0;
}

// the gun in its owner's hands, its model loaded first
void HoldWeapon(NetPed& np) {
    int w = np.st.weapon;
    if (w == np.weapon || !WeaponInfo) return;
    if (w <= 0 || w > 46) {
        Cmd(0x048F).I(np.handle).Run();  // REMOVE_ALL_CHAR_WEAPONS
        np.weapon = w;
        return;
    }
    void* info = WeaponInfo(w, 1);
    if (!info) return;
    for (int model : {Field<int32_t>(info, 0x0C), Field<int32_t>(info, 0x10)})
        if (model > 0 && !game::ModelReady(model)) return;
    // 25000: a person's ammo from there on is never spent (CWeapon::Fire), its owner decides when it shoots (the PC's)
    Cmd(0x01B2).I(np.handle).I(w).I(25000).Run();  // GIVE_WEAPON_TO_CHAR
    Cmd(0x01B9).I(np.handle).I(w).Run();          // SET_CURRENT_CHAR_WEAPON
    np.weapon = w;
}

// what its owner aims at, here: our player, another player's copy or a person both games know; -1 a point
int AimHandle(const WirePedState& st) {
    if (st.aimKind == 1) {
        void* me = FindPlayerPed(-1);
        return st.aimId == MyId() ? (me ? GetPedRef(me) : -1) : players::HandleOf((uint8_t)st.aimId);
    }
    if (st.aimKind == 2)
        if (auto it = g_byId.find(st.aimId); it != g_byId.end() && PedOf(it->second)) return it->second.handle;
    return -1;
}

// In its seat: its drive-by as its owner's (the PC's). The game's gang drive-by task leans out, aims and fires at the
// owner's target; its shots are real here, as a copy's gunfire on foot. Another target, or no aim: seated again.
void DriveBy(NetPed& np, void* ped) {
    const WirePedState& st = np.st;
    bool aiming = (st.flags & WirePedState::F_AIMING) && st.weapon != 0;
    HoldDriveBy(ped, np.handle, st.weapon, aiming, st.flags & WirePedState::F_FIRING, aiming ? AimHandle(st) : -1,
                st.pos.x + st.aim.x, st.pos.y + st.aim.y, st.pos.z + st.aim.z, np.gunTargetHandle, np.gunTaskMs);
}

namespace anim = game::anim;
constexpr int kWalkGroup = 0x630;  // CPed::m_nAnimGroup (CPlayerPed::ReApplyMoveAnims)
constexpr int kAimRotation = 0x6C8;
void* ClumpOf(void* ped) { return ped ? Field<void*>(ped, 0x20) : nullptr; }
bool Doing(void* ped, int type) {
    void* intel = Field<void*>(ped, kIntelligence);  // its tasks at +8
    return intel && FindActiveTask && FindActiveTask((uint8_t*)intel + 8, type);
}
// that animation of that block playing on it (the PC's FindPlaying)
void* Playing(void* clump, int block, uint32_t key) {
    for (void* a = anim::First(clump); a; a = anim::Next(a)) {
        int b = -1;
        if (anim::Locate(anim::Hierarchy(a), b) && b == block && anim::NameKey(anim::Hierarchy(a)) == key) return a;
    }
    return nullptr;
}
// its place moved by hand on the ground it stands on (the PC's SetEntityPosition of a copy); z too when given
void PlaceAt(void* ped, float x, float y, const float* z = nullptr) {
    static auto updateRw = game::Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    auto* m = Field<uint8_t*>(ped, kMatrix);
    if (!m || !updateRw) return;
    auto& pos = *(CVector*)(m + 0x30);
    pos.x = x, pos.y = y;
    if (z) pos.z = *z;
    updateRw(ped);
}
void* TaskOf(void* ped, int type) {
    void* intel = Field<void*>(ped, kIntelligence);  // its tasks at +8
    return intel && FindActiveTask ? FindActiveTask((uint8_t*)intel + 8, type) : nullptr;
}
// A SWAT officer's rope (CTaskComplexUseSwatRope, 2.11.311: 0x30 bytes, its rope's id +0x18, how far down it he is
// +0x1C of 1; ControlSubTask 0x659E80, Clone 0x65AAD8), the PC's
constexpr int TASK_USE_SWAT_ROPE = 108, kRopeTaskSize = 0x30, kRopeTaskAlong = 0x1C;
constexpr float kRopeLength = 20.0f;  // the game's SWAT rope (CRopes::RegisterRope, type 8)
constexpr float kRopeFall = 4.0f;     // this near the ground a copy off its rope falls by itself (its task lets go at 3 m)
// "abseil": the pose on that rope, which nothing but its task plays
uint32_t AbseilKey() {
    static auto upperKey = game::Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
    static const uint32_t key = upperKey ? upperKey("abseil") : 0;
    return key;
}
bool OnRope(const WirePedState& st) {
    return !(st.flags & (WirePedState::F_DEAD | WirePedState::F_IN_VEHICLE)) && st.animBlockKey && st.animKey == AbseilKey();
}
// A player getting in at the wheel of this car here, ours or another's copy (the PC's PlayerGettingIn): the car its enter
// task goes to (CTaskComplexEnterCar and CTaskComplexEnterCarAsDriverTimed keep it at +0x18 in this build); the car's own
// count (CVehicle::m_nNumGettingIn 0x5E9, CTaskComplexEnterCar::SetVehicleFlags) starts only at the door.
bool PlayerGettingIn(void* car) {
    if (!car) return false;
    if (Field<uint8_t>(car, 0x5E9)) return true;
    auto entering = [car](void* p) {
        for (int t : {701, 713})  // TASK_COMPLEX_ENTER_CAR_AS_DRIVER, TASK_COMPLEX_ENTER_CAR_AS_DRIVER_TIMED
            if (void* task = p ? TaskOf(p, t) : nullptr; task && Field<void*>(task, 0x18) == car) return true;
        return false;
    };
    if (entering(FindPlayerPed(-1))) return true;
    for (auto& [id, peer] : net::Net().Peers()) {
        int h = id == net::Net().MyId() ? -1 : players::HandleOf(id);
        if (h >= 0 && entering(GetPed(h))) return true;
    }
    return false;
}
// The frame update of a ped's animations takes the first one without looking (the PC's crash in its velocity extraction,
// 0x4D1750), so a ped left with none crashes the game; the game's own people always keep a stance or a walk under the rest.
// A copy's action fades out when its owner's ends, while its move animation was held back (H_setMoveAnim) and the game
// starts one only when the move state changes: the PC's games crashed half a second after a mirrored fight. The same
// engine code here (not seen on a phone yet), the same guard: its walk set's idle back (the PC's HasLastingBodyAnim).
void KeepStance(NetPed& np, void* ped) {
    static auto blendById = game::Fn<void* (*)(void*, int, int, float)>(
        "_ZN12CAnimManager14BlendAnimationEP7RpClump12AssocGroupId11AnimationIdf");
    void* clump = ClumpOf(ped);
    if (!clump || !blendById || InCar(ped) || Field<float>(ped, kHealth) <= 0.0f) return;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (!(anim::Flags(a) & anim::F_PARTIAL) && anim::Delta(a) >= 0.0f) return;
    int group = Field<int32_t>(ped, kWalkGroup);
    blendById(clump, anim::GroupReady(group) ? group : 0, 3, 4.0f);  // ANIM_ID_IDLE; the default set's, ped.ifp, always in
    np.baseBlock = -1, np.animFull = false;
    LOGD("Ped %04X had no lasting animation: its stance is back", np.id);
}
float EaseHeading(float from, float to) { return from + std::remainder(to - from, 6.2831853f) * 0.2f; }
// the seat a passenger's door leads to (the PC's SeatOfTargetDoor), and that seat when the car has it, else any (-1)
int SeatOfTargetDoor(int door) { return door == 11 ? 1 : door == 9 ? 2 : 0; }
int SeatOrAny(void* car, int seat) { return car && seat >= 0 && seat < std::min<int>(Field<uint8_t>(car, kCarMaxPassengers), 8) ? seat : -1; }

// an IFP block a script's animation of one in a car comes from: any but ped.ifp (the seat's own poses, the doors)
bool SeatedAction(int block) {
    const char* name = block >= 0 ? anim::BlockName(block) : nullptr;
    return name && strcasecmp(name, "ped") != 0;
}

// Its owner's action animation on it (the PC's ApplyMirror; the phone showed none of them till 25.11.2026: the people of
// the host's scenes stood idle through them): a full-body one (a script's pose, a dance, a fight stance) or a partial one
// over it (a punch, a gesture); the same one going back in time is a restart. One whose IFP is loading is tried again
// next frame; one of an IFP this game has not is not shown.
void ApplyAction(NetPed& np, void* ped, float age) {
    static auto blendById = game::Fn<void* (*)(void*, int, int, float)>(
        "_ZN12CAnimManager14BlendAnimationEP7RpClump12AssocGroupId11AnimationIdf");
    const WirePedState& st = np.st;
    void* clump = ClumpOf(ped);
    if (!clump) return;
    int block = st.animBlockKey ? anim::BlockByKey(st.animBlockKey) : -1;
    uint32_t key = block >= 0 ? st.animKey : 0;
    bool restarted = block >= 0 && !(st.animFlags & anim::F_LOOPED) && st.animTime + 0.25f < np.animTime;
    np.animTime = st.animTime;
    if (block == np.animBlock && key == np.animKey && !restarted) return;
    bool partial = block >= 0 && (st.animFlags & anim::F_PARTIAL);
    bool sameBase = block >= 0 && block == np.baseBlock && key == np.baseKey;
    bool wasOverlay = np.animBlock >= 0 && (np.animBlock != np.baseBlock || np.animKey != np.baseKey);
    if (wasOverlay)  // a punch or a gesture that ended or changed
        if (void* a = Playing(clump, np.animBlock, np.animKey)) anim::FadeOut(a);
    bool baseEnded = false;
    if (np.baseBlock >= 0 && !partial && (!sameBase || restarted)) {  // the full-body one changes or ends
        if (void* a = Playing(clump, np.baseBlock, np.baseKey)) anim::FadeOut(a);
        np.baseBlock = -1, baseEnded = true;
    }
    np.animBlock = -1, np.animKey = 0;
    if (block >= 0) {
        // the stance an overlay played over is still there: it carries on instead of starting over
        void* a = np.baseBlock >= 0 && sameBase ? Playing(clump, np.baseBlock, np.baseKey) : nullptr;
        if (a) {
            anim::Delta(a) = 4.0f;
        } else if (void* h = anim::Find(block, key)) {
            if ((a = anim::Blend(clump, h, st.animFlags, 4.0f))) {
                float total = anim::Total(h), t = st.animTime + age;
                anim::SetTime(a, (st.animFlags & anim::F_LOOPED) && total > 0 ? std::fmod(t, total) : std::min(t, total));
                np.taskMs = 0;
            }
        }
        if (a) {
            np.animBlock = block, np.animKey = key;
            if (!partial) np.baseBlock = block, np.baseKey = key;
        }
    }
    np.animFull = np.baseBlock >= 0;
    // over with nothing after it: its walk set's idle back (its move animation was held off meanwhile; a ped left with no
    // body animation stands in the bind pose)
    if (baseEnded && !np.animFull && blendById) blendById(clump, Field<int32_t>(ped, kWalkGroup), 3, 4.0f);  // ANIM_ID_IDLE
}

// A copy holding its owner's full-body action has no task behind it, and the game's own move animation (CPed::SetMoveAnim,
// a vtable slot) blended its walk or idle over the action at every change of its move state (the PC's HookSetMoveAnim)
void (*o_setMoveAnim)(void*) = nullptr;
void H_setMoveAnim(void* ped) {
    if (NetPed* np = FindByPed(ped); np && !Ours(*np) && np->animFull && np->animPed == ped) return;
    o_setMoveAnim(ped);
}

// Crouching as its owner (behind cover in a shootout): the flag came but was never applied (the PC's). That duck
// (CPedIntelligence::SetTaskDuckSecondary, DUCK_TASK_CONTROLLED) lasts while a task keeps it up: its owner's attack does,
// here nothing did, it ended frames later and cleared the gun's animation each time, so a cop's copy never fired
// crouched. It is held as a script's (CTaskSimpleDuck::SetControlType 4, DUCK_SCRIPT_CONTROLLED) till its owner stands.
void Crouch(NetPed& np, void* ped) {
    static auto duck = game::Fn<void (*)(void*, uint16_t)>("_ZN16CPedIntelligence20SetTaskDuckSecondaryEt");
    static auto clear = game::Fn<void (*)(void*)>("_ZN16CPedIntelligence22ClearTaskDuckSecondaryEv");
    static auto taskDuck = game::Fn<void* (*)(void*, bool)>("_ZNK16CPedIntelligence11GetTaskDuckEb");
    static auto control = game::Fn<bool (*)(void*, uint8_t)>("_ZN15CTaskSimpleDuck14SetControlTypeEh");
    void* intel = Field<void*>(ped, kIntelligence);
    bool want = (np.st.flags & WirePedState::F_DUCKING) != 0, now = (Field<uint8_t>(ped, kFlags3) & 4) != 0;  // bIsDucking
    if (!intel || !duck || !clear || !taskDuck || !control || want == now || InCar(ped) || NowMs() - np.duckMs < 400) return;
    np.duckMs = NowMs();
    if (want) {
        duck(intel, 0);
        if (void* d = taskDuck(intel, true)) control(d, 4);
    } else {
        clear(intel);
    }
    LOGD("Copy %04X %s", np.id, want ? "ducks" : "stands up");
}

// the walk its owner's script gave it (SET_ANIM_GROUP_FOR_CHAR: a drunk, an old man): the copy walked as its model (the
// PC's). A walk set of a block not in memory crashed CPed::SetMoveAnim: only once its block is loaded (asked for till then).
void WalkAs(NetPed& np, void* ped) {
    static auto setMoveAnim = game::Fn<void (*)(void*)>("_ZN4CPed11SetMoveAnimEv");
    int group = np.st.walkGroup;
    if (group == 0xFF || Field<int32_t>(ped, kWalkGroup) == group || InCar(ped) || !setMoveAnim) return;
    if (!game::anim::GroupReady(group)) return;
    Field<int32_t>(ped, kWalkGroup) = group;
    setMoveAnim(ped);  // through its hook: a held action keeps its pose
    LOGD("Copy %04X walks with set %d", np.id, group);
}

// Its owner is on a SWAT rope: the copy goes down one of its own by the game's task, at its owner's height (the PC's
// GoDownRope). The task puts the man on the rope every frame, so what it is given is the place along it. False: no rope
// here (all 8 in use), no ground under it in memory (the task lets go at once), or its task has ended high up.
bool GoDownRope(NetPed& np, void* ped, const CVector& target) {
    static auto groundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    static auto registerRope = game::Fn<bool (*)(uint64_t, uint32_t, CVector, bool, uint8_t, bool, void*, int)>(
        "_ZN6CRopes12RegisterRopeEyj7CVectorbhbP9CPhysicali");
    static auto taskNew = game::Fn<void* (*)(size_t)>("_ZN5CTasknwEm");
    static auto ropeTask = game::Fn<void (*)(void*, int)>("_ZN23CTaskComplexUseSwatRopeC2Ei");
    static auto setTask = game::Fn<void (*)(void*, void*, int, bool)>("_ZN12CTaskManager7SetTaskEP5CTaskib");
    void* intel = Field<void*>(ped, kIntelligence);
    if (!groundZ || !registerRope || !taskNew || !ropeTask || !setTask || !intel) return false;
    void* task = TaskOf(ped, TASK_USE_SWAT_ROPE);
    if (!task) {
        bool found = false;
        float high = target.z - groundZ(target.x, target.y, target.z, &found, nullptr);
        if (np.ropeHandle == np.handle) return found && high < kRopeFall;  // let go, as there: it falls the rest
        if (!found || high < 3.0f) return false;
    }
    np.ropeTop = std::clamp(np.ropeTop, target.z, target.z + kRopeLength);
    // the rope's id is the person's net id (the game's own are 100-355 and helicopters' addresses); every frame holds its top
    if (!registerRope(np.id, 8, CVector{target.x, target.y, np.ropeTop}, true, 0, false, nullptr, 4000)) return false;
    if (task) {
        Field<float>(task, kRopeTaskAlong) = std::min(0.999f, (np.ropeTop - target.z) / kRopeLength);
        return true;
    }
    if (!(task = taskNew(kRopeTaskSize))) return false;
    Cmd(0x0792).I(np.handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: a fall it began
    ropeTask(task, np.id);
    setTask((uint8_t*)intel + 8, task, 3, false);  // TASK_PRIMARY_PRIMARY
    np.ropeHandle = np.handle;
    np.hanging = false;
    LOGI("Copy %04X goes down a rope from %.1f", np.id, np.ropeTop);
    return true;
}

void ApplyMirror(NetPed& np) {
    // a body the game took away (its dead are cleared in time): made again, it stood up and died once more (the PC's)
    if (np.handle < 0 && np.corpseMs) return;
    if (np.handle < 0 && (np.handedUntil || !Spawn(np))) return;
    void* ped = PedOf(np);
    if (!ped) {  // the game deleted it: made again (its blip went with it, CPed's destructor)
        np.handle = -1, np.blip = 0;
        return;
    }
    if (np.animPed != ped) {  // a new ped of it: its action shown on it anew
        np.animPed = ped, np.animBlock = np.baseBlock = -1, np.animKey = np.baseKey = 0, np.animFull = false;
    }
    const WirePedState& st = np.st;
    // A gang war's attacker is on its owner's radar (CGangWars::CreateAttackWave), and the partner fighting the host's
    // war saw none of them on its own (the PC's #100). Off with its death or the war's end; gone with the ped.
    bool wave = (st.extra & WirePedState::X_WAVE) && !(st.flags & WirePedState::F_DEAD);
    if (wave && !np.blip) {
        Cmd(0x0187).I(np.handle).Out(&np.blip).Run();  // ADD_BLIP_FOR_CHAR
        if (np.blip) {
            Cmd(0x018B).I(np.blip).I(2).Run();  // CHANGE_BLIP_DISPLAY: the radar only, as the game's
            Cmd(0x0168).I(np.blip).I(2).Run();  // CHANGE_BLIP_SCALE
        }
    } else if (!wave && np.blip) {
        Cmd(0x0164).I(np.blip).Run();  // REMOVE_BLIP
        np.blip = 0;
    }
    // Off its rope there: down, shot, called away. Before anything else is given to it: while the rope's task runs, the
    // game takes no other, its death among them.
    if (np.ropeHandle >= 0 && np.ropeHandle == np.handle && !OnRope(st)) {
        if (TaskOf(ped, TASK_USE_SWAT_ROPE)) Cmd(0x0792).I(np.handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY
        if ((Field<uint8_t>(ped, 0x584) & 1) && st.pos.z - PosOf(ped).z < 1.0f) np.ropeHandle = -1;  // bIsStanding: both are down
    }
    bool deadHere = Field<float>(ped, kHealth) <= 0.0f;
    if (st.flags & WirePedState::F_DEAD) {
        const Vec3& at = st.pos;
        if (!deadHere) {
            // dead on foot in its game (a cyclist shot falls off), still seated here: out first, where its body lies, or
            // the body sat on in the car's copy and flew about with it (the PC's 26.10)
            if (InCar(ped) && !(st.flags & WirePedState::F_IN_VEHICLE))
                Cmd(0x0362).I(np.handle).F(at.x).F(at.y).F(at.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD (feet)
            // Our player killed it: its loot falls here, where the killer is (its owner drops none), and it dies of our hit
            // as the game throws one (one backward fall for every death otherwise). No killer: its owner's KILLED_BY_YOU
            // credits the kill once (the PC's).
            // it falls where its owner's lies (a running copy lagged behind it), the PC's
            if (!InCar(ped)) {
                CVector b = PosOf(ped);
                if (std::hypot(b.x - at.x, b.y - at.y, b.z - at.z) < 6.0f) PlaceAt(ped, at.x, at.y, &at.z);
            }
            bool ours = NowMs() - np.lastHitMs < 2000;
            if (ours) {
                bool payless = np.type == PED_TYPE_COP || np.type == PED_TYPE_MEDIC || np.type == PED_TYPE_FIREMAN;
                Cmd(0x087E).I(np.handle).I(1).Run();  // SET_CHAR_DROPS_WEAPONS_WHEN_DEAD
                // SET_CHAR_MONEY: a script's person drops only the money a script gave it
                Cmd(0x03FE).I(np.handle).I(payless ? 0 : (int)Field<uint16_t>(ped, kMoney)).Run();
                if (!InCar(ped) && o_damageEvent) {
                    Cmd(0x02AB).I(np.handle).I(0).I(0).I(0).I(0).I(0).Run();  // SET_CHAR_PROOFS off: it can die
                    np.dying = true;
                    o_damageEvent(ped, nullptr, np.hitWeapon, 1000, np.hitPiece, np.hitDir);
                    np.dying = false;
                    LOGI("Copy %04X dies of our hit (weapon %d)", np.id, np.hitWeapon);
                }
            }
            if (Field<float>(ped, kHealth) > 0.0f) Cmd(0x0223).I(np.handle).I(0).Run();  // SET_CHAR_HEALTH 0: it dies as there
            np.corpseMs = NowMs();
        } else if (!InCar(ped) && NowMs() - np.corpseMs > 500) {
            // its body goes where its owner's does: one thrown far after its death (a blast) still lay where the copy fell
            // (the PC's #22); it flies along at its owner's speed between states
            CVector b = PosOf(ped);
            if (std::hypot(st.vel.x, st.vel.y) > 2.0f || std::hypot(b.x - at.x, b.y - at.y) + std::fabs(b.z - at.z) > 1.5f) {
                np.corpseMs = NowMs();
                PlaceAt(ped, at.x, at.y, &at.z);
                Field<CVector>(ped, kMoveSpeed) = CVector{st.vel.x / 50.0f, st.vel.y / 50.0f, st.vel.z / 50.0f};
            }
        }
        return;
    }
    if (deadHere) return;  // killed here by what reaches it: its owner says the rest
    // its owner's health (a target's mark shows it), the PC's
    Field<float>(ped, kHealth) = std::max(1.0f, (float)st.health);
    Field<float>(ped, kArmour) = st.armour;
    // a driver its owner's mission keeps at the wheel (Smoke on the bike of "Just Business": pulled off here, our player
    // took the mission's bike over, and in its game Smoke sat on what had become a copy), the PC's
    uint32_t& pf = Field<uint32_t>(ped, 0x584);
    pf = (st.flags & WirePedState::F_NO_DRAG) ? pf | (1u << 29) : pf & ~(1u << 29);
    if (Field<int8_t>(ped, kArea) != st.area) Cmd(0x0860).I(np.handle).I(st.area).Run();  // SET_CHAR_AREA_VISIBLE
    HoldWeapon(np);
    // A cop holds a pistol the police way, in both hands (CPed::GetWeaponSkill: 3 for a pistol of a cop), and the copy of a
    // cop is a civilian here (it must not count as police): it held it in one hand. Only the pistol has that skill
    // (CPed::m_nWeaponSkill 0x8FC here), the PC's.
    if (np.type == PED_TYPE_COP) Field<uint8_t>(ped, 0x8FC) = CurrentWeapon(ped) == 22 ? 3 : 1;
    // a cutscene here: the world but its objects may stand still (CWorld::bProcessCutsceneOnly), a task given meanwhile
    // waits in its record, and the copies' go-tos took all 128 of them in 3 s of INTRO1A (24.11)
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    if (cutscene && *cutscene) return;
    const Vec3& p = st.pos;
    if (((st.flags & WirePedState::F_IN_VEHICLE) || InCar(ped)) && (np.baseBlock >= 0 || !SeatedAction(np.animBlock)))
        np.animBlock = np.baseBlock = -1, np.animFull = false;  // seated: the car's, but a script's laid over it
    Crouch(np, ped);
    WalkAs(np, ped);
    uint64_t now = NowMs();
    // ---- cars: the game's own enter and leave tasks as its owner's, warps only after them (the PC's)
    if (st.flags & WirePedState::F_IN_VEHICLE) {
        void* car = vehicles::VehicleOf(st.vehNetId);
        int carHandle = vehicles::HandleOf(st.vehNetId);
        if (!car || carHandle < 0) return;
        bool inside = InCar(ped) && Field<void*>(ped, kPedVehicle) == car;
        if (inside && (st.flags & WirePedState::F_LEAVING) && !np.leaveTaskMs) {
            Cmd(0x05CD).I(np.handle).I(carHandle).Run();  // TASK_LEAVE_CAR: out as its owner gets out
            np.leaveTaskMs = now;
        }
        void* seatNow = st.seat < 0 ? Field<void*>(car, kCarDriver) : Field<void*>(car, kCarPassengers + std::min<int>(st.seat, 7) * 8);
        if (seatNow == ped) {
            if (np.leaveTaskMs) return;  // getting out: the leave task ends a drive-by by itself
            // its owner's script animation over the seat's (the talk in the car of "Los Desperados": all four sat still
            // through it, 23.12); one over, its end fades it out
            if ((st.animFlags & anim::F_PARTIAL) && st.animBlockKey && SeatedAction(anim::BlockByKey(st.animBlockKey))) {
                ApplyAction(np, ped, std::min(0.5f, (float)(now - np.recvMs) / 1000.0f));
            } else if (np.animBlock >= 0) {
                if (void* clump = ClumpOf(ped))
                    if (void* a = Playing(clump, np.animBlock, np.animKey)) anim::FadeOut(a);
                np.animBlock = -1, np.animKey = 0;
            }
            return DriveBy(np, ped);
        }
        if (now - np.warpMs < 1000) return;
        if (!inside && np.leaveTaskMs && now - np.leaveTaskMs < kCarTaskGraceMs) return;  // getting out like its owner
        if (!inside && np.enterVeh == st.vehNetId && now - np.enterTaskMs < kCarTaskGraceMs) return;  // still getting in
        // someone here is getting in (our player jacking it): its owner's word that it was pulled out comes next, a warp
        // back into the seat put the driver back in front of our player (the PC's; CVehicle::m_nNumGettingIn 0x5E9)
        if (!inside && Field<uint8_t>(car, 0x5E9)) return;
        np.warpMs = now;
        if (InCar(ped)) {
            CVector c = PosOf(ped);
            Cmd(0x0362).I(np.handle).F(c.x).F(c.y).F(c.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD: out of another one
        }
        if (st.seat < 0) {
            if (!Field<void*>(car, kCarDriver)) Cmd(0x036A).I(np.handle).I(carHandle).Run();  // WARP_CHAR_INTO_CAR
        } else if (SeatOrAny(car, st.seat) >= 0 && !seatNow) {
            Cmd(0x0430).I(np.handle).I(carHandle).I(st.seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
        }
        return;
    }
    if (InCar(ped)) {
        // in before its owner, who still walks up to this car (its enter task ran ahead): it stays (the PC's 28.10: they
        // sat down, were warped out by the door and in again when their owners sat down)
        if ((st.flags & WirePedState::F_ENTERING) && vehicles::VehicleOf(st.vehNetId) == Field<void*>(ped, kPedVehicle)) return;
        // pulled out in its game by a player whose copy here gets in now, or ours (a jack): that jack here pulls it out
        // with the game's own animation. Warped out first, it stood up by the door with none (the PC's 27.10).
        if (PlayerGettingIn(Field<void*>(ped, kPedVehicle)) && (!np.jackWaitMs || now - np.jackWaitMs < kCarTaskGraceMs)) {
            if (!np.jackWaitMs) np.jackWaitMs = now;
            return;
        }
        np.jackWaitMs = 0;
        // out with no leave task in its game (thrown off a bike, out of a crash, pulled out): out here at once, where it is
        if (!np.leaveTaskMs || now - np.leaveTaskMs > kCarTaskGraceMs) {
            Cmd(0x0362).I(np.handle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD (feet)
            np.leaveTaskMs = now;
        }
        return;
    }
    np.jackWaitMs = 0;  // out by the jack: a later one waits again
    np.leaveTaskMs = 0;
    if (st.flags & WirePedState::F_ENTERING) {
        void* car = vehicles::VehicleOf(st.vehNetId);
        int carHandle = vehicles::HandleOf(st.vehNetId);
        if (car && carHandle >= 0 && np.enterVeh != st.vehNetId) {
            if (st.seat < 0) Cmd(0x05CB).I(np.handle).I(carHandle).I(10000).Run();  // TASK_ENTER_CAR_AS_DRIVER
            else Cmd(0x05CA).I(np.handle).I(carHandle).I(10000).I(SeatOrAny(car, st.seat)).Run();  // TASK_ENTER_CAR_AS_PASSENGER
            np.enterVeh = st.vehNetId, np.enterTaskMs = now, np.taskMode = 0;
        }
        if (np.enterVeh == st.vehNetId) return;  // the task walks it to the car
    } else if (now - np.enterTaskMs > kCarTaskGraceMs) {
        np.enterVeh = 0;
    }

    // ---- on foot
    float age = std::min(0.5f, (float)(now - np.recvMs) / 1000.0f);
    const Vec3& v = st.vel;
    CVector target{p.x + v.x * age, p.y + v.y * age, p.z + v.z * age}, cur = PosOf(ped);
    float dist = std::hypot(target.x - cur.x, target.y - cur.y), speed = std::hypot(v.x, v.y), dz = target.z - cur.z;
    // on a car as its owner's (ATTACH_CHAR_TO_CAR, CPed's m_pAttachedTo 0x150): the attachment places it
    bool onCar = Field<void*>(ped, 0x150) != nullptr;
    auto nudge = [&](float part) {
        PlaceAt(ped, cur.x + (target.x - cur.x) * part, cur.y + (target.y - cur.y) * part);
    };
    auto face = [&] { Field<float>(ped, kRotation) = Field<float>(ped, kAimRotation) = EaseHeading(Field<float>(ped, kRotation), st.heading); };
    if (!onCar && OnRope(st) && GoDownRope(np, ped, target)) {
        face();
        np.taskMode = 0;
        return;
    }
    // in the air in its game (a fall): gravity pulled it down here and the 4 m rule below put it back up, again and
    // again. It hangs where its owner is until that one lands (the PC's). Off its rope it falls the last metres itself.
    static auto groundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    if (!onCar && groundZ && (dz > 1.0f || np.hanging)) {
        bool found = false;
        float ground = groundZ(target.x, target.y, target.z, &found, nullptr);
        np.hanging = found && target.z - ground > (np.ropeHandle >= 0 && np.ropeHandle == np.handle ? kRopeFall : 2.5f);
        if (np.hanging) {
            PlaceAt(ped, target.x, target.y, &target.z);
            Field<CVector>(ped, kMoveSpeed) = CVector{};
            face();
            np.taskMode = 0;
            return;
        }
    }
    if (!onCar && (dist > 6.0f || std::fabs(dz) > 4.0f)) {
        Cmd(0x00A1).I(np.handle).F(target.x).F(target.y).F(target.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        np.taskMs = 0, np.taskMode = 0, np.gunMode = 0;
        return;
    }
    if ((st.flags & WirePedState::F_AIMING) && st.weapon != 0) {
        // its gun as there (the PC's ApplyMirror): its shots are real here, at its target or where it aims. Our player
        // is hurt by them in our game, as by any of our people's.
        CVector aimAt{p.x + st.aim.x, p.y + st.aim.y, p.z + st.aim.z};
        int mode = (st.flags & WirePedState::F_FIRING) ? 2 : 1, targetHandle = AimHandle(st);
        bool moved = targetHandle < 0 && std::hypot(aimAt.x - np.gunTarget.x, aimAt.y - np.gunTarget.y) > 1.5f;
        if ((mode != np.gunMode || targetHandle != np.gunTargetHandle || moved || now - np.gunTaskMs > 1500) && !TaskPending(ped)) {
            if (targetHandle >= 0)  // TASK_SHOOT_AT_CHAR, TASK_AIM_GUN_AT_CHAR: it follows a moving target itself
                Cmd(mode == 2 ? 0x074D : 0x0635).I(np.handle).I(targetHandle).I(2000).Run();
            else  // TASK_SHOOT_AT_COORD, TASK_AIM_GUN_AT_COORD
                Cmd(mode == 2 ? 0x0668 : 0x0667).I(np.handle).F(aimAt.x).F(aimAt.y).F(aimAt.z).I(2000).Run();
            np.gunMode = mode, np.gunTargetHandle = targetHandle, np.gunTarget = aimAt, np.gunTaskMs = now;
        }
        np.taskMs = 0, np.taskMode = 0;
        if (!onCar && dist > 0.25f) nudge(0.2f);  // its owner steps while it aims: the copy follows, not slides behind
        // Its owner steps while it aims (a cop sidestepping round the player: GunMove_L/R/FWD/BWD), and the copy stood
        // and slid. Its gun task steps the same way (the PC's): CTaskSimpleUseGun::m_MoveCmd (0x1C: x to the right, 0x20:
        // y back; m_HasMoveControl 0x12, ControlGunMove of this build) set whole, as at a high frame rate the task's own
        // small steps never got past its 0.1 to move.
        if (void* gun = FindActiveTask && Field<void*>(ped, kIntelligence) ? FindActiveTask((uint8_t*)Field<void*>(ped, kIntelligence) + 8, 1017) : nullptr) {
            float h = Field<float>(ped, kRotation), x = 0.0f, y = 0.0f;
            if (speed > 0.4f) {
                x = (st.vel.x * std::cos(h) + st.vel.y * std::sin(h)) / speed;
                y = (st.vel.x * std::sin(h) - st.vel.y * std::cos(h)) / speed;
            }
            Field<float>(gun, 0x1C) = x, Field<float>(gun, 0x20) = y;
            Field<uint8_t>(gun, 0x12) = speed > 0.4f;
        }
        return;
    }
    np.gunMode = 0;
    ApplyAction(np, ped, age);
    if (onCar) return;
    // Our car just rammed it (H_killWithCar: the hit is the game's own here): pulled back to its owner's place every frame,
    // it stood before the car like a wall, a "stone" person (the PC's 30.10). For a second our physics moves it as one of
    // ours; over 6 m it still jumps back above.
    if (now - np.lastRamMs < 1000) return;
    if (np.animFull) {
        // a full-body action holds it (the PC's): its place kept by hand, no walking task, its heading eased to its owner's
        if (dist > 2.0f) PlaceAt(ped, target.x, target.y);
        else if (dist > 0.25f) nudge(0.2f);
        face();
        np.taskMs = 0, np.taskMode = 0;
        return;
    }
    if (speed > 0.4f || dist > 1.2f) {
        int mode = st.moveState >= 7 ? 7 : st.moveState >= 5 || speed > 3.5f ? 6 : 4;  // walk, run, sprint as its owner
        CVector go{target.x + v.x * 0.6f, target.y + v.y * 0.6f, target.z};  // ahead: the walk does not stop between states
        bool due = now - np.taskMs > 400 || std::hypot(go.x - np.taskTarget.x, go.y - np.taskTarget.y) > 1.5f || mode != np.taskMode;
        if (due && !TaskPending(ped)) {
            // that far ahead along its old way is in a wall once its owner turns a corner, and the copy walked into the
            // building (the PC's #43): then it goes where its owner is (buildings and objects in the way)
            static auto lineClear = game::Fn<bool (*)(const CVector&, const CVector&, bool, bool, bool, bool, bool, bool, bool)>(
                "_ZN6CWorld21GetIsLineOfSightClearERK7CVectorS2_bbbbbbb");
            CVector walkTo = go, from{cur.x, cur.y, cur.z + 0.5f}, to{go.x, go.y, go.z + 0.5f};
            if (std::hypot(go.x - p.x, go.y - p.y) > 0.3f && lineClear && !lineClear(from, to, true, false, false, true, false, false, false))
                walkTo = CVector{p.x, p.y, p.z};
            Cmd(0x05D3).I(np.handle).F(walkTo.x).F(walkTo.y).F(walkTo.z).I(mode).I(2000).Run();  // TASK_GO_STRAIGHT_TO_COORD
            np.taskMs = now, np.taskTarget = go, np.taskMode = mode;
        }
        if (dist > 1.5f) nudge(0.05f);  // the task alone leaves it behind (a waiting task, something in its way only here)
    } else {
        if (np.taskMode != 1 && !TaskPending(ped)) {
            Cmd(0x05BA).I(np.handle).I(1000).Run();  // TASK_STAND_STILL: its go-to's walk ends where its owner stopped
            np.taskMode = 1;
        }
        if (dist > 0.25f) nudge(0.2f);
        face();  // turned smoothly as its owner, not snapped round (SET_CHAR_HEADING) a few times a second
    }
}

// Its gun task's aim (CTaskSimpleUseGun, in a car CTaskSimpleGangDriveBy: the target, else the point), shots seen as its
// clip emptying (the task fires on its own schedule): the PC's Capture. The target goes as a player or as a person both
// games know.
void CaptureAim(void* ped, NetPed* np, WirePedState& s, bool inCar = false) {
    void* intel = Field<void*>(ped, kIntelligence);
    int slot = Field<int8_t>(ped, kWeaponSlot);
    if (np && slot >= 0 && slot < 13) {
        int type = Field<int32_t>(ped, kWeapons + slot * kWeaponSize);
        int clip = Field<int32_t>(ped, kWeapons + slot * kWeaponSize + kWeaponClip);
        if (type != np->lastWeapon) np->lastClip = -1;
        if (np->lastClip >= 0 && clip < np->lastClip) np->lastShotMs = NowMs();
        np->lastClip = clip, np->lastWeapon = type;
    }
    void* target = nullptr;
    CVector at{};
    if (inCar) {
        void* db = DriveByTask(ped);
        if (!db) return;
        target = Field<void*>(db, kDriveByTarget);
        at = target ? PosOf(target) : Field<CVector>(db, kDriveByAt);
    } else {
        void* gun = intel && GetTaskUseGun ? GetTaskUseGun(intel) : nullptr;
        if (!gun) return;
        target = Field<void*>(gun, kGunTarget);
        at = target ? PosOf(target) : Field<CVector>(gun, kGunTargetAt);
    }
    if (!target && std::fabs(at.x) + std::fabs(at.y) + std::fabs(at.z) < 1.0f)  // no point: straight ahead
        at = {s.pos.x - std::sin(s.heading) * 10.0f, s.pos.y + std::cos(s.heading) * 10.0f, s.pos.z};
    s.flags |= WirePedState::F_AIMING;
    s.aim = {at.x - s.pos.x, at.y - s.pos.y, at.z - s.pos.z};
    if (target && target == FindPlayerPed(-1)) {
        s.aimKind = 1, s.aimId = MyId();
    } else if (int player = target ? players::CopyOf(target) : -1; player >= 0) {
        s.aimKind = 1, s.aimId = (uint16_t)player;
    } else if (NetPed* t = target ? FindByPed(target) : nullptr) {
        s.aimKind = 2, s.aimId = t->id;
    }
    if (np && NowMs() - np->lastShotMs < 600) s.flags |= WirePedState::F_FIRING;
}

// a person given to us: its state as the PC's Capture, the actions' animations left out
// The action animation the ped plays (the PC's CaptureAnim): anything but its own walk set; full-body ones while it
// moves are its turns and steps. A partial one (a punch, a guard) over the full-body stance is the action while it lasts.
// Not while it gets in or out of a car (TASK_COMPLEX_ENTER_CAR_AS_PASSENGER 700, _AS_DRIVER 701, LEAVE_CAR 704): the
// copy does that with its own task, and the door's animations would play twice.
void CaptureAnim(void* ped, WirePedState& s) {
    void* clump = ClumpOf(ped);
    if (!clump || Doing(ped, 700) || Doing(ped, 701) || Doing(ped, 704)) return;
    // on a SWAT rope as long as its task runs, whatever plays: the first hit takes "abseil" off the man for the rest of
    // the way, and his copy would have let go of its rope up there (the PC's 22.12)
    static auto blockIndex = game::Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    if (blockIndex && Doing(ped, TASK_USE_SWAT_ROPE)) {
        s.animBlockKey = anim::BlockKeyOf(blockIndex("ped"));
        s.animKey = AbseilKey();
        s.animFlags = anim::F_PARTIAL | anim::F_AUTO_REMOVE;
        return;
    }
    int motion = Field<int32_t>(ped, kWalkGroup), block = -1;
    bool still = Field<int32_t>(ped, kMoveState) <= 1;  // PEDMOVE_STILL
    bool seated = InCar(ped);  // only a script's: blended by name (no group), partial, of an IFP of its own
    void* best = nullptr;
    bool bestPartial = false;
    for (void* a = anim::First(clump); a; a = anim::Next(a)) {
        if (anim::Amount(a) < 0.3f || anim::Delta(a) < 0.0f || anim::Group(a) == motion) continue;
        if (anim::Flags(a) & anim::F_INDESTRUCTIBLE) continue;  // the face's own (talk, gum), not an action
        bool partial = (anim::Flags(a) & anim::F_PARTIAL) != 0;
        if (!partial && !still) continue;
        if (seated && (!partial || anim::Group(a) >= 0 || !anim::Locate(anim::Hierarchy(a), block) || !SeatedAction(block))) continue;
        if (!best || partial > bestPartial || (partial == bestPartial && anim::Amount(a) > anim::Amount(best)))
            best = a, bestPartial = partial;
    }
    if (!best || !anim::Locate(anim::Hierarchy(best), block)) return;
    s.animBlockKey = anim::BlockKeyOf(block);
    s.animKey = anim::NameKey(anim::Hierarchy(best));
    s.animFlags = anim::Flags(best);
    s.animTime = anim::Time(best);
}

WirePedState Capture(void* ped, NetPed* np = nullptr) {
    WirePedState s;
    s.time = (uint32_t)NowMs();
    CVector p = PosOf(ped), v = Field<CVector>(ped, kMoveSpeed);
    s.pos = {p.x, p.y, p.z};
    s.vel = {v.x * 50.0f, v.y * 50.0f, v.z * 50.0f};
    s.heading = Field<float>(ped, kRotation);
    s.moveState = (uint8_t)Field<int32_t>(ped, kMoveState);
    s.health = Byte(Field<float>(ped, kHealth));
    s.armour = Byte(Field<float>(ped, kArmour));
    int slot = Field<int8_t>(ped, kWeaponSlot);
    if (slot >= 0 && slot < 13) {
        int type = Field<int32_t>(ped, kWeapons + slot * kWeaponSize);
        s.weapon = type > 0 && type <= 46 ? (uint8_t)type : 0;
    }
    s.area = AreaOf(ped);
    s.flags = (s.health == 0 ? WirePedState::F_DEAD : 0) | ((Field<uint8_t>(ped, kFlags3) & 4) ? WirePedState::F_DUCKING : 0);
    // CPed::bDontDragMeOutCar (0x584 bit 29: CCarEnterExit::GetNearestCarDoor of this build tests 0x587 bit 5) and
    // bPartOfAttackWave (0x58C bit 12: CGangWars::AttackWaveOvercome), as the PC's
    if (Field<uint32_t>(ped, 0x584) & (1u << 29)) s.flags |= WirePedState::F_NO_DRAG;
    if (Field<uint32_t>(ped, 0x58C) & (1u << 12)) s.extra |= WirePedState::X_WAVE;
    if (InCar(ped)) {
        void* car = Field<void*>(ped, kPedVehicle);
        if (uint16_t id = vehicles::NetIdOf(car)) {
            s.flags |= WirePedState::F_IN_VEHICLE;
            s.vehNetId = id;
            s.seat = -1;
            for (int i = 0; i < 8; ++i)
                if (Field<void*>(car, kCarPassengers + i * 8) == ped) s.seat = (int8_t)i;
            if (TaskOf(ped, 704)) s.flags |= WirePedState::F_LEAVING;  // TASK_COMPLEX_LEAVE_CAR: its copy gets out by its own
            CaptureAim(ped, np, s, true);  // a drive-by
            if (!(s.flags & WirePedState::F_AIMING)) CaptureAnim(ped, s);
        }
        return s;
    }
    // on its way into a car by its enter task (CTaskComplexEnterCar: the car 0x18, the door 0x24, else the seat 0x2C): the
    // copy walks in with its own task, not warped in when its owner sat down (the PC's). A passenger of any seat (no door
    // yet: the game picks it at the car) walks after its owner till then.
    void* enter = TaskOf(ped, 701);  // TASK_COMPLEX_ENTER_CAR_AS_DRIVER
    bool asDriver = enter != nullptr;
    if (!enter) enter = TaskOf(ped, 700);  // _AS_PASSENGER
    if (enter) {
        void* target = Field<void*>(enter, 0x18);
        int door = Field<int32_t>(enter, 0x24) ? Field<int32_t>(enter, 0x24) : Field<int32_t>(enter, 0x2C);
        if (target && (asDriver || door)) {
            if (uint16_t id = vehicles::NetIdOf(target)) {
                s.flags |= WirePedState::F_ENTERING;
                s.vehNetId = id;
                s.seat = asDriver ? -1 : (int8_t)SeatOfTargetDoor(door);
            }
            return s;
        }
    }
    CaptureAim(ped, np, s);
    if (!(s.flags & WirePedState::F_AIMING)) CaptureAnim(ped, s);  // the PC's: none under a gun's task
    s.walkGroup = (uint8_t)std::clamp(Field<int32_t>(ped, kWalkGroup), 0, 0xFE);  // a script's walk (drunk, old)
    return s;
}

void SendRemove(uint16_t id) {
    Writer w(proto::G_PED_REMOVE);
    w.U16(id);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void HandleCreate(uint8_t from, Reader& r) {
    uint16_t id = r.U16(), model = r.U16();
    uint8_t type = r.U8();
    std::string special = r.Str(16);  // a special character's model name
    WirePedState st;
    if (!st.Read(r) || from == MyId() || g_byId.count(id)) return;
    if (model >= 20000) return;  // a model number past the game's: not ours to make
    // A person another game handed to `from` a moment ago (HandleOwner): ours of it becomes this record as it stands, with
    // what it does, the same person (its model, its place on foot or its seat in that car): the PC's TakeHanded
    bool seated = st.flags & WirePedState::F_IN_VEHICLE;
    void* car = seated ? vehicles::VehicleOf(st.vehNetId) : nullptr;
    uint16_t best = 0;
    float bestD = 6.0f;
    for (auto& [oldId, old] : g_byId) {
        void* p = old.handedUntil && old.handedTo == from && old.model == model && old.special == special ? PedOf(old) : nullptr;
        if (!p || Field<float>(p, kHealth) <= 0.0f || InCar(p) != seated) continue;
        float d = 0.0f;
        if (!seated) {
            CVector q = PosOf(p);
            d = std::hypot(q.x - st.pos.x, q.y - st.pos.y);
        } else if (!car || Field<void*>(p, kPedVehicle) != car ||
                   (st.seat < 0 ? Field<void*>(car, 0x5A0) != p : st.seat >= 8 || Field<void*>(car, 0x5A8 + st.seat * 8) != p)) {
            continue;
        }
        if (d < bestD) bestD = d, best = oldId;
    }
    if (best) {
        NetPed taken = g_byId[best];
        g_byId.erase(best);
        taken.id = id, taken.owner = from, taken.type = type, taken.st = st, taken.recvMs = NowMs();
        taken.handedUntil = 0, taken.handedTo = 0xFF;
        g_byId[id] = taken;
        LOGD("Ped %04X is the one player %d was handed: ours stays", id, from);
        return;
    }
    NetPed& np = g_byId[id];
    np.id = id, np.owner = from, np.model = model, np.type = type, np.st = st, np.recvMs = NowMs(), np.special = special;
    np.ropeTop = st.pos.z;  // a SWAT officer is made at the top of its rope
}

void HandleSync(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    WirePedState st;
    if (!st.Read(r)) return;
    auto it = g_byId.find(id);
    if (it == g_byId.end() || it->second.owner != from || (int32_t)(st.time - it->second.st.time) < 0) return;
    it->second.st = st;
    it->second.recvMs = NowMs();
}

void* Adopt(NetPed& taken, void* ped);

void HandleRemove(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    if (!r.Ok()) return;
    auto it = g_byId.find(id);
    if (it == g_byId.end() || it->second.owner != from) return;
    NetPed& np = it->second;
    // One in a car this game keeps (deleted by its owner next to our player) or has kept: it stays in it as this game's
    // own, and the car drives on (the crew of a police car after the host's death; the PC's Peds::HandleRemove)
    if (void* ped = PedOf(np); ped && Field<float>(ped, kHealth) > 0.0f && InCar(ped) &&
                               vehicles::KeptWhenDeleted(Field<void*>(ped, kPedVehicle))) {
        LOGI("Ped %04X: its owner deleted it in a car we keep: kept", id);
        np.owner = MyId();
        Adopt(np, ped);
        g_byId.erase(it);
        return;
    }
    if (void* ped = PedOf(np); ped && Field<float>(ped, kHealth) <= 0.0f && !InCar(ped)) {
        Cmd(0x034F).I(np.handle).Run();  // REMOVE_CHAR_ELEGANTLY: a body fades out rather than vanish
        np.handle = -1;
    }
    Delete(np);
    g_byId.erase(it);
}

// a person of ours for the others: under a number of ours (the PC's ScanOwned announces a ped it took the same way).
// A special character goes with its file's name: the slot's number is this game's alone, and with no name the others
// made none (a phone host's Sweet, Smoke and Ryder were not on their bikes for the PC, nor Ryder in his seat: 27.11).
void Announce(NetPed& np, void* ped) {
    Writer w(proto::G_PED_CREATE);
    w.U16(np.id);
    w.U16(np.model);
    w.U8(np.type);
    w.Str(game::SpecialName(np.model), 16);
    Capture(ped, &np).Write(w);
    net::Net().Send(proto::CH_RELIABLE, w);
    np.sentMs = NowMs();
}

float OthersDistance(void* ped) {
    CVector p = PosOf(ped);
    return players::OthersDistance(p.x, p.y, p.z, AreaOf(ped));
}

// Our game's people near another player go out as the PC's ScanOwned sends its own: random people, a mission's, those
// in cars. Not players, not the copies of the other players or of the others' people, no bodies.
// Those our population would drop while another player is nearer go to its game (QueueGiveAway, features/population).
bool CopToChase(void* ped, uint8_t to);

void ScanOwned() {
    void* me = FindPlayerPed(-1);
    uint64_t now = NowMs();
    // a wanted other player (two stars and more) while we are not: our cops by it go to its game (CopToChase)
    static auto findWanted = game::Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    void* ourWanted = findWanted ? findWanted(-1) : nullptr;
    int chasedBy = -1;
    CVector chasedAt{};
    if (me && ourWanted && Field<int32_t>(ourWanted, 0x2C) == 0)  // CWanted::m_nWantedLevel
        for (auto& [id, peer] : net::Net().Peers()) {
            float x, y, z;
            int8_t area;
            int mode;
            if (id != MyId() && players::WantedOf(id) > 1 && !players::Dead(id) && players::StateOf(id, x, y, z, area, mode) &&
                area == game::PlayerArea(me))
                chasedBy = id, chasedAt = {x, y, z};
        }
    std::vector<uint16_t> gone;
    for (auto& [id, np] : g_byId) {
        if (!Ours(np)) continue;
        void* ped = PedOf(np);
        if (!ped || OthersDistance(ped) > (InCar(ped) ? kCarOut : kFootOut)) gone.push_back(id);
    }
    for (uint16_t id : gone) {  // gone from our game or far from the others: gone from theirs, here an ordinary person
        SendRemove(id);
        g_byId.erase(id);
    }
    std::map<void*, NetPed*> byPed;
    for (auto& [id, np] : g_byId)
        if (void* ped = PedOf(np)) byPed[ped] = &np;
    for (int handle : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
        void* ped = GetPed(handle);
        if (!ped || ped == me || Field<void*>(ped, kPlayerData) || players::CopyOf(ped) >= 0) continue;
        auto known = byPed.find(ped);
        NetPed* np = known == byPed.end() ? nullptr : known->second;
        float d = OthersDistance(ped);
        if (np) {
            if (!Ours(*np)) continue;
            if (np->type == PED_TYPE_COP && chasedBy >= 0) {
                CVector c = PosOf(ped), m = PosOf(me);
                if (std::hypot(c.x - chasedAt.x, c.y - chasedAt.y, c.z - chasedAt.z) < 50.0f &&
                    std::hypot(c.x - m.x, c.y - m.y, c.z - m.z) > 20.0f && CopToChase(ped, (uint8_t)chasedBy))
                    LOGD("Cop %04X goes to the game of wanted player %d", np->id, chasedBy);
            }
            uint64_t every = d < 40.0f ? 100 : d < 80.0f ? 200 : 400;  // the PC's rates
            if (now - np->sentMs < every) continue;
            np->sentMs = now;
            Writer w(proto::G_PED_SYNC);
            w.U16(np->id);
            Capture(ped, np).Write(w);
            net::Net().Send(proto::CH_STATE, w);
            continue;
        }
        if (d > (InCar(ped) ? kCarIn : kFootIn) || Field<float>(ped, kHealth) <= 0.0f || (Field<uint8_t>(ped, kFlags2) & 8)) continue;
        // a script's person each game has its own of (MarkLocal): one that drives off is shown, a side job's outside, the
        // gym's opponent in its ring, a girlfriend wherever she is
        if (auto it = g_local.find(handle); it != g_local.end() && !it->second.inCarToo && !InCar(ped) &&
            (!it->second.sideJob || (AreaOf(ped) != 0 && !GymOpponent(ped, me))))
            continue;
        if (InCar(ped) && !vehicles::NetIdOf(Field<void*>(ped, kPedVehicle))) continue;  // a train's driver, no session
        uint16_t id;
        do {
            id = (uint16_t)(((MyId() + 1) << 12) | (g_nextId++ & 0x0FFF));
        } while (g_byId.count(id));
        NetPed& n = g_byId[id];
        n.id = id, n.owner = MyId(), n.handle = handle;
        n.model = (uint16_t)Field<int16_t>(ped, kModel);
        n.type = (uint8_t)Field<int32_t>(ped, kPedType);
        Announce(n, ped);
    }
}

// ---- our passers-by to another game (the PC's QueueGiveAway and GiveAway): one our population would drop while another
// player is clearly nearer goes to that game, which takes it (G_PED_OWNER); ours goes. A passer-by of this game outside:
// alive, on foot, made by the game (CPed::m_nCreatedBy 0x548: 1), not a cop, medic or fireman (their own classes),
// CPed::CanBeDeleted; not in view while our ground is under it, nor busy with a threat then (fighting, shooting at,
// fleeing from someone: handed over it turned into a calm stroller in the middle of its fight). Indoors none: a shop's
// cashier or seller is run by its script brain, which the other game's copy would not have.
constexpr int kCreatedBy = 0x548;
std::vector<std::pair<int, uint8_t>> g_giveAway;  // handle, to

bool GivableKind(void* ped) {
    static auto canDelete = game::Fn<bool (*)(void*)>("_ZN4CPed12CanBeDeletedEv");
    int type = Field<int32_t>(ped, kPedType);
    return Field<uint8_t>(ped, kCreatedBy) == 1 && Field<float>(ped, kHealth) > 0.0f && Field<int8_t>(ped, kArea) == 0 &&
           type != 6 && type != 18 && type != 19 && canDelete && canDelete(ped);
}

// Police chase only their own game's player (FindPlayerWanted): our cops walked past a wanted other player as if it were
// not there. A cop on foot by one (two stars and more: for one star a single cop chases, and the rest handed over stood by
// it and kept its star from fading, the PC's issue #56) goes to its game while ours is not wanted, and is a cop there
// (Adopt): its own police AI takes up the chase (the PC's CanGiveAwayType). A game's cop, out of view, not in a fight.
bool CopToChase(void* ped, uint8_t to) {
    static auto canDelete = game::Fn<bool (*)(void*)>("_ZN4CPed12CanBeDeletedEv");
    static auto onScreen = game::Fn<bool (*)(void*)>("_ZN7CEntity13GetIsOnScreenEv");
    if (InCar(ped) || Field<uint8_t>(ped, kCreatedBy) != 1 || Field<float>(ped, kHealth) <= 0.0f || !canDelete || !onScreen ||
        !canDelete(ped) || onScreen(ped) || !GetPedRef || !net::Net().Peers().count(to))
        return false;
    for (int task : {1000, 1001, 1002, 909, 911, 927})  // kill ped on foot (3), flee entity, smart flee, flee any means
        if (TaskOf(ped, task)) return false;
    g_giveAway.emplace_back(GetPedRef(ped), to);
    return true;
}

void GiveAway(NetPed& np, uint8_t to) {
    Writer w(proto::G_PED_OWNER);
    w.U16(np.id);
    w.U8(to);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGD("Ped %04X handed over to player %d", np.id, to);
    if (PedOf(np)) Cmd(0x009B).I(np.handle).Run();  // DELETE_CHAR: its game has it now
    g_byId.erase(np.id);
}

// its owner gives it to us (it deleted its own, the PC's GiveAway): ours from now on, announced under our number
// People a car honks at or crawls up to (CEventHandler::ComputeVehiclePotentialCollisionResponse) shake a fist, turn to
// look or flee only for a player's car (its type and status byte 0x5A at most 7: STATUS_PLAYER): another player's is a copy
// here and they stood as if it were nobody's. It counts as a player's for that call (the PC's HookVehCollisionResponse;
// the event's car at 0x18 here).
void (*o_vehCollision)(void*, void*, void*, void*) = nullptr;
void H_vehCollision(void* handler, void* event, void* task, void* simplest) {
    void* v = event ? Field<void*>(event, 0x18) : nullptr;
    void* driver = v ? Field<void*>(v, 0x5A0) : nullptr;  // CVehicle::m_pDriver
    uint8_t was = v ? Field<uint8_t>(v, 0x5A) : 0;
    bool asPlayer = net::Net().Online() && driver && (was >> 3) == 3 /* STATUS_PHYSICS */ && players::CopyOf(driver) >= 0;
    if (asPlayer) Field<uint8_t>(v, 0x5A) = was & 7;
    o_vehCollision(handler, event, task, simplest);
    if (asPlayer) Field<uint8_t>(v, 0x5A) = was;
}

void (*o_joinGroup)(void*, void*) = nullptr;  // CPlayerPed::MakeThisPedJoinOurGroup
// A copy becomes this game's own person, the game's passer-by again (the PC's Adopt): hurt here, its loot dropped, the
// population's; the ped it is now (a cop's is another one)
void* Adopt(NetPed& taken, void* ped) {
    if (taken.blip) Cmd(0x0164).I(taken.blip).Run();  // REMOVE_BLIP: a war of ours shows its own
    taken.blip = 0;
    // A cop's copy is a civilian (Spawn): a real cop of its model takes its place (CREATE_CHAR 6 makes a CCopPed, its model
    // kept), released to the police's own AI (CleanUpThisPed: its wander task pursues), as the PC's Adopt
    if (taken.type == 6 && !InCar(ped)) {
        CVector p = PosOf(ped);
        int cop = -1;
        Cmd(0x009A).I(6).I((int)Field<int16_t>(ped, 0x32)).F(p.x).F(p.y).F(p.z - 1.0f).Out(&cop).Run();  // CREATE_CHAR
        if (void* c = cop >= 0 ? GetPed(cop) : nullptr) {
            Field<float>(c, kRotation) = Field<float>(c, kRotation + 4) = Field<float>(ped, kRotation);
            Field<int8_t>(c, kArea) = Field<int8_t>(ped, kArea);
            Cmd(0x009B).I(taken.handle).Run();  // DELETE_CHAR: the stand-in
            Cmd(0x01C2).I(cop).Run();           // MARK_CHAR_AS_NO_LONGER_NEEDED
            taken.handle = cop;
            LOGI("Cop %04X is a cop of this game now (model %d)", taken.id, (int)Field<int16_t>(c, 0x32));
            return c;
        }
    }
    // off the count of the type it was made with, onto its own (CPopulation::UpdatePedCount): else each one left a civilian
    // too many in the population's counts; medics and firemen are other classes, they stay civilians
    static auto updateCount = game::Fn<void (*)(void*, uint8_t)>("_ZN11CPopulation14UpdatePedCountEP4CPedh");
    if (taken.type > 6 && taken.type != 18 && taken.type != 19 && taken.type <= 31 && updateCount &&
        Field<int32_t>(ped, kPedType) != taken.type) {
        updateCount(ped, 1);
        Field<int32_t>(ped, kPedType) = taken.type;
        updateCount(ped, 0);
    }
    taken.type = (uint8_t)Field<int32_t>(ped, kPedType);
    Cmd(0x02AB).I(taken.handle).I(0).I(0).I(0).I(0).I(0).Run();  // SET_CHAR_PROOFS off
    // A copy is a script's person that reacts to nothing (Spawn): ours now, the game's passer-by again, as the PC's
    // Adopt makes it. Kept a script's, it was never removed (a car's driver handed over with it, G_VEH_HANDOVER, piled
    // up) and stood still under fire.
    static auto defaultDecisions = game::Fn<void (*)(void*)>("_ZN4CPed26SetPedDefaultDecisionMakerEv");
    Cmd(0x087E).I(taken.handle).I(1).Run();  // SET_CHAR_DROPS_WEAPONS_WHEN_DEAD
    Cmd(0x01C2).I(taken.handle).Run();       // MARK_CHAR_AS_NO_LONGER_NEEDED: CTheScripts::CleanUpThisPed
    if (defaultDecisions) defaultDecisions(ped);  // the one of its stats, now that no script holds it
    // a script person's senses (CPed::SetCharCreatedBy: the mission peds' range, no friends called): a passer-by's
    // again, as the PC's Adopt (CPedIntelligence: m_nDmNumPedsToScan 0x170, m_fDmRadius 0x174, its constructor's 3 and
    // 15 m; a gang member hears and sees 40 m)
    static auto hearing = game::Fn<void (*)(void*, float)>("_ZN16CPedIntelligence15SetHearingRangeEf");
    static auto seeing = game::Fn<void (*)(void*, float)>("_ZN16CPedIntelligence14SetSeeingRangeEf");
    if (void* in = Field<void*>(ped, 0x538); in && hearing && seeing) {  // CPed::m_pIntelligence
        bool gang = taken.type >= 7 && taken.type <= 16;  // PED_TYPE_GANG1..GANG10
        hearing(in, gang ? 40.0f : 15.0f);
        seeing(in, gang ? 40.0f : 15.0f);
        Field<uint32_t>(in, 0x170) = 3;
        Field<float>(in, 0x174) = 15.0f;
    }
    return ped;
}

void HandleOwner(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t to = r.U8();
    if (!r.Ok()) return;
    auto it = g_byId.find(id);
    if (it == g_byId.end()) return;
    // another player asks for our person (G_PED_OWNER naming itself: to recruit it, a hooker at its car): a passer-by of
    // the game goes to its game, as on a hand-over (the PC's HandleOwner)
    if (Ours(it->second) && to == from && from != MyId()) {
        void* own = PedOf(it->second);
        if (own && !InCar(own) && GivableKind(own)) {
            LOGI("Player %d asked for ped %04X: it goes to its game", from, id);
            GiveAway(it->second, from);
        }
        return;
    }
    if (it->second.owner != from) return;
    NetPed& np = it->second;
    void* ped = PedOf(np);
    if (to != MyId() || !ped || Field<float>(ped, kHealth) <= 0.0f) {
        // to a third player: that game announces it as its own in a moment, and ours waits for it (TakeHanded): deleted
        // and made again, half the street vanished and came back in front of our player (the PC's 10.11 audit)
        if (to != MyId() && ped && Field<float>(ped, kHealth) > 0.0f && net::Net().Peers().count(to)) {
            np.handedUntil = NowMs() + 1500, np.handedTo = to;
            return;
        }
        Delete(np);
        g_byId.erase(it);
        return;
    }
    bool asked = NowMs() - np.askedMs < 4000;
    NetPed taken = np;
    g_byId.erase(it);
    uint16_t newId;
    do {
        newId = (uint16_t)(((MyId() + 1) << 12) | (g_nextId++ & 0x0FFF));
    } while (g_byId.count(newId));
    taken.id = newId, taken.owner = MyId();
    void* now = Adopt(taken, ped);
    NetPed& mine = g_byId[newId] = taken;
    Announce(mine, now);
    LOGD("Ped %04X taken over from player %d as %04X", id, from, newId);
    // asked for it to recruit: it joins now (a Grove member, PED_TYPE_GANG2), unless a script closed our group
    // (CPlayerData's flags 0x48 bit 8, CPlayerPed::ProcessGroupBehaviour tests it)
    void* me = FindPlayerPed(-1);
    void* data = me ? Field<void*>(me, kPlayerData) : nullptr;
    if (asked && taken.type == 8 && data && !(Field<uint16_t>(data, 0x48) & 0x100) && o_joinGroup) {
        o_joinGroup(me, now);
        LOGI("Ped %04X joins our group", newId);
    }
}

// Our game recruits one of another game's people (CPlayerPed::ProcessGroupBehaviour: a Grove member at the group
// button): the copy would follow us here while its owner moves it. Its owner is asked instead (G_PED_OWNER naming
// ourselves), hands it over, and it joins us then (HandleOwner). The PC's AskForTheirs.
void Ask(NetPed& np) {
    if (NowMs() - np.askedMs < 2000) return;
    np.askedMs = NowMs();
    Writer w(proto::G_PED_OWNER);
    w.U16(np.id);
    w.U8(MyId());
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGD("Asked player %d for its ped %04X (type %d)", np.owner, np.id, np.type);
}
void H_joinGroup(void* player, void* ped) {
    NetPed* np = ped ? FindByPed(ped) : nullptr;
    if (np && !Ours(*np)) return Ask(*np);
    o_joinGroup(player, ped);
}
// a hooker solicits only FindPlayerPed: by our stopped car, another game's one is asked for
void AskForHookers(void* me) {
    void* car = me && InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    if (!car || Field<void*>(car, 0x5A0) != me) return;
    CVector v = Field<CVector>(car, kMoveSpeed);
    if (std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) * 50.0f >= 1.0f) return;
    CVector c = PosOf(car);
    for (auto& [id, np] : g_byId) {
        void* p = !Ours(np) && np.type == 22 ? PedOf(np) : nullptr;  // PED_TYPE_PROSTITUTE
        if (!p || InCar(p) || Field<float>(p, kHealth) <= 0.0f) continue;
        CVector q = PosOf(p);
        if ((q.x - c.x) * (q.x - c.x) + (q.y - c.y) * (q.y - c.y) + (q.z - c.z) * (q.z - c.z) < 8.0f * 8.0f) Ask(np);
    }
}

// ---- damage: who decides a hit is the PC's rule (src/client/features/damage/Damage.cpp there)
//  * people and cars are hurt only in their owner's game: our player's hit on a copy goes there (G_DAMAGE);
//  * another player's shots and blows replayed by its copy only show here, its game tells their hits; its blasts and
//    its car go off here and hurt our people (their copies there are proof against them);
//  * the players hurt each other only with friendly fire (the host's choice): the shooter's game tells its bullets and
//    blows, the victim's game lets the other player's blasts hurt its player;
//  * a person's blow on another player's copy goes to that player's game; its gunfire needs nothing (its copy there
//    shoots for real), as a copy's blow on our player is its owner's to tell.
void SendDamage(uint8_t kind, uint8_t owner, uint16_t id, int weapon, int damage, int piece, int dir, void* victim,
                uint16_t attacker = 0, void* hitter = nullptr) {
    CVector p = PosOf(victim);
    Writer w(proto::G_DAMAGE);
    w.U8(kind);
    w.U8(owner);
    w.U16(id);
    w.U8((uint8_t)weapon);
    w.F32((float)damage);
    w.U8((uint8_t)piece);
    w.U8((uint8_t)dir);
    w.Vec({p.x, p.y, p.z});
    if (kind == TARGET_PED_BY_PED || kind == TARGET_PED_BY_CAR) w.U16(attacker);
    if (weapon <= WEAPON_LAST_MELEE) {
        // the blow's move here (FightAs there, the PC's): the hitter's fight (CPedIntelligence::GetTaskFighting, its
        // secondary attack task), CTaskSimpleFight's m_nComboSet +0x38 and m_nCurrentMove +0x39 in this build
        static auto taskFighting = game::Fn<void* (*)(void*)>("_ZNK16CPedIntelligence15GetTaskFightingEv");
        void* intel = hitter && (Field<uint8_t>(hitter, 0x5A) & 7) == 3 ? Field<void*>(hitter, kIntelligence) : nullptr;
        void* fight = intel && taskFighting ? taskFighting(intel) : nullptr;
        w.U8(fight ? Field<uint8_t>(fight, 0x38) : 0xFF);
        w.U8(fight ? Field<uint8_t>(fight, 0x39) : 0xFF);
    }
    net::Net().Send(proto::CH_RELIABLE, w);
}

// The reaction to a blow (CEventDamage::ComputeDamageAnim: the style's hits, a combo's knock-down) and a katana's kill
// (CPedDamageResponseCalculator::ComputeWillForceDeath) come from the hitter's fight (GetTaskFighting: its secondary
// attack task). A copy has none, so the victim flinched the same way whatever hit it (the PC's FightAs, 29.10: the
// reactions did not fit the blows). For the damage call the slot shows a fight in the move the hitter's game had: those
// two read of it only its type (through its table) and the two bytes (REA of this build), and the slot gets its own task
// back right after. The task manager at the intelligence's +8, its secondary tasks from +0x28, the attack's first.
struct FightAs {
    void** slot = nullptr;
    void* saved = nullptr;
    alignas(8) uint8_t task[0x40] = {};  // a CTaskSimpleFight of this build (its constructor)
    FightAs(void* hitter, uint8_t set, uint8_t move) {
        static auto* vtable = (uint8_t*)game::Addr("_ZTV16CTaskSimpleFight");
        // melee.dat's 13 sets (4-16) and the moves to the idle (0-4), as the PC's
        if (!hitter || !vtable || (Field<uint8_t>(hitter, 0x5A) & 7) != 3 || set < 4 || set > 16 || move > 4) return;
        auto* intel = Field<uint8_t*>(hitter, kIntelligence);
        if (!intel) return;
        slot = (void**)(intel + 8 + 0x28);
        saved = *slot;
        *(uint8_t**)task = vtable + 0x10;  // past the offset and the type info
        task[0x38] = set, task[0x39] = move;
        *slot = task;
    }
    ~FightAs() {
        if (slot) *slot = saved;
    }
    FightAs(const FightAs&) = delete;
    FightAs& operator=(const FightAs&) = delete;
};

// A blow on our player is judged from where the hitter stands to our player as it turns here (the PC's SideHere,
// CPedGeometryAnalyser::ComputePedShotSide as the game's own fight does): the other game judged it against its copy of
// our player, whose heading lags a little behind
int SideHere(void* hitter, int weapon, int dir, void* me) {
    static auto shotSide = game::Fn<int (*)(void*, const CVector&)>("_ZN20CPedGeometryAnalyser18ComputePedShotSideERK4CPedRK7CVector");
    if (weapon > WEAPON_LAST_MELEE || !hitter || !me || !shotSide) return dir;
    CVector at = PosOf(hitter), m = PosOf(me);
    if (std::hypot(at.x - m.x, at.y - m.y, at.z - m.z) > 3.0f) return dir;
    int side = shotSide(me, at);
    return side >= 0 && side <= 3 ? side : dir;
}

bool IsPed(void* e) { return (Field<uint8_t>(e, 0x5A) & 7) == 3; }  // CEntity's type: 3 a ped, 2 a vehicle

// A person's shot (the PC's HookWeaponFire): its clip emptying told its shots, and the infinite ammo cheat (each game its
// own) keeps every person's clip full: the host's people only aimed in the other game (the PC's 29.10). The guns only,
// pistol to minigun. Every call of CWeapon::Fire in this build goes through its PLT slot.
bool (*o_weaponFire)(void*, void*, void*, void*, void*, void*, void*) = nullptr;
bool H_weaponFire(void* w, void* by, void* origin, void* muzzle, void* target, void* at, void* alt) {
    bool fired = o_weaponFire(w, by, origin, muzzle, target, at, alt);
    int type = w ? Field<int32_t>(w, 0) : 0;  // CWeapon::m_eWeaponType
    if (fired && type >= 22 && type <= 38 && by && IsPed(by) && net::Net().Online())
        if (NetPed* np = FindByPed(by); np && Ours(*np)) np->lastShotMs = NowMs();
    return fired;
}
bool IsVehicle(void* e) { return (Field<uint8_t>(e, 0x5A) & 7) == 2; }
// a spray never reaches a copy there (CShotInfo skips the proof): the owner applies another player's spray on its people
bool IsSpray(int weapon) { return weapon == WEAPON_SPRAYCAN || weapon == WEAPON_EXTINGUISHER; }
// TheCamera.m_WideScreenOn (0x43): a scripted scene, during which the other side's hits hurt nothing here (its player
// keeps playing while ours watches, and a mission failed when its people got hurt in the scene: the PC's)
bool WideScreen() {
    static auto* camera = (const uint8_t*)game::Addr("TheCamera");
    return camera && camera[0x43];
}
// another player, its car, or a car or a person its game owns (a copy here)
bool FromOtherSide(void* e) {
    if (!e) return false;
    if (players::CopyOf(e) >= 0) return true;
    if (IsVehicle(e)) {
        uint16_t id = vehicles::KnownId(e);
        return id && !vehicles::OwnedByUs(id);
    }
    NetPed* np = IsPed(e) ? FindByPed(e) : nullptr;
    return np && !Ours(*np);
}
bool ByCopy(void* e) { return e && net::Net().Online() && players::CopyOf(e) >= 0; }
// Two gunners on one vehicle stand shoulder to shoulder: they spare each other with friendly fire too (the PC's SameRide)
void* RiderOf(void* e) { return e && IsVehicle(e) ? Field<void*>(e, kCarDriver) : e; }
bool SameRide(void* a, void* b) {
    void* pa = RiderOf(a);
    void* pb = RiderOf(b);
    return pa && pb && IsPed(pa) && IsPed(pb) && Field<void*>(pa, 0x150) && Field<void*>(pa, 0x150) == Field<void*>(pb, 0x150);
}

// Our player's hit on a copy is our crime (its owner applies the hit charging nobody), charged as the game charges its
// player's own hits (CEventDamage::ReportCriminalEvent of this build: up to the chainsaw a damaged person or cop, up to the
// spray can a damaged car or cop car, a car's knock a killing with a car): queued, and the police who see it give the
// stars through the mission's wanted multiplier (the PC's ChargeCrime).
void ChargeCrime(void* victim, int pedType, int weapon) {
    static auto registerCrime = game::Fn<void (*)(void*, int, const CVector&, uint64_t, bool)>("_ZN7CWanted13RegisterCrimeE10eCrimeTypeRK7CVectoryb");
    static auto dontCare = game::Fn<bool (*)(int)>("_ZN8CPedType39PoliceDontCareAboutCrimesAgainstPedTypeEi");
    static auto findWanted = game::Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    bool cop = pedType == PED_TYPE_COP;
    int crime;
    if (weapon <= 9) crime = cop ? 3 : 2;                                // CRIME_DAMAGED_COP, CRIME_DAMAGED_PED
    else if (weapon <= 40 || weapon == WEAPON_SPRAYCAN) crime = cop ? 5 : 4;  // CRIME_DAMAGE_COP_CAR, CRIME_DAMAGE_CAR
    else if (IsCollision(weapon)) crime = cop ? 11 : 10;                 // CRIME_KILL_COP_PED_WITH_CAR, CRIME_KILL_PED_WITH_CAR
    else return;
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    void* wanted = findWanted ? findWanted(-1) : nullptr;
    if (!me || !wanted || !registerCrime || !dontCare) return;
    registerCrime(wanted, crime, PosOf(me), (uint64_t)(uintptr_t)victim, dontCare(pedType));
}

// SET_CHAR_ONLY_DAMAGED_BY_PLAYER (a mission's target, a vigilante's criminals) lets through only our player's hits
// (CPhysical's bInvulnerable, 0x64 bit 22): another player is a player too, the flag is off while its hit is applied
struct AsPlayersHit {
    uint32_t& flags;
    bool had;
    explicit AsPlayersHit(void* e) : flags(Field<uint32_t>(e, 0x64)), had(flags & (1u << 22)) { flags &= ~(1u << 22); }
    ~AsPlayersHit() {
        if (had) flags |= 1u << 22;
    }
};

// CWeapon::GenerateDamageEvent: every person's damage. Its answer says the hit counts (blood, a fight's hit): one decided
// in the other game still does here (the PC's HookGenerateDamageEvent).
bool H_damageEvent(void* victim, void* creator, int weapon, int damage, int piece, int dir) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!victim || !me || !net::Net().Online()) return o_damageEvent(victim, creator, weapon, damage, piece, dir);
    NetPed* np = FindByPed(victim);
    if (np && np->dying) return o_damageEvent(victim, creator, weapon, damage, piece, dir);  // a copy dies of our hit
    if (WideScreen() && FromOtherSide(creator)) return true;
    bool sane = damage > 0 && damage < 10000, ff = net::Net().FriendlyFire();
    bool byUs = creator && (creator == me || (InCar(me) && creator == Field<void*>(me, kPedVehicle)));
    int byPlayer = creator && !byUs ? players::CopyOf(creator) : -1;  // another player's copy, or its car
    NetPed* by = creator && !byUs && byPlayer < 0 && IsPed(creator) ? FindByPed(creator) : nullptr;
    bool byOurPerson = creator && !byUs && byPlayer < 0 && IsPed(creator) && !Field<void*>(creator, kPlayerData) && (!by || Ours(*by));

    if (int player = players::CopyOf(victim); player >= 0) {  // another player's copy: its game decides
        if (byUs && ff && IsDirect(weapon) && sane && !SameRide(victim, creator))
            SendDamage(TARGET_PLAYER_BY_PLAYER, (uint8_t)player, 0, weapon, damage, piece, dir, victim, 0, creator);
        else if (byOurPerson && weapon <= WEAPON_LAST_MELEE && sane)
            SendDamage(TARGET_PLAYER, (uint8_t)player, by ? by->id : 0, weapon, damage, piece, dir, victim, 0, creator);
        return true;
    }
    if (victim == me) {
        if (byPlayer >= 0)
            return ff && !IsDirect(weapon) && !SameRide(victim, creator) ? o_damageEvent(victim, creator, weapon, damage, piece, dir) : true;
        if (by && !Ours(*by) && weapon <= WEAPON_LAST_MELEE) return true;  // a copy's blow is its owner's to tell
        return o_damageEvent(victim, creator, weapon, damage, piece, dir);
    }
    if (np && !Ours(*np)) {  // a copy of another game's person
        if (byUs && !IsCollision(weapon) && sane) {
            SendDamage(TARGET_PED, np->owner, np->id, weapon, damage, piece, dir, victim, 0, creator);
            np->lastHitMs = NowMs();
            np->hitWeapon = (uint8_t)weapon, np->hitPiece = (uint8_t)piece, np->hitDir = (uint8_t)dir;
            ChargeCrime(victim, np->type, weapon);
        } else if (byOurPerson && !IsCollision(weapon) && sane) {
            SendDamage(TARGET_PED_BY_PED, np->owner, np->id, weapon, damage, piece, dir, victim, by ? by->id : 0, creator);
        }
        return true;
    }
    // our people: another player's blasts go off here and hurt them (its copies of ours are proof there), its sprays reach
    // no copy there either; its bullets and blows are its game's to tell
    if (byPlayer >= 0) {
        if (weapon == WEAPON_EXPLOSION) {
            game::KeepWanted keep;
            return o_damageEvent(victim, creator, weapon, damage, piece, dir);
        }
        if (!IsCollision(weapon) && !IsSpray(weapon)) return true;
    }
    return o_damageEvent(victim, creator, weapon, damage, piece, dir);
}

// CPed::KillPedWithCar(car, impulse, ...): a car knocks a person down. The driver's game decides it (the PC's): a copy our
// car hits goes to its owner (a copy is collision proof here and stood like a stone), a car our game drives (our traffic,
// one rolling empty) runs down the other game's people too, and another player's car here hits nobody by itself but our
// player with friendly fire (not one lying pulled out of its car, or getting up: the jacker drove off over it).
void (*o_killWithCar)(void*, void*, float, bool) = nullptr;
void H_killWithCar(void* ped, void* car, float impulse, bool flag) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (net::Net().Online() && ped && car && me) {
        if (WideScreen() && FromOtherSide(car)) return;
        void* driver = Field<void*>(car, kCarDriver);
        if (driver && players::CopyOf(driver) >= 0) {
            void* intel = Field<void*>(ped, kIntelligence);
            auto busy = [&](int type) { return intel && FindActiveTask && FindActiveTask((uint8_t*)intel + 8, type); };
            bool down = busy(823) || busy(824) || busy(825) || busy(818) || busy(821) || busy(205) || busy(208);  // dragged out, getting up
            if (net::Net().FriendlyFire() && ped == me && !down) o_killWithCar(ped, car, impulse, flag);
            return;
        }
        NetPed* np = FindByPed(ped);
        if (np && !Ours(*np)) {
            uint16_t vid = vehicles::KnownId(car);
            bool byUs = driver == me;
            bool ourCar = !byUs && vid && vehicles::OwnedByUs(vid) && !(driver && Field<int32_t>(driver, kPedType) < 2);
            uint64_t now = NowMs();
            if ((byUs || ourCar) && Field<float>(ped, kHealth) > 0.0f && now - np->lastRamMs > 500) {
                np->lastRamMs = now;
                float hit = std::clamp(impulse, 1.0f, 5000.0f);
                if (byUs) {
                    np->lastHitMs = now, np->hitWeapon = WEAPON_RAMMEDBYCAR, np->hitPiece = 0, np->hitDir = 0;
                    SendDamage(TARGET_PED, np->owner, np->id, WEAPON_RAMMEDBYCAR, (int)hit, 0, 0, ped);
                    ChargeCrime(ped, np->type, WEAPON_RAMMEDBYCAR);
                } else {
                    SendDamage(TARGET_PED_BY_CAR, np->owner, np->id, WEAPON_RAMMEDBYCAR, (int)hit, 0, 0, ped, vid);
                }
                LOGI("Rammed person %04X of player %d (impulse %.0f, %s)", np->id, np->owner, impulse, byUs ? "our player" : "our car");
                // and it falls here at once, as its owner's there: the hit is the game's own (its collision proof off for
                // it), its harm stays the owner's (health high for the hit, then back), no crime of it here
                int h = GetPedRef ? GetPedRef(ped) : -1;
                float health = Field<float>(ped, kHealth);
                if (h >= 0) Cmd(0x02AB).I(h).I(0).I(1).I(1).I(0).I(0).Run();  // SET_CHAR_PROOFS: collision off
                Field<float>(ped, kHealth) = 1000.0f;
                {
                    game::KeepWanted keep;
                    o_killWithCar(ped, car, impulse, flag);
                }
                Field<float>(ped, kHealth) = health;
                if (h >= 0) Cmd(0x02AB).I(h).I(0).I(1).I(1).I(1).I(0).Run();  // the copy's own proofs again
            }
            return;
        }
        // Our own person under the copy of a car no player drives: its game tells of the hit as well (TARGET_PED_BY_CAR),
        // and the person took both, a mission's one could die of a single knock (the PC's 18.11 audit). One knock of the
        // two in a second; the push under impulse 12 (the game's weak branch) hurts nobody and goes on every frame.
        if (np && impulse > 12.0f) {
            uint16_t vid = vehicles::KnownId(car);
            if (vid && !vehicles::OwnedByUs(vid)) {
                if (NowMs() - np->lastRamMs < 1000) return;
                np->lastRamMs = NowMs();
            }
        }
    }
    o_killWithCar(ped, car, impulse, flag);
}

// CEventHandler::RegisterKill(ped, killer, weapon, headshot): a person died of a hit. Ours killed by another player is
// credited to that player's game (its stats, respect, a rampage, a gang war) and counts here as killed by somebody else;
// a partner's kill of an enemy gang's member (Ballas, Vagos) on foot goes to the host's gang wars (the PC's).
void (*o_registerKill)(void*, void*, int, bool) = nullptr;
void H_registerKill(void* ped, void* killer, int weapon, bool headshot) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    auto& s = net::Net();
    if (s.Online() && ped && killer && me && IsPed(killer)) {
        if (int player = players::CopyOf(killer); player >= 0) {
            if (NetPed* np = FindByPed(ped); np && Ours(*np))
                SendDamage(KILLED_BY_YOU, (uint8_t)player, np->id, weapon, 1, headshot ? 1 : 0, 0, ped);
            killer = nullptr;
        } else if (killer == me && !s.IsHost() && !InCar(me)) {
            int type = Field<int32_t>(ped, kPedType);
            if (type == PED_TYPE_GANG1 || type == PED_TYPE_GANG3) SendDamage(GANG_KILL, s.HostId(), 0, type, 1, 0, 0, ped);
        }
    }
    o_registerKill(ped, killer, weapon, headshot);
}

// The engine charges a crime to the player in focus: in this game the other player's car is driven by its copy, a
// player-typed person, and what that car ran over (a hit-and-run), the cops it made dive out of its way, its knock of a
// cop off a bike, its blasts raised our wanted level ("I get the stars when my partner runs people over", the PC's).
// Its own game charges it: here those reports go nowhere. CEventDamage's source +0x18, CEventVehicleHitAndRun's car
// +0x18, CEventVehicleDamage's attacker +0x20, CEventKnockOffBike's +0x38 (their ReportCriminalEvent in this build, REA).
void (*o_damageReport)(const void*, void*) = nullptr;
void H_damageReport(const void* ev, void* ped) {
    if (!ByCopy(Field<void*>(ev, 0x18))) o_damageReport(ev, ped);
}
void (*o_hitAndRunReport)(const void*, void*) = nullptr;
void H_hitAndRunReport(const void* ev, void* ped) {
    if (!ByCopy(Field<void*>(ev, 0x18))) o_hitAndRunReport(ev, ped);
}
void (*o_vehDamageReport)(const void*, void*) = nullptr;
void H_vehDamageReport(const void* ev, void* ped) {
    if (!ByCopy(Field<void*>(ev, 0x20))) o_vehDamageReport(ev, ped);
}
void (*o_knockOffReport)(const void*, void*) = nullptr;
void H_knockOffReport(const void* ev, void* ped) {
    if (!ByCopy(Field<void*>(ev, 0x38))) o_knockOffReport(ev, ped);
}
// a cop diving out of the way of the other player's car charges it at once (CTaskSimpleEvasiveDive::StartAnim's
// RegisterCrime_Immediately on FindPlayerWanted when the car's driver is a player; the car +0x10): no event to drop
void (*o_dive)(void*, void*) = nullptr;
void H_dive(void* task, void* ped) {
    if (!ByCopy(Field<void*>(task, 0x10))) return o_dive(task, ped);
    game::KeepWanted keep;
    o_dive(task, ped);
}
bool OtherPlayerIn(void* car) {
    if (players::CopyOf(Field<void*>(car, kCarDriver)) >= 0) return true;
    for (int i = 0; i < 8; ++i)
        if (void* p = Field<void*>(car, kCarPassengers + i * 8); p && players::CopyOf(p) >= 0) return true;
    return false;
}
// Ramming a police car or bike gives a star in CAutomobile and CBike::VehicleDamage, past their test for collision proof:
// the other game's police are copies here, they have it, and the cop our car knocked off cost nothing (the PC's 04.11).
// The same test for a copy with its police driver. A mission that gives no stars gives none here. CPhysical of this
// build: m_fDamageIntensity 0x124, m_pDamageEntity 0x128 (CAutomobile::VehicleDamage's collision branch, force 0).
void RammedPoliceCopy(void* v) {
    static auto lawCar = game::Fn<bool (*)(void*)>("_ZNK8CVehicle23IsLawEnforcementVehicleEv");
    static auto noDrop = game::Fn<void (*)(void*, int)>("_ZN10CPlayerPed20SetWantedLevelNoDropEi");
    static auto findWanted = game::Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    if (Field<float>(v, 0x124) <= 25.0f || !lawCar || !noDrop || !findWanted) return;
    uint16_t id = vehicles::KnownId(v);
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!id || vehicles::OwnedByUs(id) || !me || !InCar(me) || (Field<uint8_t>(v, 0x5A) >> 3) == 5) return;  // a wreck
    void* mine = Field<void*>(me, kPedVehicle);
    void* driver = Field<void*>(v, kCarDriver);
    NetPed* cop = driver ? FindByPed(driver) : nullptr;
    if (!mine || Field<void*>(mine, kCarDriver) != me || !cop || Ours(*cop) || cop->type != PED_TYPE_COP ||
        Field<void*>(v, 0x128) != mine)
        return;
    CVector a = Field<CVector>(mine, kMoveSpeed), b = Field<CVector>(v, kMoveSpeed);
    float ours = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z), theirs = std::sqrt(b.x * b.x + b.y * b.y + b.z * b.z);
    void* wanted = findWanted(-1);
    if (ours < theirs || ours <= 0.1f || !wanted || Field<float>(wanted, 0x14) <= 0.0f || !lawCar(v)) return;  // m_fMultiplier
    noDrop(me, 1);
    LOGI("Rammed the other game's police vehicle (model %d): a star", (int)Field<int16_t>(v, kModel));
}
void (*o_carDamage)(void*, float, uint16_t, void*, void*, void*, int) = nullptr;
void H_carDamage(void* v, float force, uint16_t part, void* by, void* at, void* dir, int weapon) {
    if (force == 0.0f && net::Net().Online()) RammedPoliceCopy(v);  // 0: the collision's own values
    o_carDamage(v, force, part, by, at, dir, weapon);
}
void (*o_bikeDamage)(void*, float, uint16_t, void*, void*, void*, int) = nullptr;
void H_bikeDamage(void* v, float force, uint16_t part, void* by, void* at, void* dir, int weapon) {
    if (force == 0.0f && net::Net().Online()) RammedPoliceCopy(v);
    o_bikeDamage(v, force, part, by, at, dir, weapon);
}

// CCrime::ReportCrime(type, victim, by): a copy's crime is its own game's. A car's theft is reported on our player
// whoever got in (the PC's #92): only ours, in a car no other player is in. Our own crime before the other game's police:
// their copies here are civilians (no police tasks run on them) and the wanted level saw no police: a car stolen under a
// cop's nose gave no star (the PC's 30.10). For the report they are cops.
void (*o_reportCrime)(int, void*, void*) = nullptr;
void H_reportCrime(int type, void* victim, void* by) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (ByCopy(by)) return;
    if (type == 6 /* CRIME_CAR_STEAL */ && net::Net().Online() && victim)
        if (!me || !InCar(me) || Field<void*>(me, kPedVehicle) != victim || OtherPlayerIn(victim)) return;
    std::vector<std::pair<void*, int32_t>> cops;
    if (net::Net().Online() && by && by == me)
        for (auto& [id, np] : g_byId) {
            void* p = !Ours(np) && np.type == PED_TYPE_COP ? PedOf(np) : nullptr;
            if (p && Field<int32_t>(p, kPedType) != PED_TYPE_COP) cops.push_back({p, Field<int32_t>(p, kPedType)}), Field<int32_t>(p, kPedType) = PED_TYPE_COP;
        }
    o_reportCrime(type, victim, by);
    for (auto& [p, was] : cops) Field<int32_t>(p, kPedType) = was;
}

void HandleDamage(uint8_t from, Reader& r) {
    uint8_t kind = r.U8(), owner = r.U8();
    uint16_t id = r.U16();
    int weapon = r.U8();
    float damage = r.F32();
    int piece = r.U8(), dir = r.U8();
    Vec3 at = r.Vec();
    uint16_t by = kind == TARGET_PED_BY_PED || kind == TARGET_PED_BY_CAR ? r.U16() : 0;
    uint8_t fightSet = 0xFF, fightMove = 0xFF;  // the blow's move in the hitter's game (none from an older build)
    if (weapon <= WEAPON_LAST_MELEE && r.Remaining() >= 2) fightSet = r.U8(), fightMove = r.U8();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!r.Ok() || owner != MyId() || !me || damage <= 0.0f || damage > 10000.0f || piece > 9 || dir > 3 || !o_damageEvent ||
        !std::isfinite(at.x + at.y + at.z))
        return;
    if (kind == GANG_KILL) {  // a partner's kill of an enemy gang's member by our player: our gang wars count it
        static auto provoke = game::Fn<void (*)(int)>("_ZN9CGangWars20AddKillToProvocationEi");
        CVector p = PosOf(me);
        if (net::Net().IsHost() && provoke && (weapon == PED_TYPE_GANG1 || weapon == PED_TYPE_GANG3) && std::hypot(p.x - at.x, p.y - at.y) < 100.0f)
            provoke(weapon);
        return;
    }
    if (weapon > 58) return;  // the weapon infos, the pieces (to the head, 9) and the four directions are read unchecked
    if (WideScreen()) return;  // a scripted scene: the other game's hits are dropped
    auto mirrorOf = [&](uint16_t netId) -> void* {  // our copy of a person of the sender's
        auto it = g_byId.find(netId);
        return it != g_byId.end() && it->second.owner == from ? PedOf(it->second) : nullptr;
    };
    int copyHandle = players::HandleOf(from);
    void* attacker = copyHandle >= 0 ? GetPed(copyHandle) : nullptr;  // the sender's player here
    if (kind == KILLED_BY_YOU) {  // our player killed its person: the kill counts here (the count, respect, a gang war)
        auto it = g_byId.find(id);
        void* ped = it != g_byId.end() && it->second.owner == from ? PedOf(it->second) : nullptr;
        if (!ped || !o_registerKill) return;
        int32_t& type = Field<int32_t>(ped, kPedType);
        int32_t was = type;
        type = it->second.type;  // a civilian here: it counts as what its owner has
        H_registerKill(ped, me, weapon, piece != 0);
        type = was;
        LOGI("We killed person %04X of player %d: weapon %d", id, from, weapon);
        return;
    }
    if (kind == TARGET_PED_BY_CAR) {  // a car of the sender's game ran our person down: its copy here does it
        auto it = g_byId.find(id);
        void* ped = it != g_byId.end() && Ours(it->second) ? PedOf(it->second) : nullptr;
        void* car = vehicles::VehicleOf(by);
        if (!ped || !car || !o_killWithCar) return;
        if (damage > 12.0f) {
            if (NowMs() - it->second.lastRamMs < 1000) return;  // the car's copy here knocked it already
            it->second.lastRamMs = NowMs();
        }
        game::KeepWanted keep;
        o_killWithCar(ped, car, damage, false);
        LOGI("A car of player %d hit our person %04X (impulse %.0f)", from, id, damage);
        return;
    }
    void* victim = nullptr;
    void* hitter = nullptr;
    if (kind == TARGET_PED || kind == TARGET_PED_BY_PED) {
        auto it = g_byId.find(id);
        if (it != g_byId.end() && Ours(it->second)) victim = PedOf(it->second);
        if (kind == TARGET_PED_BY_PED) hitter = mirrorOf(by);
        else hitter = attacker;  // it answers the other player (flees, fights back, dies of it), as the PC's
    } else if (kind == TARGET_PLAYER_BY_PLAYER) {
        if (!net::Net().FriendlyFire()) return;
        victim = me;  // the other player's bullet or blow, seen hitting our player in its game
        hitter = attacker;
    } else if (kind == TARGET_PLAYER) {
        if (weapon > WEAPON_LAST_MELEE) return;  // a person's blow only: its gunfire is real here
        victim = me;
        hitter = mirrorOf(id);
    } else if (kind == TARGET_VEHICLE) {
        vehicles::ApplyHit(from, id, weapon, damage, at.x, at.y, at.z, piece);
        return;
    }
    if (!victim) return;
    if (kind == TARGET_PED) {
        g_hitBy[id] = from;  // whose hit it was, kept for the host's mission
        // A member of our player's group (Sweet, Ryder, the Grove members called in) takes the other player's stray bullet
        // as from its leader: from the copy, no player to the game's rules for a player's own group, Sweet fired back and
        // chased the partner (the PC's #11). Enemies answer it as before.
        static auto groupOf = game::Fn<void* (*)(void*)>("_ZN10CPedGroups12GetPedsGroupEPK4CPed");
        if (groupOf && hitter && groupOf(victim) && groupOf(victim) == groupOf(me)) hitter = me;
    }
    {
        game::KeepWanted keep;  // its crime is the hitter's game's to charge
        AsPlayersHit player(victim);
        void* car = hitter && hitter != me && InCar(hitter) ? Field<void*>(hitter, kPedVehicle) : nullptr;
        if (weapon == WEAPON_RAMMEDBYCAR && kind == TARGET_PED) {
            if (car && o_killWithCar) o_killWithCar(victim, car, damage, false);
        } else {
            FightAs fight(hitter, fightSet, fightMove);
            o_damageEvent(victim, hitter, weapon, (int)damage, piece, victim == me ? SideHere(hitter, weapon, dir, me) : dir);
        }
    }
    if (kind == TARGET_PED && Field<float>(victim, kHealth) <= 0.0f) {  // its loot falls in the killer's game
        if (int h = GetPedRef ? GetPedRef(victim) : -1; h >= 0) Cmd(0x087E).I(h).I(0).Run();  // SET_CHAR_DROPS_WEAPONS_WHEN_DEAD false
        Field<uint16_t>(victim, kMoney) = 0;
    }
    LOGD("Player %d's hit applied here: kind %d, weapon %d, damage %.0f", from, kind, weapon, damage);
}

}  // namespace

void HoldDriveBy(void* ped, int handle, int weapon, bool aiming, bool firing, int target, float x, float y, float z,
                 int& lastTarget, uint64_t& taskMs) {
    CVector at{x, y, z};
    int rate = firing ? 90 : 0;  // m_nFrequencyPercentage: 0 leans out and aims only
    if (void* db = DriveByTask(ped)) {
        if (!aiming || target != lastTarget) {
            if (void* intel = Field<void*>(ped, kIntelligence); intel && ClearTasks) ClearTasks(intel, true, false);
        } else {
            int8_t& freq = Field<int8_t>(db, kDriveByRate);
            if (rate && !freq) Field<int16_t>(db, kDriveByTimer) = -1;  // drawn again (rate 0 drew up to 10 s)
            freq = (int8_t)rate;
            // The point follows the owner's. The task starts with no line of sight and looks for one for the first time
            // up to a second later (ProcessPed draws that time at random), choosing no animation till then; for a point
            // with no entity that first look only clears the flag. Cleared here, the lean-out begins with the task: a
            // passenger who held the button for a second saw nothing, or leaned out as it let go (29.11, a video).
            if (target < 0) Field<CVector>(db, kDriveByAt) = at, Field<uint8_t>(db, kDriveByNoSight) = 0;
        }
    } else if (aiming && CurrentWeapon(ped) == weapon && NowMs() - taskMs > 1000 && !TaskPending(ped)) {
        if (target >= 0) at = CVector{};  // with a target char the point is an offset from it
        // TASK_DRIVE_BY char, target char, target car, x, y, z, abort radius (the owner ends it), style AI_ALL_DIRN,
        // right-hand seat (the seat decides), fire rate
        Cmd(0x0713).I(handle).I(target).I(-1).F(at.x).F(at.y).F(at.z).F(1000.0f).I(8).I(0).I(rate).Run();
        lastTarget = target, taskMs = NowMs();
    }
}

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    WeaponInfo = game::Fn<void* (*)(int, int8_t)>("_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponTypea");
    GetTaskUseGun = game::Fn<void* (*)(void*)>("_ZNK16CPedIntelligence13GetTaskUseGunEv");
    FindActiveTask = game::Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    GetPedRefFn = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    PedsInteriorGroup = game::Fn<decltype(PedsInteriorGroup)>("_ZN17InteriorManager_c20GetPedsInteriorGroupEP4CPed");
    g_interiorMan = (void*)game::Addr("g_interiorMan");
    if (GetPedRefFn) game::Hook("_ZN4CPed16SetCharCreatedByEh", (void*)H_setCreatedBy, (void**)&o_setCreatedBy);
    game::Hook("_ZN10CStreaming19RequestSpecialModelEiPKci", (void*)H_requestSpecial, (void**)&o_requestSpecial);
    TaskRecordsProcess = game::Fn<void (*)()>("_ZN22CPedScriptedTaskRecord7ProcessEv");
    TaskRecordFlush = game::Fn<void (*)(void*)>("_ZN26CPedScriptedTaskRecordData5FlushEv");
    g_taskRecords = (uint8_t*)game::Addr("_ZN22CPedScriptedTaskRecord16ms_scriptedTasksE");
    game::Hook("_ZN22CPedScriptedTaskRecord13GetVacantSlotEv", (void*)H_vacantSlot, (void**)&o_vacantSlot);
    if (!game::anim::Init()) LOGW("people: the animation functions are missing, the copies show no action of their owners'");
    game::Hook("_ZN4CPed11SetMoveAnimEv", (void*)H_setMoveAnim, (void**)&o_setMoveAnim);  // logs a miss itself
    game::Hook("_ZN7CWeapon4FireEP7CEntityP7CVectorS3_S1_S3_S3_", (void*)H_weaponFire, (void**)&o_weaponFire);
    game::Hook("_ZN9CGangWars17TellGangMembersToEi", (void*)H_tellGang, (void**)&o_tellGang);
    game::Hook("_ZN13CEventHandler40ComputeVehiclePotentialCollisionResponseEP6CEventP5CTaskS3_", (void*)H_vehCollision,
               (void**)&o_vehCollision);
    if (!game::Hook("_ZN10CPlayerPed23MakeThisPedJoinOurGroupEP4CPed", (void*)H_joinGroup, (void**)&o_joinGroup))
        o_joinGroup = game::Fn<void (*)(void*, void*)>("_ZN10CPlayerPed23MakeThisPedJoinOurGroupEP4CPed");
    ClearTasks = game::Fn<void (*)(void*, bool, bool)>("_ZN16CPedIntelligence10ClearTasksEbb");
    game::Hook("_ZN4CPed14KillPedWithCarEP8CVehiclefb", (void*)H_killWithCar, (void**)&o_killWithCar);
    game::Hook("_ZN13CEventHandler12RegisterKillEPK4CPedPK7CEntity11eWeaponTypeb", (void*)H_registerKill, (void**)&o_registerKill);
    game::Hook("_ZN6CCrime11ReportCrimeE10eCrimeTypeP7CEntityP4CPed", (void*)H_reportCrime, (void**)&o_reportCrime);
    game::Hook("_ZNK12CEventDamage19ReportCriminalEventEP4CPed", (void*)H_damageReport, (void**)&o_damageReport);
    game::Hook("_ZNK22CEventVehicleHitAndRun19ReportCriminalEventEP4CPed", (void*)H_hitAndRunReport, (void**)&o_hitAndRunReport);
    game::Hook("_ZNK19CEventVehicleDamage19ReportCriminalEventEP4CPed", (void*)H_vehDamageReport, (void**)&o_vehDamageReport);
    game::Hook("_ZNK18CEventKnockOffBike19ReportCriminalEventEP4CPed", (void*)H_knockOffReport, (void**)&o_knockOffReport);
    game::Hook("_ZN22CTaskSimpleEvasiveDive9StartAnimEP4CPed", (void*)H_dive, (void**)&o_dive);
    game::Hook("_ZN11CAutomobile13VehicleDamageEftP7CEntityP7CVectorS3_11eWeaponType", (void*)H_carDamage, (void**)&o_carDamage);
    game::Hook("_ZN5CBike13VehicleDamageEftP7CEntityP7CVectorS3_11eWeaponType", (void*)H_bikeDamage, (void**)&o_bikeDamage);
    game::Hook("_ZN7CWeapon19GenerateDamageEventEP4CPedP7CEntity11eWeaponTypei14ePedPieceTypesi", (void*)H_damageEvent,
               (void**)&o_damageEvent);
    auto& session = net::Net();
    session.SetHandler(proto::G_PED_CREATE, HandleCreate);
    session.SetHandler(proto::G_PED_SYNC, HandleSync);
    session.SetHandler(proto::G_PED_REMOVE, HandleRemove);
    session.SetHandler(proto::G_PED_OWNER, HandleOwner);
    session.SetHandler(proto::G_DAMAGE, HandleDamage);
}

void Update() {
    if (!net::Net().Online() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    uint64_t now = NowMs();
    static uint64_t toldMs = 0;
    if (now - toldMs > 30000) {  // what the log needs when someone is missing: how many came and how many are made
        toldMs = now;
        int mirrors = 0, made = 0, ours = 0;
        for (auto& [id, np] : g_byId) {
            if (Ours(np)) ++ours;
            else ++mirrors, made += PedOf(np) != nullptr;
        }
        if (mirrors || ours) LOGI("People: %d of the others (%d made here), %d ours", mirrors, made, ours);
    }
    for (auto& [id, np] : g_byId) {
        if (Ours(np)) continue;
        ApplyMirror(np);
        if (void* ped = PedOf(np)) KeepStance(np, ped);
    }
    for (auto it = g_byId.begin(); it != g_byId.end();) {  // handed on and never announced by its new owner
        if (it->second.handedUntil && now > it->second.handedUntil) {
            Delete(it->second);
            it = g_byId.erase(it);
        } else {
            ++it;
        }
    }
    AskForHookers(FindPlayerPed(-1));
    static uint64_t localMs = 0;
    if (now - localMs > 250) {
        localMs = now;
        for (auto it = g_local.begin(); it != g_local.end();) it = GetPed(it->first) ? std::next(it) : g_local.erase(it);
        HideTwins();
    }
    for (auto [handle, to] : g_giveAway) {  // still ours, still on foot and alive
        void* ped = GetPed(handle);
        NetPed* np = ped ? FindByPed(ped) : nullptr;
        if (np && Ours(*np) && !InCar(ped) && Field<float>(ped, kHealth) > 0.0f && net::Net().Peers().count(to)) GiveAway(*np, to);
    }
    g_giveAway.clear();
    for (auto it = g_hitBy.begin(); it != g_hitBy.end();) it = g_byId.count(it->first) ? std::next(it) : g_hitBy.erase(it);
    ScanOwned();
}

// The world goes: its people with it, ours and the copies (the PC's OnGameStarted); the scripts' decision makers too
// (CDecisionMakerTypesFileLoader::ReStart in CGame::ReInitGameObjectVariables): ours is loaded again
void OnWorldGone() {
    g_byId.clear();
    g_local.clear();
    g_hiddenTwins.clear();
    g_giveAway.clear();
    g_hitBy.clear();
    g_decisions = -1;
}

void Clear() {
    // The copies stay in the world as this game's own people (the PC's OnSessionEnd): deleted, the host's mission people
    // and the street around vanished in front of our player at a disconnect. A body is left to the game to clear.
    for (auto& [id, np] : g_byId) {
        void* ped = Ours(np) ? nullptr : PedOf(np);
        if (!ped) continue;
        if (Field<float>(ped, kHealth) > 0.0f) {
            Adopt(np, ped);
        } else {
            if (np.blip) Cmd(0x0164).I(np.blip).Run();  // REMOVE_BLIP
            Cmd(0x01C2).I(np.handle).Run();             // MARK_CHAR_AS_NO_LONGER_NEEDED
        }
    }
    // our own people a copy stood on are seen again (HideTwins runs only in a session)
    for (int h : g_hiddenTwins)
        if (void* own = GetPed(h)) Field<uint64_t>(own, 0x28) |= 0x80;  // CEntity::bIsVisible
    g_hiddenTwins.clear();
    g_byId.clear();
    g_unshownTold = 0;
    g_giveAway.clear();
    g_hitBy.clear();
}

// another game started over (G_RESYNC): what it had here goes, it announces it again
void OnResync(uint8_t from) {
    for (auto it = g_byId.begin(); it != g_byId.end();) {
        if (it->second.owner == from) {
            Delete(it->second);
            it = g_byId.erase(it);
        } else {
            ++it;
        }
    }
}

// The player left: its people stay in this game as its own (deleted, they left its cars driverless in the street), in one
// game (players::WeInherit); one in a vehicle stays where the vehicle does (vehicles::OccupantKept). The PC's DropMirrorsOf.
void OnPeerLeave(uint8_t id) {
    bool heir = players::WeInherit(id);
    for (auto it = g_byId.begin(); it != g_byId.end();) {
        if (it->second.owner != id) {
            ++it;
            continue;
        }
        NetPed& np = it->second;
        void* ped = PedOf(np);
        bool alive = ped && Field<float>(ped, kHealth) > 0.0f;
        bool adopt = heir && alive;
        if (alive && InCar(ped)) adopt = vehicles::OccupantKept(Field<void*>(ped, kPedVehicle), id, heir);
        if (adopt) {
            np.owner = MyId();
            Adopt(np, ped);
        } else {
            Delete(np);
        }
        it = g_byId.erase(it);
    }
}

bool QueueGiveAway(void* ped, uint8_t to, bool noGround) {
    static auto onScreen = game::Fn<bool (*)(void*)>("_ZN7CEntity13GetIsOnScreenEv");
    static auto findTask = game::Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    NetPed* np = ped ? FindByPed(ped) : nullptr;
    if (!np || !Ours(*np) || InCar(ped) || !GivableKind(ped) || !GetPedRef || (!noGround && (!onScreen || onScreen(ped))))
        return false;
    if (!noGround) {
        void* intel = Field<void*>(ped, 0x538);  // CPed::m_pIntelligence, its task manager at +8
        if (!intel || !findTask) return false;
        for (int task : {1000, 1001, 1002, 909, 911, 927})  // kill ped on foot (3), flee entity, smart flee, flee any means
            if (findTask((uint8_t*)intel + 8, task)) return false;
    }
    g_giveAway.emplace_back(GetPedRef(ped), to);
    return true;
}

bool CanGiveWithCar(void* ped) {
    NetPed* np = ped ? FindByPed(ped) : nullptr;
    return np && Ours(*np) && GivableKind(ped);
}

void GiveWithCar(void* ped, uint8_t to) {
    if (NetPed* np = ped ? FindByPed(ped) : nullptr; np && Ours(*np)) GiveAway(*np, to);
}

bool SeatClaimed(void* car, int seat) {
    uint16_t netId = car ? vehicles::NetIdOf(car) : 0;
    if (!netId) return false;
    uint64_t now = NowMs();
    for (auto& [id, np] : g_byId) {
        if (Ours(np) || now - np.recvMs > 3000) continue;
        const WirePedState& st = np.st;
        if (!(st.flags & (WirePedState::F_IN_VEHICLE | WirePedState::F_ENTERING)) || st.vehNetId != netId || st.seat != seat) continue;
        void* p = PedOf(np);
        if (p && InCar(p) && Field<void*>(p, kPedVehicle) == car) continue;  // already there: the seat shows it
        return true;
    }
    return false;
}

uint8_t LastHitBy(void* ped) {
    NetPed* np = ped ? FindByPed(ped) : nullptr;
    auto it = np ? g_hitBy.find(np->id) : g_hitBy.end();
    return it != g_hitBy.end() ? it->second : 0xFF;
}

void ForgetHit(void* ped) {
    if (NetPed* np = ped ? FindByPed(ped) : nullptr) g_hitBy.erase(np->id);
}

std::vector<uint16_t> OwnedBy(uint8_t owner) {
    std::vector<uint16_t> out;
    for (auto& [id, np] : g_byId)
        if (np.owner == owner) out.push_back(id);
    return out;
}

bool OwnedByUs(uint16_t netId) {
    auto it = g_byId.find(netId);
    return it != g_byId.end() && Ours(it->second);
}

int OwnerOf(uint16_t netId) {
    auto it = g_byId.find(netId);
    return it != g_byId.end() ? it->second.owner : -1;
}

std::vector<int> MirrorHandles() {
    std::vector<int> out;
    for (auto& [id, np] : g_byId)
        if (!Ours(np) && np.handle >= 0) out.push_back(np.handle);
    return out;
}

uint16_t NetIdOf(void* ped) {
    NetPed* np = FindByPed(ped);
    return np ? np->id : 0;
}

int HandleOf(uint16_t netId) {
    auto it = g_byId.find(netId);
    return it != g_byId.end() && PedOf(it->second) ? it->second.handle : -1;
}

}  // namespace coop::peds
