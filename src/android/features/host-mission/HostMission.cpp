#include "features/host-mission/HostMission.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <strings.h>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Clothes.h"
#include "shared/game/Game.h"
#include "shared/game/Overlay.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::hostmission {

std::function<void()> onEnd;
std::function<void()> onStart;
bool (*sceneHere)() = nullptr;
bool (*sideJoined)() = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { WEAPON_GIVE = 1, WEAPON_TAKE = 2, WEAPON_TAKE_ALL = 3 };
// CPed of the mobile build: weapons at 0x730 by 0x20 (type, state, clip, total), 13 slots
constexpr int kWeapons = 0x730, kWeaponSize = 0x20, kWeaponTotal = 0x0C, kSlots = 13;
constexpr float kOwnRulesFar = 150.0f;  // past the reach of the copies of the host's people: our own rules (the PC's)
constexpr uint32_t kSystem = 0xFFC8C8C8;  // the chat's colour of the game's own lines

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int32_t* g_maxWanted = nullptr;  // CWanted::MaximumWantedLevel
float* g_pedDensity = nullptr;   // CPopulation::PedDensityMultiplier
float* g_carDensity = nullptr;   // CCarCtrl::CarDensityMultiplier
// A cutscene loading or loaded here holds both densities at 0 and puts back what it found at its load
// (CCutsceneMgr::m_fPrevPedDensity, m_fPrevCarDensity, put back by DeleteCutsceneData_overlay): taken from the live
// values, the host's mission end put back 0 and the streets stayed empty (the PC's 30.10). Meanwhile those are ours.
float* g_prevPeds = nullptr;
float* g_prevCars = nullptr;
const int32_t* g_sceneLoad = nullptr;  // CCutsceneMgr::ms_cutsceneLoadStatus
// CCullZones::bMilitaryZonesDisabled (SET_DISABLE_MILITARY_ZONES): on, CCullZones::Update gives 5 stars inside Area 69.
// "Black Project" turns them off for its player, and the partner got 5-6 stars there beside the host (the PC's #106).
uint8_t* g_noMilitary = nullptr;
void* (*FindPlayerWanted)(int) = nullptr;

bool g_hostMission = false;
std::string g_name;  // its script's (G_MISSION_START)

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}

// the host's copy within that range of our player, in the same area
bool NearHost(float range) {
    void* me = FindPlayerPed(-1);
    int h = players::HandleOf(net::Net().HostId());
    void* host = h >= 0 ? GetPed(h) : nullptr;
    if (!me || !host || game::PlayerArea(me) != Field<int8_t>(host, 0x4B)) return false;
    CVector a = PosOf(me), b = PosOf(host);
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)) < range;
}

// ---- weapons: what the mission gave goes at its end only if it took it; our own gun it pushed out of its slot comes
// back when it takes its own (a slot holds one weapon)
struct Pending {
    int weapon, ammo;
    bool inHand, own = false;  // own: our gun back in its slot, no mission's
};
std::vector<Pending> g_toGive;                  // waiting for the gun's model
std::set<int> g_missionWeapons;                 // given by the host's mission
std::map<int, std::pair<int, int>> g_replaced;  // a mission weapon -> our own one it pushed out (type, ammo)

int WeaponModel(int weapon) {
    int model = -1;
    Cmd(0x0781).I(weapon).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    return model;
}

void Give(void* me, const Pending& p) {
    int h = GetPedRef(me);
    int slots[kSlots][2];
    for (int i = 0; i < kSlots; ++i)
        slots[i][0] = Field<int32_t>(me, kWeapons + i * kWeaponSize), slots[i][1] = Field<int32_t>(me, kWeapons + i * kWeaponSize + kWeaponTotal);
    Cmd(0x01B2).I(h).I(p.weapon).I(std::clamp(p.ammo, 1, 99999)).Run();  // GIVE_WEAPON_TO_CHAR
    Cmd(0x017B).I(h).I(p.weapon).I(std::clamp(p.ammo, 1, 99999)).Run();  // SET_CHAR_AMMO: the host's count, not ours + it
    if (p.inHand) Cmd(0x01B9).I(h).I(p.weapon).Run();                     // SET_CURRENT_CHAR_WEAPON
    if (p.own) return;
    for (int i = 0; i < kSlots; ++i)
        if (slots[i][0] > 0 && slots[i][0] != p.weapon && Field<int32_t>(me, kWeapons + i * kWeaponSize) == p.weapon &&
            !g_replaced.count(p.weapon))
            g_replaced[p.weapon] = {slots[i][0], slots[i][1]};
    g_missionWeapons.insert(p.weapon);
    LOGI("The host's mission gave CJ weapon %d (%d): ours too", p.weapon, p.ammo);
}

void TakeBack(void* me, int weapon) {
    int h = GetPedRef(me);
    Cmd(0x0555).I(h).I(weapon).Run();  // REMOVE_WEAPON_FROM_CHAR
    if (auto it = g_replaced.find(weapon); it != g_replaced.end()) {
        g_toGive.push_back({it->second.first, it->second.second, false, true});
        g_replaced.erase(it);
    }
}

