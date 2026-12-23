#include "features/story-sender/HostLife.h"

#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "features/story-sender/StorySender.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::storysender::life {

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

// This build's fields, read off its code with REA (CGameLogic::Update, RestorePlayerStuffDuringResurrection,
// CRunningScript::Process, the kill task's constructor)
constexpr int kMatrix = 0x18, kEntityFlags = 0x28, kPhysicalFlags = 0x64, kIntelligence = 0x538, kPlayerData = 0x540,
              kCreatedBy = 0x548, kPedFlags = 0x584, kHealth = 0x6AC, kPedVehicle = 0x708, kDeathTime = 0x92C,
              kBodyPartToRemove = 0x930;
constexpr int kCarTypeStatus = 0x5A, kCarDriver = 0x5A0;
constexpr int kPlayerMaxHealth = 0x18B;  // CPlayerInfo::m_nMaxHealth
constexpr int kDoneDeathArrest = 0x124;  // CRunningScript: read by HAS_DEATHARREST_BEEN_EXECUTED
constexpr int kKillTarget = 0x20;        // CTaskComplexKillPedOnFoot::m_target (the PC's 0x10)
constexpr uint64_t kInVehicle = 0x100, kRemoveHead = 0x8000;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void* (*FindActiveTask)(void*, int) = nullptr;
float (*GroundZ)(float, float, float, bool*, void**) = nullptr;
void (*CleanUpOldReference)(void*, void**) = nullptr;
void (*RemovePassenger)(void*, void*) = nullptr;
void (*SetInitialState)(void*, bool) = nullptr;
void (*RestartNonPartialAnims)(void*) = nullptr;
void (*ResetWastedText)() = nullptr;
uint8_t* g_players = nullptr;    // CWorld::Players: ours first
uint8_t* g_gameState = nullptr;  // CGameLogic::GameState (a byte here): 1 WASTED brings CJ back at a hospital
uint32_t* g_lastEvent = nullptr; // CGameLogic::TimeOfLastEvent: 3 s after it

CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 8);
}
bool InCar(void* ped) { return (Field<uint64_t>(ped, kPedFlags) & kInVehicle) && Field<void*>(ped, kPedVehicle); }
void* Copy(uint8_t id) {
    int h = players::HandleOf(id);
    return h >= 0 && GetPed ? GetPed(h) : nullptr;
}

// "Shared life": the death-arrest flag sends the mission through its failed part, as a death does; FAIL_CURRENT_MISSION
// alone would take it straight to its cleanup with no "mission failed" (CRunningScript::Process: FailCurrentMission 1
// takes a mission script back to its first gosub's return).
std::map<uint8_t, bool> g_deadBefore;
void SharedLifeUpdate() {
    auto& s = net::Net();
    std::map<uint8_t, bool> now;  // a player gone and another with its number: not dead before
    for (auto& [id, peer] : s.Peers()) {
        if (id == s.MyId()) continue;
        bool dead = players::Dead(id);
        auto it = g_deadBefore.find(id);
        bool was = it != g_deadBefore.end() && it->second;
        now[id] = dead;
        void* story = dead && !was && s.IsHost() && s.SharedLife() ? OurStoryMission() : nullptr;
        if (!story) continue;
        Field<uint8_t>(story, kDoneDeathArrest) = 1;
        Cmd(0x045C).Run();  // FAIL_CURRENT_MISSION
        chat::Add(Format(TR("Игрок %s погиб. Миссия провалена.", "%s died. Mission failed."), s.PeerName(id).c_str()),
                  0xFFC8C8C8);
        LOGI("Shared life: player %d died, %.8s fails", id, (const char*)story + 0x10);
    }
    g_deadBefore.swap(now);
}