void HandleWeapon(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    int weapon = r.U8();
    int ammo = r.I32();
    bool inHand = r.U8() != 0;
    Vec3 at = op == WEAPON_TAKE_ALL ? r.Vec() : Vec3{};
    void* me = FindPlayerPed(-1);
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || !me) return;
    if (op == WEAPON_TAKE_ALL) {
        CVector p = PosOf(me);
        if (std::hypot(p.x - at.x, p.y - at.y) > 150.0f && !NearHost(150.0f)) return;  // only by the host (a prison, a search)
        Cmd(0x048F).I(GetPedRef(me)).Run();  // REMOVE_ALL_CHAR_WEAPONS
        g_toGive.clear(), g_missionWeapons.clear(), g_replaced.clear();
        chat::Add(TR("Вы тоже остались без оружия, как и CJ хоста.", "You have lost all your weapons, just like the host's CJ."), kSystem);
        return;
    }
    if (weapon <= 0 || weapon > 46) return;
    if (op == WEAPON_GIVE) g_toGive.push_back({weapon, ammo, inHand});
    else if (g_missionWeapons.erase(weapon)) TakeBack(me, weapon);
}

// ---- the rules
struct Policy {
    int max = 6;
    uint8_t backOff = 0;  // CWanted's bits: 1 the police ignore the player, 4 everybody does
    float mult = 1.0f, peds = 1.0f, cars = 1.0f;
    uint8_t noMilitary = 0;
};
Policy g_host, g_own;
bool g_hostRules = false;  // the host's mission sent its rules
bool g_applied = false;    // the host's rules are on ours now (g_own keeps ours)

bool SceneLoaded() { return g_sceneLoad && *g_sceneLoad != 0; }

void Apply(const Policy& p) {
    Cmd(0x01F0).I(p.max).Run();                         // SET_MAX_WANTED_LEVEL
    Cmd(0x03C7).F(p.mult).Run();                        // SET_WANTED_MULTIPLIER
    Cmd(0x01F7).I(0).I((p.backOff & 1) ? 1 : 0).Run();  // SET_POLICE_IGNORE_PLAYER
    Cmd(0x03BF).I(0).I((p.backOff & 4) ? 1 : 0).Run();  // SET_EVERYONE_IGNORE_PLAYER
    bool scene = SceneLoaded() && g_prevPeds && g_prevCars;  // the scene's 0 stays, its end puts these back
    if (float* peds = scene ? g_prevPeds : g_pedDensity) *peds = p.peds;
    if (float* cars = scene ? g_prevCars : g_carDensity) *cars = p.cars;
    if (g_noMilitary) *g_noMilitary = p.noMilitary;
}

// past the reach of the copies of the host's people (150 m), or on a street with the host indoors: not at its mission (the
// PC's FarFromHost: indoors the host's rules hold, "Home Invasion" keeps its house empty so)
bool FarFromHost() {
    void* me = FindPlayerPed(-1);
    float x, y, z;
    int8_t area;
    int mode;
    if (!me || !players::StateOf(net::Net().HostId(), x, y, z, area, mode)) return true;
    CVector p = PosOf(me);
    return Field<int8_t>(me, 0x4B) == 0 && (area != 0 || std::hypot(x - p.x, y - p.y) > kOwnRulesFar);
}

void KeepRules() {
    bool want = g_hostRules && g_hostMission && !FarFromHost();
    if (want && !g_applied) {
        const uint8_t* wanted = FindPlayerWanted ? (const uint8_t*)FindPlayerWanted(-1) : nullptr;
        bool scene = SceneLoaded() && g_prevPeds && g_prevCars;
        g_own = {g_maxWanted ? *g_maxWanted : 6, (uint8_t)(wanted ? wanted[0x1E] & 5 : 0), wanted ? Field<float>(wanted, 0x14) : 1.0f,
                 scene ? *g_prevPeds : g_pedDensity ? *g_pedDensity : 1.0f, scene ? *g_prevCars : g_carDensity ? *g_carDensity : 1.0f,
                 (uint8_t)(g_noMilitary && *g_noMilitary ? 1 : 0)};
        g_applied = true;
        Apply(g_host);
        LOGI("By the host: its mission's rules (max wanted %d, multiplier %.2f, people %.2f, cars %.2f)", g_host.max, g_host.mult,
             g_host.peds, g_host.cars);
    } else if (!want && g_applied) {
        g_applied = false;
        Apply(g_own);
        LOGI("Far from the host or its mission over: our own rules");
    }
}

void HandlePolicy(uint8_t from, Reader& r) {
    uint8_t max = r.U8(), backOff = r.U8();
    float mult = r.F32();
    uint8_t city = r.U8();  // the cities the host's story opened (STAT_CITY_UNLOCKED)
    bool clearWanted = r.U8() != 0;
    float peds = r.F32(), cars = r.F32();
    uint8_t stars = r.U8();
    uint8_t noMilitary = r.U8() ? 1 : 0;
    bool cityOnly = r.Ok() && r.Remaining() >= 1 && r.U8() != 0;  // a phone host outside its mission (10.12, #190)
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || !FindPlayerPed(-1) || max > 6 || !(mult >= 0.0f && mult <= 10.0f) ||
        !(peds >= 0.0f && peds <= 10.0f) || !(cars >= 0.0f && cars <= 10.0f))
        return;
    // the world we play is the host's story's: the cities it opened are open here too, or the countryside its story takes
    // us to gave 4 stars past the forbidden territories (CGameLogic::SetPlayerWantedLevelForForbiddenTerritories)
    int ours = -1;
    Cmd(0x0652).I(181).Out(&ours).Run();  // GET_INT_STAT STAT_CITY_UNLOCKED
    if (city <= 4 && ours >= 0 && city > ours) {
        // CStats::StatTypesInt: an int stat at (id - 120) * 4 (CStats::SetStatValue). Ours goes into our saves and comes
        // back at the session's end (game::overlay): our own story opens the cities in its own time
        static auto* ints = (uint8_t*)game::Addr("_ZN6CStats12StatTypesIntE");
        if (ints) game::overlay::Keep(ints + (181 - 120) * 4, 4);
        Cmd(0x0629).I(181).I(city).Run();  // SET_INT_STAT
        LOGI("The host's story opened city level %u (ours %d)", city, ours);
    }
    if (cityOnly) return;  // its free roam's rules are no mission's: ours stand
    g_host = {max, (uint8_t)(backOff & 5), mult, peds, cars, noMilitary};
    g_hostRules = true;
    if (g_applied) Apply(g_host);
    KeepRules();
    if (!g_applied) return;
    if (clearWanted) {
        const uint8_t* wanted = FindPlayerWanted ? (const uint8_t*)FindPlayerWanted(-1) : nullptr;
        bool had = wanted && Field<int32_t>(wanted, 0x2C) > 0;  // CWanted::m_nWantedLevel
        Cmd(0x0110).I(0).Run();  // CLEAR_WANTED_LEVEL
        if (had) LOGI("The host's mission cleared the wanted level: ours too");
    }
    // the mission's stars where its police come: by the host, not across the map
    int level = stars & 0x7F;  // bit 7: no drop
    if (level <= 6 && NearHost(kOwnRulesFar)) {
        Cmd(stars & 0x80 ? 0x010E : 0x010D).I(0).I(level).Run();  // ALTER_WANTED_LEVEL_NO_DROP, ALTER_WANTED_LEVEL
        LOGI("The host's mission set %d stars: ours too", level);
    }
}

// What the host's mission puts on its player we wear as well, over our own look, until it takes it off or ends
// (G_MISSION_LOOK, the PC's): the balaclava of "Home Invasion". CPedClothesDesc as the PC's (0x78 bytes: 10 model keys,
// 18 texture keys, fat, muscle; CPed::m_pPlayerData +0x540, its m_pPedClothesDesc +0x08), CClothes::RebuildPlayer;
// at the wheel it waits for our player on foot (PEDSTATE_DRIVING 50, CPed::m_ePedState +0x54C). Our own look goes into
// our saves meanwhile (game::overlay) and comes back.
constexpr int kClothesKeys = 28, kPlayerData = 0x540, kClothesDesc = 0x08, kPedState = 0x54C;
uint32_t g_ownKeys[kClothesKeys], g_wantKeys[kClothesKeys];
bool g_ownKeysSet = false, g_lookPending = false;
void (*RebuildPlayer)(void*, bool) = nullptr;

uint32_t* ClothesOf(void* me) {
    void* data = me ? Field<void*>(me, kPlayerData) : nullptr;
    return data ? Field<uint32_t*>(data, kClothesDesc) : nullptr;
}

void ApplyMissionLook(bool evenDriving = false) {
    void* me = FindPlayerPed(-1);
    uint32_t* keys = ClothesOf(me);
    g_lookPending = keys && !evenDriving && Field<int32_t>(me, kPedState) == 50;
    if (!keys || g_lookPending || !RebuildPlayer) return;
    memcpy(keys, g_wantKeys, sizeof g_wantKeys);
    RebuildPlayer(me, false);
    if (!g_ownKeysSet) game::overlay::Drop(keys);  // our own look on again: nothing of the host's to keep out of a save
}

void RestoreOwnLook(bool evenDriving = false) {
    if (!g_ownKeysSet) return;
    memcpy(g_wantKeys, g_ownKeys, sizeof g_wantKeys);
    g_ownKeysSet = false;
    ApplyMissionLook(evenDriving);
    LOGI("The mission's clothes are off, our own look again");
}

void HandleMissionLook(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    uint32_t* keys = ClothesOf(FindPlayerPed(-1));
    if (from != net::Net().HostId() || net::Net().IsHost() || !keys || n > kClothesKeys) return;
    uint32_t want[kClothesKeys];
    memcpy(want, g_ownKeysSet ? g_ownKeys : keys, sizeof want);
    for (int k = 0; k < n; ++k) {
        uint8_t i = r.U8();
        uint32_t key = r.U32();
        if (!r.Ok() || i >= kClothesKeys) return;
        want[i] = key;
    }
    if (!n) return RestoreOwnLook();
    // the host's pieces this game lacks off, a body it lacks not put on (game::clothes: the builder crashed on them)
    if (game::clothes::TakeOffUnknown(want) < 0) return;
    if (!g_ownKeysSet) {
        memcpy(g_ownKeys, keys, sizeof g_ownKeys);
        g_ownKeysSet = true;
        game::overlay::Keep(keys, sizeof g_ownKeys);
    }
    memcpy(g_wantKeys, want, sizeof want);
    ApplyMissionLook();
    LOGI("The host's mission dresses us: %u keys", n);
}