// Without "Shared life" our death fails our story mission only when no partner is alive in our world: otherwise our CJ
// gets up beside a partner a moment later and plays on, as a partner already does beside the host (host-mission's
// respawn). CGameLogic::Update calls CPlayerInfo::KillPlayer every frame its player lies dead (and sets WASTED with the
// time of it); kept PLAYING (KillPlayer sets +0x118 HAS_DIED), the mission's death-arrest check never runs, and the
// hospital never comes while the calls go on. Not the game's own resurrection: it clears the people, cars and fires of
// 4 km around and the wanted level, and its respawn passes hours and takes $100.
struct Down {
    bool on = false;
    uint8_t by = 0xFF;     // the partner to get up beside
    uint64_t sinceMs = 0;  // dead since
    uint64_t fadeMs = 0;   // the screen going dark since
} g_down;

// The one chosen at the fall while it lives, else the nearest, one in our interior before the others
int LivingPartner(uint8_t prefer) {
    auto& s = net::Net();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    CVector at = me ? Pos(me) : CVector{};
    int8_t myArea = me ? game::PlayerArea(me) : 0;
    int best = -1;
    float bestD = 0.0f;
    for (auto& [id, peer] : s.Peers()) {
        float x, y, z;
        int8_t area;
        int mode;
        if (id == s.MyId() || !Copy(id) || players::Dead(id) || !players::StateOf(id, x, y, z, area, mode)) continue;
        if (id == prefer) return id;
        float d = std::hypot(x - at.x, y - at.y) + (area != myArea ? 1e6f : 0.0f);
        if (best < 0 || d < bestD) best = id, bestD = d;
    }
    return best;
}

void (*o_kill)(void*) = nullptr;
void H_kill(void* info) {
    auto& s = net::Net();
    void* story = info == g_players && s.Online() && s.IsHost() && !s.SharedLife() ? OurStoryMission() : nullptr;
    int id = story ? LivingPartner(g_down.by) : -1;
    if (id >= 0) {
        if (!g_down.on) {
            g_down = {true, (uint8_t)id, NowMs(), 0};
            chat::Add(TR("Вы погибли. Сейчас вы появитесь рядом с напарником.",
                         "You died. You will appear next to your partner in a moment."),
                      0xFFC8C8C8);
            LOGI("Down in the mission (%.8s): getting up beside player %d", (const char*)story + 0x10, id);
        }
        return;
    }
    if (g_down.on) LOGI("Down with no partner alive: the mission fails as the game has it");
    g_down = {};
    o_kill(info);
}