void HandleStart(uint8_t from, Reader& r) {
    std::string name = r.Str(16);
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost()) return;
    if (!g_hostMission) chat::Add(Format(TR("Игрок %s начал миссию.",
                                            "%s has started a mission."), net::Net().PeerName(from).c_str()), kSystem);
    g_hostMission = true;
    g_name = name;
    if (onStart) onStart();
    LOGI("Host mission started (%s)", name.c_str());
}

void HandleEnd(uint8_t from, Reader& r) {
    if (from != net::Net().HostId() || net::Net().IsHost()) return;
    // passed: the last mission here too, over our own for the session: a save of the host's world is named by it (our own
    // save keeps the name of its story)
    std::string passed = r.Remaining() ? r.Str(8) : "";
    static auto* last = (char*)game::Addr("_ZN6CStats21LastMissionPassedNameE");  // 8 bytes
    if (last && r.Ok() && !passed.empty() && std::all_of(passed.begin(), passed.end(), [](unsigned char c) { return isalnum(c) || c == '_'; })) {
        game::overlay::Keep(last, 8);
        memset(last, 0, 8), strncpy(last, passed.c_str(), 7);
    }
    if (g_hostMission) chat::Add(TR("Миссия закончилась.", "The mission is over."), kSystem);
    g_hostMission = false;
    g_hostRules = false;
    g_toGive.clear();
    // what the mission did not take back stays (the host keeps it too)
    g_missionWeapons.clear(), g_replaced.clear();
    KeepRules();
    RestoreOwnLook();
    if (onEnd) onEnd();
    LOGI("Host mission ended");
}

void HandleReward(uint8_t from, Reader& r) {
    int32_t money = r.I32();
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || !FindPlayerPed(-1) || money <= 0 || money > 10000000) return;
    Cmd(0x0109).I(0).I(money).Run();  // ADD_SCORE
    chat::Add(Format(TR("Награда за миссию: $%d.", "Mission reward: $%d."), money), kSystem);
}

// A partner starts none of its own game's story missions: the story is the host's, its missions run in the host's game
// and show here (the PC's CanPlayerStartMission hook). Its own side activities it does as in a game of its own (the
// PC's SideThread): the threads of these below, and any script outside main.scm (a streamed one: a shop, a gym's
// machine; another mod's). Not while the host's mission runs, as on the PC.
const char* const kSideThreads[] = {
    "gym",                               // gyms (GYMLS, GYMSF, GYMLV)
    "trace", "hotr", "kicks", "bloodr",  // race tournament and driving school, hotring, Kick Start, Blood Bowl
    "tri", "psch", "bikes", "bschoo",    // TRIA, flight school, bike school, boat school
    "shoot", "trucks", "quarrys",        // Ammu-Nation range, trucking, quarry
    "trainsl",                           // the stations' travel (the train)
    "adplane",                           // the airports' tickets
    "psave1",                            // the save points: each saves his own game
    "gfagnt",                            // the girlfriends' dates
};
bool (*o_canStart)(void*) = nullptr;
bool HookCanStart(void* player) {
    bool ok = o_canStart(player);
    auto& session = net::Net();
    void* script = game::CurrentScript();
    if (!ok || !session.Online() || !script) return ok;
    const char* name = (const char*)script + 0x10;
    if (SideThread(name)) {
        // In another player's side activity our own one at its marker does not begin: its trigger takes the control and
        // fades out before the launch, which side-jobs then ends at once, every 0.27 s (the PC's trucking 01.12: the one who
        // joined stood in RS Haul's marker by the owner). The airport's tickets and the dates launch no mission.
        bool launches = strncmp(name, "adplane", 8) && strncmp(name, "gfagnt", 8);
        if (launches && sideJoined && sideJoined()) return false;
        return session.IsHost() || !g_hostMission;
    }
    if (session.IsHost()) return ok;
    static uint8_t* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    static int32_t* mainSize = (int32_t*)game::Addr("_ZN11CTheScripts14MainScriptSizeE");
    uint8_t* ip = Field<uint8_t*>(script, 0x20);
    if (!space || !mainSize || ip < space || ip >= space + *mainSize) return ok;  // not main.scm's: its own business
    return false;  // a story mission's trigger of main.scm: the host's story
}

}  // namespace