// alive again beside the partner, as the game's respawn makes CJ (RestorePlayerStuffDuringResurrection's part of it),
// with what he had: his guns, his stars, the clock
void Revive(void* me, uint8_t id) {
    void* copy = Copy(id);
    float x, y, z;
    int8_t area;
    int mode;
    if (!copy || !players::StateOf(id, x, y, z, area, mode)) return;
    float rot = players::RotationOf(id);
    auto* cm = InCar(copy) ? Field<uint8_t*>(Field<void*>(copy, kPedVehicle), kMatrix) : nullptr;
    CVector side = cm ? CVector{((CVector*)cm)->x * 2.5f, ((CVector*)cm)->y * 2.5f, 0.0f}  // its car's right
                      : CVector{std::cos(rot) * 1.5f, std::sin(rot) * 1.5f, 0.0f};
    CVector from = Pos(me), p = Pos(copy);
    CVector to{p.x + side.x, p.y + side.y, p.z};
    Cmd(0x04BB).I(area).Run();                  // SET_AREA_VISIBLE: its floor loads with the scene
    Cmd(0x03CB).F(to.x).F(to.y).F(to.z).Run();  // LOAD_SCENE: the screen is dark
    bool found = false;
    float gz = GroundZ ? GroundZ(to.x, to.y, to.z + 1.0f, &found, nullptr) : 0.0f;
    float feet = found ? gz : to.z - 1.0f;  // on the ground under a partner in the air too
    // out of the car he died in, as the game's own respawn takes him out (CGameLogic::Update): the dying in a car is no
    // task a warp ends, and the car would keep a dead driver
    if (InCar(me)) {
        void* v = Field<void*>(me, kPedVehicle);
        if (Field<void*>(v, kCarDriver) == me) {
            CleanUpOldReference(me, &Field<void*>(v, kCarDriver));
            Field<void*>(v, kCarDriver) = nullptr;
            auto& st = Field<uint8_t>(v, kCarTypeStatus);
            if ((st & 0xF8) != 0x28) st = (uint8_t)((st & 7) | 0x20);  // STATUS_ABANDONED, a wreck stays STATUS_WRECKED
        } else {
            RemovePassenger(v, me);
        }
        CleanUpOldReference(v, &Field<void*>(me, kPedVehicle));
        Field<void*>(me, kPedVehicle) = nullptr;
        Field<uint64_t>(me, kPedFlags) &= ~kInVehicle;
    }
    Field<float>(me, kHealth) = (float)Field<uint8_t>(g_players, kPlayerMaxHealth);
    Field<int32_t>(me, kDeathTime) = 0;
    Field<uint64_t>(me, kEntityFlags) = (Field<uint64_t>(me, kEntityFlags) | 0x80) & ~0x800ull;  // visible, kept in the world
    Field<uint32_t>(me, kPhysicalFlags) &= ~0x20000000u;  // bDestroyed, as the game's resurrection clears it
    if (Field<uint64_t>(me, kPedFlags) & kRemoveHead) {  // a katana took the head (as host-mission's respawn)
        Field<uint64_t>(me, kPedFlags) &= ~kRemoveHead;
        Field<int8_t>(me, kBodyPartToRemove) = -1;
    }
    SetInitialState(me, false);  // the death's tasks and state gone, on foot
    RestartNonPartialAnims(me);
    players::MoveTo(to.x, to.y, feet, area);
    Cmd(0x0173).I(GetPedRef(me)).F(rot * 57.29578f).Run();  // SET_CHAR_HEADING
    Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    Cmd(0x0373).Run();  // SET_CAMERA_BEHIND_PLAYER
    ResetWastedText();
    *g_gameState = 0;  // GAMELOGIC_STATE_PLAYING: no hospital
    *g_lastEvent = 0;
    LOGI("Up again beside player %d (area %d, %.0f m from where we fell)", id, area,
         std::sqrt((to.x - from.x) * (to.x - from.x) + (to.y - from.y) * (to.y - from.y)));
}

// The mission's people sent after our CJ (TASK_KILL_CHAR_ON_FOOT, task 1000) end that task the moment he falls, and
// nothing gives it again: after he got up they stood and did nothing for the rest of the mission (the PC's, 17.11).
// Who was after him is noted while he lives, and they get the task again as he gets up. Those that go for him by a
// relationship find him again themselves; a person handed to a partner's game has its tasks there.
std::vector<int> g_hunters;  // ped handles
void NoteHunters(void* me) {
    static uint64_t at = 0;
    // falling or down: the list of his last moment stays (the game calls KillPlayer only once he lies dead)
    if (g_down.on || !me || Field<float>(me, kHealth) <= 0.0f || NowMs() - at < 250) return;
    at = NowMs();
    g_hunters.clear();
    if (net::Net().SharedLife() || !OurStoryMission()) return;
    for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
        void* p = GetPed(h);
        if (!p || p == me || Field<void*>(p, kPlayerData) || players::CopyOf(p) >= 0 || Field<uint8_t>(p, kCreatedBy) != 2 ||
            !Field<void*>(p, kIntelligence))  // a mission's (PED_MISSION)
            continue;
        void* kill = FindActiveTask((uint8_t*)Field<void*>(p, kIntelligence) + 8, 1000);
        if (kill && Field<void*>(kill, kKillTarget) == me) g_hunters.push_back(h);
    }
}
void HuntAgain(void* me) {
    int given = 0, gone = 0, away = 0;  // the rest, for the log of a mission whose people stand still
    for (int h : g_hunters) {
        void* p = GetPed(h);
        uint16_t netId = p ? peds::NetIdOf(p) : 0;
        if (!p || Field<float>(p, kHealth) <= 0.0f || !Field<void*>(p, kIntelligence)) ++gone;
        else if (InCar(p) || (netId && !peds::OwnedByUs(netId))) ++away;  // in a car, or its tasks are another game's
        // also one that still has the task: it took our player for dead and does nothing more with it (the PC's bots,
        // 18.11), and ends soon
        else Cmd(0x05E2).I(h).I(GetPedRef(me)).Run(), ++given;  // TASK_KILL_CHAR_ON_FOOT
    }
    if (!g_hunters.empty())
        LOGI("Up again: %d of the %zu after our player before the fall go for him again (%d dead or gone, %d in a car or "
             "another game's)", given, g_hunters.size(), gone, away);
    g_hunters.clear();
}