// 3.5 m at the right of the host's car, bike or quad, on the ground there (CVehicle's type 0x738: 0 a car, 1 a monster
// truck, 2 a quad, 9 a bike, 10 a BMX); none by one in the air or on the water
bool BesideHostsRide(uint8_t host, game::CVector& pos, float& heading) {
    static auto groundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    void* v = vehicles::VehicleOf(players::RideOf(host));
    auto* m = v ? game::Field<uint8_t*>(v, 0x18) : nullptr;
    int type = v ? game::Field<int32_t>(v, 0x738) : -1;
    if (!m || !groundZ || (type > 2 && type != 9 && type != 10)) return false;
    const auto& right = *(const game::CVector*)m;
    const auto& forward = *(const game::CVector*)(m + 0x10);
    const auto& at = *(const game::CVector*)(m + 0x30);
    game::CVector q{at.x + right.x * 3.5f, at.y + right.y * 3.5f, at.z};
    bool found = false;
    float z = groundZ(q.x, q.y, q.z + 2.0f, &found, nullptr);
    if (!found || std::fabs(z - q.z) > 3.0f) return false;  // no ground beside it here: the hospital, as before
    pos = {q.x, q.y, z + 1.0f};
    heading = std::atan2(-forward.x, forward.y) * 57.29578f;
    return true;
}

// The PC's HookRestorePlayer (CGameLogic::RestorePlayerStuffDuringResurrection: the player, the place, the heading in
// degrees):
//  * killed or busted in the host's mission (its enemies go for every player): back by the host, not at a hospital across
//    the map while the mission goes on; only one who died within 300 m of the host outside, on foot at its right, or
//    beside its car, bike or quad on the ground (the PC's #178, 13.12: riding with the host or after it the partner came
//    back at the hospital, only a host on foot counted);
//  * two players come back at the same hospital or police door, one inside the other: ours 1.5 m to the right when
//    another player's copy stands there;
//  * a katana's forced kill takes the head off (CPed::RemoveBodyPart: 0x8000 of the flags at 0x584, the part at 0x930)
//    and a respawn never puts it back: another player's copy's katana does it to us.
void (*o_restore)(void*, game::CVector, float) = nullptr;
void H_restore(void* player, game::CVector pos, float heading) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    auto& s = net::Net();
    if (player && player == me && s.Online() && !s.IsHost() && Running()) {
        float x = 0, y = 0, z = 0;
        int8_t area = 0;
        int mode = -1;
        auto* m = game::Field<uint8_t*>(player, 0x18);
        game::CVector at = m ? *(game::CVector*)(m + 0x30) : pos;
        if (players::StateOf(s.HostId(), x, y, z, area, mode) && area == 0 && !players::Dead(s.HostId()) &&
            std::hypot(at.x - x, at.y - y) < 300.0f) {
            float h = players::RotationOf(s.HostId());
            if (mode == 0) {
                pos = {x + std::cos(h) * 2.0f, y + std::sin(h) * 2.0f, z};  // at its right
                // a diving host: at the surface over it (the respawn puts the body's middle 1 m over pos: CPed::Teleport)
                if (float mid = pos.z + 1.0f; players::UpToSurface(s.HostId(), pos.x, pos.y, mid)) pos.z = mid - 1.0f;
                heading = h * 57.29578f;
                LOGI("Respawn by the host: its mission goes on");
            } else if (BesideHostsRide(s.HostId(), pos, heading)) {
                LOGI("Respawn by the host, beside its vehicle: its mission goes on");
            }
        }
    }
    if (player && player == me && s.Online())
        for (auto& [id, peer] : s.Peers()) {
            float x = 0, y = 0, z = 0;
            int8_t area = 0;
            int mode = -1;
            if (id == s.MyId() || !players::StateOf(id, x, y, z, area, mode)) continue;
            if (std::hypot(x - pos.x, y - pos.y) > 1.5f || std::fabs(z - pos.z) > 3.0f) continue;
            float h = heading * 0.0174533f;  // degrees: 0 faces north, the right is (cos, sin)
            pos = {pos.x + std::cos(h) * 1.5f, pos.y + std::sin(h) * 1.5f, pos.z};
            LOGI("Respawn 1.5 m aside: player %d stands at the door", id);
            break;
        }
    if (player && player == me && (game::Field<uint64_t>(player, 0x584) & 0x8000)) {
        game::Field<uint64_t>(player, 0x584) &= ~0x8000ull;
        game::Field<int8_t>(player, 0x930) = -1;  // as the constructor sets it
        LOGI("Respawn: the head is back");
    }
    o_restore(player, pos, heading);
}

// The PC's FollowHost for a partner of the host's story mission:
//  * the host flies with a jetpack in it (Zero's, the desert's, every mission since the PC's 04.11): one of our own too,
//    once for each one the host puts on, within 150 m in its area;
//  * no seat left for us in the host's vehicle (a bike, Ryder's Picador with Ryder, Sweet's Greenwood full of the gang,
//    Smoke's bike with the host behind him; a seat a copy of the host's people walks to is taken too): one like it beside
//    us (players::CarBeside), we sit at its wheel; a plane or a helicopter the host pilots too, not Zero's toys. Three or
//    four players: the second and the third ride in the first one's vehicle while it has a seat (the PC's SeatWithFirst,
//    the first seats for the partners before us who have not sat yet), waiting 8 s for it, then one of their own.
//  Only within 150 m of the host outside, on foot, alive, loose (not on a turret, a jetpack, a seat aboard), with the
//  controls ours, out of a minigame and of a car's door. CVehicle: driver 0x5A0, passengers 0x5A8, m_nMaxPassengers 0x5EC,
//  subclass 0x738; CPed: in a vehicle 0x585 bit 0, its vehicle 0x708, attached 0x150, area 0x4B; the pad's controls 0x110.
uint64_t g_followAt = 0, g_firstWaitMs = 0;
bool g_jetpackGiven = false;
int g_ownFor = -1, g_firstWaitFor = -1;
void* (*FindActiveTask)(const void*, int) = nullptr;  // CTaskManager::FindActiveTaskByType
void* (*JetpackTask)(const void*) = nullptr;         // CPedIntelligence::GetTaskJetPack
int (*GetVehicleRef)(void*) = nullptr;
void* (*GetPad)(int) = nullptr;
const bool* g_cutsceneOn = nullptr;
const uint8_t* g_miniGame = nullptr;