// the fall plays, the screen goes dark, CJ gets up beside the partner; the partner dead too, or the mission over
// meanwhile: the game's own death (KillPlayer goes through the next frame)
void HostDownUpdate() {
    void* me = FindPlayerPed(-1);
    NoteHunters(me);
    if (!g_down.on) return;
    if (!me || Field<float>(me, kHealth) > 0.0f) {  // up by other means (a script's health, the game's respawn)
        g_down = {};
        return;
    }
    int id = LivingPartner(g_down.by);
    if (id < 0 || !OurStoryMission()) {
        g_down = {};
        return;
    }
    uint64_t now = NowMs();
    if (!g_down.fadeMs) {
        if (now - g_down.sinceMs < 1500) return;
        Cmd(0x016A).I(500).I(0).Run();  // DO_FADE out
        g_down.fadeMs = now;
        return;
    }
    if (now - g_down.fadeMs < 600) return;
    Revive(me, (uint8_t)id);
    HuntAgain(me);
    Cmd(0x016A).I(500).I(1).Run();  // DO_FADE in
    g_down = {};
}

}  // namespace

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    FindActiveTask = Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    GroundZ = Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    CleanUpOldReference = Fn<void (*)(void*, void**)>("_ZN7CEntity19CleanUpOldReferenceEPPS_");
    RemovePassenger = Fn<void (*)(void*, void*)>("_ZN8CVehicle15RemovePassengerEP4CPed");
    SetInitialState = Fn<void (*)(void*, bool)>("_ZN10CPlayerPed15SetInitialStateEb");
    RestartNonPartialAnims = Fn<void (*)(void*)>("_ZN4CPed22RestartNonPartialAnimsEv");
    ResetWastedText = Fn<void (*)()>("_ZN4CHud15ResetWastedTextEv");
    g_players = (uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    g_gameState = (uint8_t*)game::Addr("_ZN10CGameLogic9GameStateE");
    g_lastEvent = (uint32_t*)game::Addr("_ZN10CGameLogic15TimeOfLastEventE");
    if (!FindPlayerPed || !GetPed || !GetPedRef || !FindActiveTask || !CleanUpOldReference || !RemovePassenger ||
        !SetInitialState || !RestartNonPartialAnims || !ResetWastedText || !g_players || !g_gameState || !g_lastEvent) {
        LOGE("Deaths in the host's mission: the game's functions were not found, its own death stays");
        g_players = nullptr;
        return;
    }
    if (!game::Hook("_ZN11CPlayerInfo10KillPlayerEv", (void*)H_kill, (void**)&o_kill)) o_kill = nullptr;
}

void Update() {
    if (!g_players || !net::Net().Online()) return;
    SharedLifeUpdate();
    if (o_kill && net::Net().IsHost()) HostDownUpdate();
}

void OnWorldGone() {
    g_hunters.clear();  // people of the old world
    g_down = {};
}

void Clear() {
    g_deadBefore.clear();
    g_hunters.clear();
    g_down = {};
}

}  // namespace coop::storysender::life