bool InVehicle(void* ped) { return (game::Field<uint8_t>(ped, 0x585) & 1) && game::Field<void*>(ped, 0x708); }
game::CVector Pos(void* e) {
    auto* m = game::Field<uint8_t*>(e, 0x18);
    return m ? *(game::CVector*)(m + 0x30) : game::Field<game::CVector>(e, 0x08);
}
float Dist(const game::CVector& a, const game::CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
bool Doing(void* ped, int type) {
    void* intel = game::Field<void*>(ped, 0x538);
    return intel && FindActiveTask && FindActiveTask((uint8_t*)intel + 8, type);
}
bool HasJetpack(void* ped) {
    void* intel = game::Field<void*>(ped, 0x538);
    return intel && JetpackTask && JetpackTask(intel);
}

bool SeatWithFirst(int model, int rank, void* me) {
    auto& s = net::Net();
    uint8_t first = 0xFF;
    for (auto& [id, peer] : s.Peers())
        if (id != s.HostId() && id != s.MyId() && players::PartnerRank(id) == 0) first = id;
    int fh = first != 0xFF ? players::HandleOf(first) : -1;
    void* fp = fh >= 0 && GetPed ? GetPed(fh) : nullptr;
    void* v = fp && InVehicle(fp) ? game::Field<void*>(fp, 0x708) : nullptr;
    if (!v || game::Field<void*>(v, 0x5A0) != fp || game::Field<int16_t>(v, 0x32) != model || Dist(Pos(v), Pos(me)) > 150.0f) return false;
    std::vector<int> open;
    for (int i = 0; i < std::min<int>(game::Field<uint8_t>(v, 0x5EC), 8); ++i)
        if (!players::SeatTaken(v, i)) open.push_back(i);
    size_t ahead = 0;
    for (auto& [id, peer] : s.Peers()) {
        int r = players::PartnerRank(id);
        if (id == s.HostId() || id == s.MyId() || r < 1 || r >= rank) continue;
        int h = players::HandleOf(id);
        void* p = h >= 0 ? GetPed(h) : nullptr;
        if (!(p && InVehicle(p) && game::Field<void*>(p, 0x708) == v)) ++ahead;
    }
    if (ahead >= open.size()) return false;
    game::Cmd(0x0430).I(GetPedRef(me)).I(GetVehicleRef(v)).I(open[ahead]).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    chat::Add(Format(TR("Рядом с хостом нет места. Вы едете с игроком %s.",
                        "There is no room with the host. You are riding with %s."), s.PeerName(first).c_str()),
              kSystem);
    LOGI("The host is in a vehicle with no seat for us (model %d): we ride in the first partner's (seat %d)", model, open[ahead]);
    return true;
}

void FollowHost() {
    auto& s = net::Net();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!s.Online() || s.IsHost() || !me || !Running() || !GetPed || !GetPedRef || !GetVehicleRef || (g_cutsceneOn && *g_cutsceneOn) ||
        InVehicle(me) || NowMs() - g_followAt < 1000)
        return;
    int hh = players::HandleOf(s.HostId());
    void* hp = hh >= 0 ? GetPed(hh) : nullptr;
    if (!hp) return;
    game::CVector hpos = Pos(hp), mpos = Pos(me);
    float d = Dist(hpos, mpos);
    bool hostJetpack = players::Jetpack(s.HostId());
    if (!hostJetpack) g_jetpackGiven = false;
    if (hostJetpack && !g_jetpackGiven && !HasJetpack(me) && d < 150.0f && game::PlayerArea(me) == game::Field<int8_t>(hp, 0x4B)) {
        g_followAt = NowMs();
        if (!game::ModelReady(370)) return;  // the jetpack's model, in a frame or two
        g_jetpackGiven = true;
        game::Cmd(0x07A7).I(GetPedRef(me)).Run();  // TASK_JETPACK
        chat::Add(TR("Вам тоже выдан реактивный ранец. Летите за хостом.", "You have a jetpack too. Follow the host."), kSystem);
        LOGI("The host flies with a jetpack (%s): one for us too", Name().c_str());
        return;
    }
    void* hv = InVehicle(hp) ? game::Field<void*>(hp, 0x708) : nullptr;
    int model = hv ? game::Field<int16_t>(hv, 0x32) : 0, type = hv ? game::Field<int32_t>(hv, 0x738) : -1;
    bool land = type == 0 || type == 1 || type == 2 || type == 9 || type == 10;  // a car, a monster truck, a quad, bikes
    bool rc = model == 441 || model == 464 || model == 465 || model == 501 || model == 564 || model == 594;  // Zero's toys
    bool air = !rc && (type == 3 || type == 4) && game::Field<void*>(hv, 0x5A0) == hp;
    bool full = hv && game::Field<void*>(hv, 0x5A0);
    for (int i = 0; hv && i < std::min<int>(game::Field<uint8_t>(hv, 0x5EC), 8); ++i)
        full = full && (game::Field<void*>(hv, 0x5A8 + i * 8) || peds::SeatClaimed(hv, i));
    int hvRef = hv ? GetVehicleRef(hv) : -1;
    if (!hv || hvRef == g_ownFor || !(land || air) || !full || d > 150.0f || game::Field<int8_t>(me, 0x4B) != 0) return;
    // straight in, so not out of what holds it now: it waits for the next try
    void* pad = GetPad ? GetPad(0) : nullptr;
    if (game::Field<float>(me, 0x6AC) <= 0.0f || game::Field<void*>(me, 0x150) || HasJetpack(me) || (pad && game::Field<uint16_t>(pad, 0x110)) ||
        (g_miniGame && *g_miniGame) || Doing(me, 701) || Doing(me, 700) || Doing(me, 712))  // the car's doors
        return;
    g_followAt = NowMs();  // a try every second until the model is in and there is room
    if (int rank = players::PartnerRank(s.MyId()); rank >= 1) {
        if (g_firstWaitFor != hvRef) g_firstWaitFor = hvRef, g_firstWaitMs = NowMs();
        if (SeatWithFirst(model, rank, me)) {
            g_ownFor = hvRef;
            return;
        }
        if (NowMs() - g_firstWaitMs < 8000) return;
    }
    int car = players::CarBeside(model);
    if (car < 0) return;
    g_ownFor = hvRef;
    game::Cmd(0x036A).I(GetPedRef(me)).I(car).Run();  // WARP_CHAR_INTO_CAR
    game::Cmd(0x01C3).I(car).Run();                   // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary vehicle from now on
    chat::Add(type == 4    ? TR("Рядом с хостом нет места. Вот ваш самолёт.", "There is no room with the host. Here is your plane.")
              : type == 3  ? TR("Рядом с хостом нет места. Вот ваш вертолёт.", "There is no room with the host. Here is your helicopter.")
              : type == 10 ? TR("Рядом с хостом нет места. Вот ваш велосипед.", "There is no room with the host. Here is your bicycle.")
              : type == 9  ? TR("Рядом с хостом нет места. Вот ваш мотоцикл.", "There is no room with the host. Here is your motorbike.")
                           : TR("Рядом с хостом нет места. Вот ваша машина.", "There is no room with the host. Here is your vehicle."),
              kSystem);
    LOGI("The host is in a vehicle with no seat for us (model %d): one for us too, we sit in it", model);
}

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    g_maxWanted = (int32_t*)game::Addr("_ZN7CWanted18MaximumWantedLevelE");
    g_pedDensity = (float*)game::Addr("_ZN11CPopulation20PedDensityMultiplierE");
    g_carDensity = (float*)game::Addr("_ZN8CCarCtrl20CarDensityMultiplierE");
    g_prevPeds = (float*)game::Addr("_ZN12CCutsceneMgr17m_fPrevPedDensityE");
    g_prevCars = (float*)game::Addr("_ZN12CCutsceneMgr17m_fPrevCarDensityE");
    g_sceneLoad = (const int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE");
    g_noMilitary = (uint8_t*)game::Addr("_ZN10CCullZones22bMilitaryZonesDisabledE");
    FindPlayerWanted = game::Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    game::Hook("_ZN10CPlayerPed21CanPlayerStartMissionEv", (void*)HookCanStart, (void**)&o_canStart);
    game::Hook("_ZN10CGameLogic36RestorePlayerStuffDuringResurrectionEP10CPlayerPed7CVectorf", (void*)H_restore, (void**)&o_restore);
    FindActiveTask = game::Fn<decltype(FindActiveTask)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    JetpackTask = game::Fn<decltype(JetpackTask)>("_ZNK16CPedIntelligence14GetTaskJetPackEv");
    GetVehicleRef = game::Fn<decltype(GetVehicleRef)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    GetPad = game::Fn<decltype(GetPad)>("_ZN4CPad6GetPadEi");
    g_cutsceneOn = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    g_miniGame = (const uint8_t*)game::Addr("_ZN11CTheScripts19bMiniGameInProgressE");
    RebuildPlayer = game::Fn<void (*)(void*, bool)>("_ZN8CClothes13RebuildPlayerEP10CPlayerPedb");
    auto& session = net::Net();
    session.SetHandler(proto::G_MISSION_START, HandleStart);
    session.SetHandler(proto::G_MISSION_END, HandleEnd);
    session.SetHandler(proto::G_MISSION_REWARD, HandleReward);
    session.SetHandler(proto::G_MISSION_WEAPON, HandleWeapon);
    session.SetHandler(proto::G_MISSION_POLICY, HandlePolicy);
    session.SetHandler(proto::G_MISSION_LOOK, HandleMissionLook);
}

// Who our player aims at, when it changes, for the host's mission (G_PLAYER_AIM AIM_PED, the PC's SendAim): its
// IS_PLAYER_TARGETTING_CHAR asks about its own player, and the host's game answers it for the partners too by what they
// tell. The touch controls lock on (CPed's weapon target, 0x8E0: SetWeaponLockOnTarget); a person of the network only.
void SendAim(void* me) {
    static uint16_t sent = 0;
    uint16_t now = 0;
    if (g_hostMission && !net::Net().IsHost()) {
        void* target = Field<void*>(me, 0x8E0);
        if (target && (Field<uint8_t>(target, 0x5A) & 7) == 3) now = peds::NetIdOf(target);  // CEntity's type 3: a ped
    }
    if (now == sent) return;
    sent = now;
    Writer w(proto::G_PLAYER_AIM);
    w.U8(1);  // AIM_PED
    w.U16(now);
    net::Net().Send(proto::CH_RELIABLE, w);
}

bool SideThread(const char* name) {
    for (const char* side : kSideThreads)
        if (name && !strncmp(name, side, 8)) return true;
    return false;
}

bool Running() { return g_hostMission; }

void MissionWeaponUnder(int& type, int& ammo) {
    if (net::Net().IsHost() || !g_missionWeapons.count(type)) return;
    auto it = g_replaced.find(type);
    type = it != g_replaced.end() ? it->second.first : 0;
    ammo = it != g_replaced.end() ? it->second.second : 0;
}
std::string Name() { return g_hostMission ? g_name : std::string(); }
void ForgetOwnRide() { g_ownFor = -1; }

// Riding with the host in a car one of its mission's people drives (Sweet's of "Tagging Up Turf"): the host got out at
// the tags, the partner did not in time and was driven off with Sweet to the next district, then moved with the car
// back to the yard (the PC's LeaveWithHost, 26.10). Out with the host.
void LeaveWithHost(void* me) {
    static bool hostWasIn = false;
    void* car = (Field<uint8_t>(me, 0x585) & 1) ? Field<void*>(me, 0x708) : nullptr;  // bInVehicle, m_pVehicle
    int hh = players::HandleOf(net::Net().HostId());
    void* host = hh >= 0 ? GetPed(hh) : nullptr;
    bool hostIn = car && host && (Field<uint8_t>(host, 0x585) & 1) && Field<void*>(host, 0x708) == car;
    void* driver = car ? Field<void*>(car, 0x5A0) : nullptr;
    if (hostWasIn && !hostIn && g_hostMission && !(sceneHere && sceneHere()) && driver && driver != me &&
        !Field<void*>(driver, kPlayerData) && players::CopyOf(driver) < 0) {
        static auto getVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
        if (getVehicleRef) Cmd(0x05CD).I(GetPedRef(me)).I(getVehicleRef(car)).Run();  // TASK_LEAVE_CAR
        LOGI("The host got out of the car its mission's driver drives: so do we");
    }
    hostWasIn = hostIn;
}

// "Mike Toreno" (DRIV3) raises $7200 (mainv1.scm's $12744, VarMap): APCHECK then opens the SF airport's main gate as its
// player comes within 65 m, its guard lying dead. Only the host's game ran the mission, and the partner came to a shut
// gate (the PC's 29.10). Every frame while it runs: a world taken meanwhile brings it down. The variable is one of the
// story's (host-world puts our own back into our saves and at the session's end).
constexpr uint32_t kAirportGateOpen = 12744;
void AirportGateForHost() {
    static auto* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    static bool told = false;
    if (!g_hostMission || strcasecmp(g_name.c_str(), "driv3") || !space) {
        told = false;
        return;
    }
    if (!told) LOGI("The host's DRIV3: the SF airport's main gate opens here too ($12744)"), told = true;
    Field<int32_t>(space, kAirportGateOpen) = 1;
}

void Update() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !net::Net().Online()) return;
    FollowHost();
    if (!net::Net().IsHost()) LeaveWithHost(me), AirportGateForHost();
    for (auto it = g_toGive.begin(); it != g_toGive.end();) {
        int model = WeaponModel(it->weapon);
        if (model > 0 && !game::ModelReady(model)) {  // GIVE_WEAPON_TO_CHAR shows nothing without its model
            ++it;
            continue;
        }
        Give(me, *it);
        it = g_toGive.erase(it);
    }
    if (g_lookPending && Field<int32_t>(me, kPedState) != 50) ApplyMissionLook();  // out of the car now
    SendAim(me);
    static uint64_t checkedMs = 0;
    if (NowMs() - checkedMs > 1000) {
        checkedMs = NowMs();
        KeepRules();
    }
}

void Clear() {
    g_hostMission = g_hostRules = false;
    KeepRules();
    if (FindPlayerPed && FindPlayerPed(-1)) RestoreOwnLook(true);
    g_ownKeysSet = g_lookPending = false;
    g_toGive.clear(), g_missionWeapons.clear(), g_replaced.clear();
}

}  // namespace coop::hostmission
