#include "features/host-scenes/HostScenes.h"

#include <algorithm>
#include <utility>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "features/host-scenes/SceneMocap.h"
#include "features/host-scenes/ScenePartner.h"
#include "shared/game/Game.h"
#include "shared/game/Gxt.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"

namespace coop::hostscenes {

bool (*onHostMove)(bool, bool) = nullptr;
bool (*boardHostAircraft)(void*) = nullptr;
bool (*partnersCar)(void*) = nullptr;
void (*forgetOwnRide)() = nullptr;
bool (*sharedCutscene)() = nullptr;
void* (*sceneHero)() = nullptr;

extern const char* const kWaysParts[];  // Ways.cpp: the PC's cutscene_ways.txt
extern const size_t kWaysCount;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { FADE_ACTIVE = 1, FADE_WIDE = 2, FADE_BLACK = 4 };
enum : uint8_t { CS_LOAD = 1, CS_START = 2, CS_END = 3, CS_SKIP_VOTE = 4, CS_SKIP_STATE = 5, CS_SPOT = 6, CS_FOLLOW = 7 };
// CPed of the mobile build: m_fHealth, bInVehicle and bIsInTheAir (0x585 bits 0, 1), m_pVehicle; CVehicle: its driver,
// its passengers, its subclass (VEHICLE_TYPE_*)
constexpr int kHealth = 0x6AC, kFlags1 = 0x585, kPedVehicle = 0x708, kDriver = 0x5A0, kPassengers = 0x5A8, kSubclass = 0x738;
constexpr int kAttachedTo = 0x150, kMaxPassengers = 0x5EC;  // CPed::m_pAttachedTo, CVehicle::m_nMaxPassengers
enum { TYPE_HELI = 3, TYPE_PLANE = 4, TYPE_BOAT = 5, TYPE_FHELI = 7, TYPE_FPLANE = 8, TYPE_BIKE = 9, TYPE_BMX = 10 };

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
float (*FindGroundZ)(float, float, float, bool*, void**) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
void* (*GetVehicle)(int) = nullptr;
bool (*OnMission)() = nullptr;  // CTheScripts::IsPlayerOnAMission: a mission script of this game runs (its own job)
void (*LoadCutsceneData)(const char*) = nullptr;
void (*StartCutscene)() = nullptr;
void (*SkipCutscene)() = nullptr;
bool (*HasCutsceneFinished)() = nullptr;
int32_t* g_loadStatus = nullptr;  // CCutsceneMgr::ms_cutsceneLoadStatus: 2 loaded
bool* g_running = nullptr;        // CCutsceneMgr::ms_running
CVector* g_offset = nullptr;      // CCutsceneMgr::ms_cutsceneOffset

// ---- the screen
bool g_weFaded = false, g_weWide = false, g_weFroze = false, g_hostBlack = false;

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}

bool InCar(void* ped) { return (Field<uint8_t>(ped, kFlags1) & 1) && Field<void*>(ped, kPedVehicle); }

// the host's copy within that range of our player, in the same area
bool NearHost(float range) {
    void* me = FindPlayerPed(-1);
    int h = players::HandleOf(net::Net().HostId());
    void* host = h >= 0 ? GetPed(h) : nullptr;
    if (!me || !host || Field<int8_t>(me, 0x4B) != Field<int8_t>(host, 0x4B)) return false;
    CVector a = PosOf(me), b = PosOf(host);
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)) < range;
}

void Freeze(bool on) {
    if (on == g_weFroze) return;
    g_weFroze = on;
    Cmd(0x01B4).I(0).I(on ? 0 : 1).Run();  // SET_PLAYER_CONTROL
    LOGI(on ? "The host's mission plays a scene: our control taken" : "The host's scene is over: our control back");
}

// SET_PLAYER_CONTROL off is CPlayerInfo::MakePlayerSafe(true): bit 0x20 of CPad::DisablePlayerControls (0x110). Our own
// scripts clear it with their SET_PLAYER_CONTROL on (the barber's chair let our CJ go the second the host's scene began,
// and the partner walked through it, 25.11.2026), and the game's pause menu writes back the value it found when it opened
// (Menu_SwitchOnFromGame, Menu_SwitchOffToGame). While the host's scene holds us the bit alone is set again: the whole
// MakePlayerSafe(true) also puts out the fires and removes the explosions and projectiles around the player (REA's
// decompile of 2.11.311), which a mission's own may need.
void KeepFrozen() {
    static auto getPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    void* pad = g_weFroze && getPad ? getPad(0) : nullptr;
    if (!pad || (Field<uint16_t>(pad, 0x110) & 0x20)) return;
    Field<uint16_t>(pad, 0x110) |= 0x20;
    static uint64_t loggedMs = 0;
    if (NowMs() - loggedMs > 5000) loggedMs = NowMs(), LOGI("The host's scene: our control came back here, taken again");
}

// ---- the cutscene: 0 none, 1 loading or loaded, 2 playing, 3 ended (cleared once its end is through)
int g_cs = 0;
bool g_startAsked = false;
int g_csArea = 0;
uint64_t g_csSinceMs = 0;
int g_car = -1, g_seat = -1;  // the car our player sat in when it was loaded (the loading sets it out): back in after

void HandleScreen(uint8_t from, Reader& r) {
    uint8_t flags = r.U8();
    float seconds = r.F32();
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || !FindPlayerPed(-1)) return;
    g_hostBlack = (flags & FADE_ACTIVE) && (flags & FADE_BLACK);
    if (!(flags & FADE_ACTIVE)) {
        if (g_weFaded) Cmd(0x016A).I(500).I(1).Run();  // DO_FADE in
        if (g_weWide && g_cs == 0) Cmd(0x02A3).I(0).Run();  // SWITCH_WIDESCREEN off
        g_weFaded = g_weWide = false;
        if (g_cs == 0) Freeze(false);
        return;
    }
    if (g_cs != 0) return;  // our copy of its cutscene holds the screen
    bool wide = (flags & FADE_WIDE) != 0;
    if (wide != g_weWide) {
        Cmd(0x02A3).I(wide ? 1 : 0).Run();  // SWITCH_WIDESCREEN
        g_weWide = wide;
    }
    // near the host its scene's player stands still: so does ours (the PC's FreezeForScene)
    Freeze(wide && (g_weFroze || NearHost(300.0f)));
    int ms = (int)(std::clamp(seconds, 0.1f, 5.0f) * 1000.0f);
    bool black = (flags & FADE_BLACK) != 0;
    if (black != g_weFaded) {  // the host's state comes again every 2 s: a fade on a change only
        Cmd(0x016A).I(ms).I(black ? 0 : 1).Run();  // DO_FADE: 0 to black, 1 back
        g_weFaded = black;
        LOGD("Host's script fade: %s", black ? "out" : "in");
    }
}

// ---- the host's scenes on the engine (G_SCENE_CAM, the PC's): a scene of its story mission without a cutscene file, the
// script holding the camera with the bars up. The host streams the camera it drew (20 times a second while it moves, at
// once on a cut, 4 times a second while it stands, the end reliably). Our player near enough (to start: the host within
// 100 m and its camera within 150 m, to keep: 150 m and 200 m; the same area; alive, on foot or in a car, on no mission
// or cutscene of ours) watches it through the engine's own scripted camera: SET_FIXED_CAMERA_POSITION and
// POINT_CAMERA_AT_POINT once, CAMERA_PERSIST_POS, TRACK and FOV, and at each sample a linear move there from where the
// camera is, over the time to the next sample. CCamera::VectorMoveLinear and VectorTrackLinear of this build take the end
// first and the start second (the start goes to 0xCF8 and 0xC98, the end to 0xD04 and 0xCA4, ProcessScriptedCommands
// moves from the first to the second), LerpFOV the start first; the persist bytes 0xD22, 0xD23 and 0xD21 hold the end.
// The scene's end, a stale stream (1.5 s), our own mission, cutscene or death give our camera back.
enum : uint8_t { SCENE_SAMPLE = 1, SCENE_END = 2, SCENE_CREDITS = 3 };
struct SceneSample {
    uint8_t scene = 0, shot = 0;
    uint32_t ms = 0;  // the host's clock
    CVector src{}, front{};
    float fov = 70.0f;
    int8_t area = 0;
    uint64_t recv = 0;
};
SceneSample g_sceneLast;
bool g_sceneHave = false, g_watching = false, g_sceneNew = false;
uint8_t g_sceneEnded = 0;
uint64_t g_sceneEndedMs = 0;
// our camera's last move: from, to, since when, for how long (the game moves it linearly)
struct Move {
    CVector src{}, look{};
    float fov = 70.0f;
} g_from, g_to;
uint64_t g_moveAt = 0;
float g_moveMs = 0.0f;
uint8_t g_shownScene = 0, g_shownShot = 0;
uint32_t g_shownSampleMs = 0;
void* g_camera = nullptr;  // TheCamera
void (*MoveLinear)(void*, CVector*, CVector*, float, bool) = nullptr;   // CCamera::VectorMoveLinear (end, start)
void (*TrackLinear)(void*, CVector*, CVector*, float, bool) = nullptr;  // CCamera::VectorTrackLinear (end, start)
void (*LerpFov)(void*, float, float, float, bool) = nullptr;            // CCamera::LerpFOV (start, end)

float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
CVector Lerp(const CVector& a, const CVector& b, float t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t}; }

// The story's credits ("End of the Line", the PC's CreditsUpdate): the host's script flies the camera over six places of
// the map with its CJ over it, so that the city loads there, and waits 11 s in the dark with CJ at the next place already.
// Our own game draws them and plays their music, and our CJ goes with the host's, over the camera and out of the picture.
struct Credits {
    bool told = false, on = false, music = false;  // the host's roll, ours do, our track is asked for and does not play yet
    uint64_t toldMs = 0;
} g_credits;
void EndCredits();

void HandleSceneCam(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    auto& s = net::Net();
    if (op == SCENE_CREDITS) {
        bool on = r.U8() != 0;
        if (!r.Ok() || from != s.HostId() || s.IsHost()) return;
        if (!on) EndCredits();
        else if (!g_credits.told) g_credits.told = true, g_credits.toldMs = NowMs();
        return;
    }
    if (op == SCENE_END) {
        uint8_t id = r.U8();
        if (!r.Ok() || from != s.HostId() || s.IsHost()) return;
        g_sceneEnded = id, g_sceneEndedMs = NowMs();
        if (g_sceneHave && g_sceneLast.scene == id) g_sceneHave = false;
        return;
    }
    SceneSample m;
    m.scene = r.U8(), m.shot = r.U8(), m.ms = r.U32();
    Vec3 a = r.Vec(), b = r.Vec();
    m.fov = r.F32(), m.area = r.I8();
    r.U8();  // the bars and the control: HandleScreen has them from G_FADE
    m.src = {a.x, a.y, a.z}, m.front = {b.x, b.y, b.z}, m.recv = NowMs();
    float fl = std::sqrt(b.x * b.x + b.y * b.y + b.z * b.z);
    if (!r.Ok() || op != SCENE_SAMPLE || from != s.HostId() || s.IsHost() || !std::isfinite(a.x) || !std::isfinite(a.y) ||
        !std::isfinite(a.z) || !(fl > 0.5f && fl < 1.5f) || !(m.fov > 5.0f && m.fov < 170.0f))
        return;
    if (m.scene == g_sceneEnded && NowMs() - g_sceneEndedMs < 2000) return;  // a late one of a scene over
    if (g_sceneHave && m.scene == g_sceneLast.scene && (int32_t)(m.ms - g_sceneLast.ms) <= 0) return;  // an older one
    g_sceneLast = m, g_sceneHave = true, g_sceneNew = true;
}

// CPlayerInfo::m_nPlayerState of CWorld::Players[0] (+0x118, CPlayerInfo::ArrestPlayer): dead or busted
bool Down(void* me) {
    static auto* players = (const uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    return Field<float>(me, kHealth) <= 0.0f || (players && players[0x118] != 0);
}

bool SceneWatchable(bool keep) {
    void* me = FindPlayerPed(-1);
    int h = players::HandleOf(net::Net().HostId());
    void* host = h >= 0 ? GetPed(h) : nullptr;
    if (!me || !host || g_cs != 0 || (OnMission && OnMission()) || Down(me)) return false;
    // our CJ is up there with the host's, or at the next place already
    if (g_credits.on) return Field<int8_t>(me, 0x4B) == g_sceneLast.area;
    // our own camera free to start: no shop, door or stunt camera of ours (CCamera::m_bLookingAtPlayer 0x31,
    // m_bPlayerIsInGarage 0x2C; the PC's 0x2B and 0x26)
    if (!keep && g_camera && (!Field<uint8_t>(g_camera, 0x31) || Field<uint8_t>(g_camera, 0x2C))) return false;
    if (Field<uint8_t>(me, kFlags1) & 2) return false;  // in the air: a fixed camera while we fall or fly
    if (InCar(me)) {
        int type = Field<int32_t>(Field<void*>(me, kPedVehicle), kSubclass);
        if (type == TYPE_HELI || type == TYPE_PLANE || type == TYPE_BOAT || type == TYPE_FHELI || type == TYPE_FPLANE)
            return false;  // its pilot needs the view
    }
    if (Field<int8_t>(me, 0x4B) != g_sceneLast.area) return false;
    CVector p = PosOf(me);
    return Dist(p, PosOf(host)) < (keep ? 150.0f : 100.0f) && Dist(p, g_sceneLast.src) < (keep ? 200.0f : 150.0f);
}

Move Shown() {
    float t = g_moveMs > 0.0f ? std::clamp((float)(NowMs() - g_moveAt) / g_moveMs, 0.0f, 1.0f) : 1.0f;
    return {Lerp(g_from.src, g_to.src, t), Lerp(g_from.look, g_to.look, t), g_from.fov + (g_to.fov - g_from.fov) * t};
}

void MoveCamera(const Move& from, const Move& to, float ms) {
    CVector end = to.src, start = from.src, lookEnd = to.look, lookStart = from.look;
    MoveLinear(g_camera, &end, &start, ms, false);
    TrackLinear(g_camera, &lookEnd, &lookStart, ms, false);
    LerpFov(g_camera, from.fov, to.fov, ms, false);
    g_from = from, g_to = to, g_moveAt = NowMs(), g_moveMs = ms;
}

uint64_t g_followMs = 0;        // the host's mission moved us to it then (CS_FOLLOW)
bool g_watchFollowed = false;  // the scene watched began right after such a move

void StartWatching() {
    g_watchFollowed = NowMs() - g_followMs < 2000;
    const SceneSample& m = g_sceneLast;
    Move at{m.src, {m.src.x + m.front.x * 10.0f, m.src.y + m.front.y * 10.0f, m.src.z + m.front.z * 10.0f}, m.fov};
    Cmd(0x015F).F(at.src.x).F(at.src.y).F(at.src.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
    Cmd(0x0160).F(at.look.x).F(at.look.y).F(at.look.z).I(2).Run();                // POINT_CAMERA_AT_POINT, a jump cut
    Cmd(0x0925).Run();                                                              // CAMERA_RESET_NEW_SCRIPTABLES
    Cmd(0x0930).I(1).Run();                                                         // CAMERA_PERSIST_POS
    Cmd(0x092F).I(1).Run();                                                         // CAMERA_PERSIST_TRACK
    Cmd(0x0931).I(1).Run();                                                         // CAMERA_PERSIST_FOV
    MoveCamera(at, at, 1.0f);
    g_shownScene = m.scene, g_shownShot = m.shot, g_shownSampleMs = m.ms;
    g_watching = true, g_sceneNew = false;
    Freeze(true);
    LOGI("The host's scene %u on the engine: watching", m.scene);
}

void StopWatching() {
    if (!g_watching) return;
    g_watching = false;
    Cmd(0x0925).Run();  // CAMERA_RESET_NEW_SCRIPTABLES: the persisting scene camera would hold the next one (a cutscene)
    Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    Cmd(0x0373).Run();  // SET_CAMERA_BEHIND_PLAYER
    Freeze(g_weWide && NearHost(300.0f));  // the host's bars still up: its scene's rule holds us
    LOGI("The host's scene on the engine: over here");
    // The scene began as the host's mission brought us to the host, and it took the host away by car: "Fender Ketchup"
    // drives out of the garage and shuts it, and the partner stayed locked in (the PC's 30.10). A drive is no script move,
    // and no follow comes after it: beside the host again, on foot. Not on a gun or aboard (attached to a vehicle), nor by
    // a host in the air (in the sky it only fell, the PC's 04.11).
    bool followed = std::exchange(g_watchFollowed, false);
    void* me = FindPlayerPed(-1);
    auto& s = net::Net();
    float x, y, z;
    int8_t area;
    int mode;
    if (!followed || !me || InCar(me) || Field<void*>(me, kAttachedTo) || !players::StateOf(s.HostId(), x, y, z, area, mode)) return;
    int hh = players::HandleOf(s.HostId());
    void* hp = hh >= 0 && GetPed ? GetPed(hh) : nullptr;
    void* hv = hp && InCar(hp) ? Field<void*>(hp, kPedVehicle) : nullptr;
    int type = hv ? Field<int32_t>(hv, kSubclass) : -1;
    if (type == TYPE_HELI || type == TYPE_PLANE || type == TYPE_FHELI || type == TYPE_FPLANE) return;
    CVector p = PosOf(me);
    float d = std::sqrt((x - p.x) * (x - p.x) + (y - p.y) * (y - p.y) + (z - p.z) * (z - p.z));
    if (d <= 10.0f) return;
    LOGI("After the host's scene: beside the host again (%.0f m away)", d);
    players::GoTo(s.HostId());
}

// a new sample: there from where the camera is, over the time between the host's samples; a new shot or a jump of
// over 5 m at once
void ApplySample() {
    const SceneSample& m = g_sceneLast;
    Move to{m.src, {m.src.x + m.front.x * 10.0f, m.src.y + m.front.y * 10.0f, m.src.z + m.front.z * 10.0f}, m.fov};
    Move now = Shown();
    bool cut = m.scene != g_shownScene || m.shot != g_shownShot || Dist(now.src, to.src) > 5.0f;
    float ms = cut ? 1.0f : std::clamp((float)(uint32_t)(m.ms - g_shownSampleMs), 30.0f, 300.0f);
    MoveCamera(cut ? to : now, to, ms);
    g_shownScene = m.scene, g_shownShot = m.shot, g_shownSampleMs = m.ms;
}

void SceneUpdate() {
    if (!g_camera || !MoveLinear || !TrackLinear || !LerpFov) return;
    bool fresh = g_sceneHave && NowMs() - g_sceneLast.recv < 1500;
    bool watchable = fresh && SceneWatchable(g_watching);
    if (g_watching && !watchable) StopWatching();
    else if (!g_watching && watchable) StartWatching();
    else if (g_watching && g_sceneNew) g_sceneNew = false, ApplySample();
}

bool ValidName(const std::string& name) {
    if (name.empty() || name.size() > 31) return false;
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

// ---- the second CJ: our player in the host's cutscene, along the scene's way (the PC's ScenePartner, POSE_WAY), each
// game by its own cutscene's clock. A scene with no way of ours: the host's spot for it (CS_SPOT), or none.
enum Pose : uint8_t { POSE_STAND, POSE_LEAN, POSE_SIT, POSE_STEP, POSE_HIDDEN, POSE_WALK, POSE_CAR, POSE_WAY };
struct WayKey {
    float t;
    CVector at;
    float heading;
    int mark;  // 1: put there, 2: no way known from there on
};
using Way = std::vector<WayKey>;

const std::map<std::string, Way>& Ways() {
    static std::map<std::string, Way> ways;
    if (!ways.empty()) return ways;
    Way* cur = nullptr;
    for (size_t p = 0; p < kWaysCount; ++p) {
        const char* s = kWaysParts[p];
        while (*s) {
            const char* end = s;
            while (*end && *end != '\n') ++end;
            std::string line(s, end);
            s = *end ? end + 1 : end;
            if (line.empty()) continue;
            if (line.find(' ') == std::string::npos) {  // a scene's name, NAME#1 and NAME#2 the next partners'
                for (char& c : line) c = (char)toupper((unsigned char)c);
                cur = &ways[line];
                continue;
            }
            WayKey k{};
            char* q = (char*)line.c_str();
            k.t = strtof(q, &q), k.at.x = strtof(q, &q), k.at.y = strtof(q, &q), k.at.z = strtof(q, &q);
            k.heading = strtof(q, &q);
            k.mark = (int)strtol(q, &q, 10);
            if (cur) cur->push_back(k);
        }
    }
    LOGI("Cutscene ways: %zu", ways.size());
    return ways;
}

int RankOf(uint8_t who) {  // a partner's place among the partners (the PC's PartnerRank): 0 the first
    auto& session = net::Net();
    int rank = 0;
    for (auto& [id, peer] : session.Peers()) rank += id != session.HostId() && id < who;
    return rank;
}
int Rank() { return RankOf(net::Net().MyId()); }

// the way of that rank in the scene: its own (NAME#1, NAME#2), else the first one's a step to the side
const Way* WayFor(std::string name, int rank, CVector& aside) {
    for (char& c : name) c = (char)toupper((unsigned char)c);
    const auto& ways = Ways();
    aside = {};
    auto it = ways.find(rank ? name + "#" + std::to_string(rank) : name);
    if (it == ways.end() && rank) {
        it = ways.find(name);
        if (it != ways.end() && !it->second.empty()) {
            float h = it->second.front().heading, side = rank == 1 ? 0.9f : -0.9f;
            aside = {std::cos(h) * side, std::sin(h) * side, 0.0f};
        }
    }
    return it != ways.end() && !it->second.empty() ? &it->second : nullptr;
}

const Way* g_way = nullptr;
CVector g_aside{};  // the next partners with no way of their own: the first one's, a step off
struct Spot {
    float atMs;
    CVector ground;
    float heading;
    uint8_t pose;
};
std::vector<Spot> g_spots;  // the host's, in their order
bool g_placed = false, g_walking = false;
bool g_holding = false;  // held as the PC holds him (ScenePartner); g_placed: the plain way
partner::Walker g_lastWalker;

void UseWayOf(std::string name) {
    g_way = WayFor(name, Rank(), g_aside);
    g_spots.clear();
    g_placed = g_walking = g_holding = false;
}

// the PC's WayAt: where the feet are at t, the heading, the speed, a turn on the spot; false: no way known there
bool WayAt(const Way& way, float t, partner::Walker& w) {
    auto next = std::upper_bound(way.begin(), way.end(), t, [](float v, const WayKey& k) { return v < k.t; });
    if (next == way.begin()) return false;
    const WayKey& a = *(next - 1);
    if (a.mark == 2) return false;
    w.feet = a.at, w.heading = a.heading, w.speed = 0.0f, w.turning = 0;
    if (next == way.end() || next->mark) return true;
    float span = std::max(next->t - a.t, 0.01f), f = std::clamp((t - a.t) / span, 0.0f, 1.0f);
    w.feet = {a.at.x + (next->at.x - a.at.x) * f, a.at.y + (next->at.y - a.at.y) * f, a.at.z + (next->at.z - a.at.z) * f};
    float turn = std::remainder(next->heading - a.heading, 6.2831853f);
    w.heading = a.heading + turn * f;
    w.speed = std::hypot(next->at.x - a.at.x, next->at.y - a.at.y) / span;
    if (w.speed < 0.05f && std::fabs(turn) / span > 0.3f) w.turning = turn > 0.0f ? 1 : -1;
    return true;
}

uint32_t (*CutsceneTimeMs)() = nullptr;   // CCutsceneMgr::GetCutsceneTimeInMilleseconds: an unsigned int of ms
void (*UpdateRwMatrix)(void*) = nullptr;  // CEntity::UpdateRwMatrix
void* (*BlendById)(void*, int, int, float) = nullptr;  // CAnimManager::BlendAnimation(clump, group, id, delta)

void PlaceOurs(void* me, const CVector& feet, float heading, bool walking) {
    int h = GetPedRef(me);
    if (!g_placed) {
        Cmd(0x04D7).I(h).I(1).Run();  // FREEZE_CHAR_POSITION: moved by hand
        g_placed = true;
    }
    Cmd(0x0337).I(h).I(1).Run();  // SET_CHAR_VISIBLE: the cutscene hides the player
    if (auto* m = Field<uint8_t*>(me, 0x18)) {
        float c = std::cos(heading), s = std::sin(heading);
        *(CVector*)m = {c, s, 0.0f}, *(CVector*)(m + 0x10) = {-s, c, 0.0f}, *(CVector*)(m + 0x20) = {0.0f, 0.0f, 1.0f};
        *(CVector*)(m + 0x30) = {feet.x, feet.y, feet.z + 1.0f};  // the ped's origin is a metre over its feet
        if (UpdateRwMatrix) UpdateRwMatrix(me);
    }
    Field<float>(me, 0x6C4) = Field<float>(me, 0x6C8) = heading;  // m_fCurrentRotation, m_fAimingRotation
    void* clump = Field<void*>(me, 0x20);
    if (walking != g_walking && clump && BlendById) BlendById(clump, 0, walking ? 0 : 3, 4.0f);  // WALK, IDLE_STANCE
    g_walking = walking;
}

// The other players' copies on their ways in our copy of the scene (the PC's Hold of the partners' copies: their states
// come a few times a second, and a copy walked there by them stepped and slid): each by its rank, standing where its way
// left it past its end. The scene holds them (players::SetSceneHeld): their states and activities wait meanwhile.
struct CopyHold {
    partner::Walker last;
    bool have = false;
};
std::map<uint8_t, CopyHold> g_copyHolds;
void HoldCopies(const std::string& scene, uint32_t ms) {
    auto& s = net::Net();
    if (!partner::CanHold()) return;  // no clips here: their states move them
    for (auto& [id, peer] : s.Peers()) {
        if (id == s.MyId() || id == s.HostId()) continue;  // the host is the scene's CJ
        int h = players::HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        if (!ped) continue;
        CVector aside{};
        const Way* way = WayFor(scene, RankOf(id), aside);
        CopyHold& c = g_copyHolds[id];
        partner::Walker w;
        if (way && WayAt(*way, ms / 1000.0f, w)) {
            w.feet = {w.feet.x + aside.x, w.feet.y + aside.y, w.feet.z};
            c.last = w, c.have = true;
        } else if (c.have) {
            w = c.last, w.speed = 0.0f, w.turning = 0;
        } else {
            continue;  // no way of its rank: its state places it
        }
        players::SetSceneHeld(id, true);
        if (!partner::Hold(ped, w, nullptr, (float)ms)) players::SetSceneHeld(id, false);  // no body this frame: its state
    }
}
void LetCopiesGo() {
    for (auto& [id, c] : g_copyHolds) players::SetSceneHeld(id, false);
    g_copyHolds.clear();
}

std::string SceneNameNow() {
    static const char* name = (const char*)game::Addr("_ZN12CCutsceneMgr15ms_cutsceneNameE");
    return name ? std::string(name, strnlen(name, 8)) : std::string();
}

// The host's copy is the scene's CJ: unseen while our copy of its scene plays (the players' update shows it each frame
// before this one, and again once this stops)
void HideHost() {
    int h = players::HandleOf(net::Net().HostId());
    if (void* host = h >= 0 ? GetPed(h) : nullptr) Field<uint64_t>(host, 0x28) &= ~(uint64_t)0x80;  // bIsVisible
}

// The game hides its player in every frame of a cutscene it processes, and our frame comes after the game's drawing: the
// second CJ held on his way was set visible each frame and drawn in none (23.11). He is shown again right before the
// render list is made (CRenderer::ConstructRenderList), while FollowWay holds him in sight.
bool g_showOurs = false;
void (*o_renderList)() = nullptr;
void H_renderList() {
    if (g_showOurs && g_cs == 2)
        if (void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr) Field<uint64_t>(me, 0x28) |= 0x80;  // CEntity::bIsVisible
    o_renderList();
}

void FollowWay() {
    void* me = FindPlayerPed(-1);
    g_showOurs = false;
    if (!me || !CutsceneTimeMs) return;
    uint32_t ms = CutsceneTimeMs();
    float t = ms / 1000.0f;
    HideHost();
    partner::UpdateTalk();
    HoldCopies(SceneNameNow(), ms);
    Field<int8_t>(me, 0x4B) = (int8_t)g_csArea;  // of the scene's interior, as the scene's CJ (the PC's)
    partner::Walker w;
    bool onWay = g_way && WayAt(*g_way, t, w);
    if (onWay) w.feet = {w.feet.x + g_aside.x, w.feet.y + g_aside.y, w.feet.z}, g_lastWalker = w;
    // past the way's end, held: he stands where it left him (the PC's)
    if (!onWay && g_holding) w = g_lastWalker, w.speed = 0.0f, w.turning = 0;
    // as the PC holds him (the cutscene clips, the turns, the look); a game without the clips: the plain way
    if ((onWay || g_holding) && !g_placed && partner::Hold(me, w, nullptr, (float)ms)) {
        g_holding = true;
        g_showOurs = true;
        return;
    }
    if (onWay) {
        PlaceOurs(me, w.feet, w.heading, w.speed > 0.3f);
        g_showOurs = true;
        return;
    }
    const Spot* spot = nullptr;  // no way of ours: the host's spot of now
    for (const Spot& s : g_spots)
        if (s.atMs <= t * 1000.0f) spot = &s;
    if (!spot) return;
    if (spot->pose == POSE_HIDDEN) {
        Cmd(0x0337).I(GetPedRef(me)).I(0).Run();  // SET_CHAR_VISIBLE off
        return;
    }
    PlaceOurs(me, {spot->ground.x + g_aside.x, spot->ground.y + g_aside.y, spot->ground.z}, spot->heading, false);
    g_showOurs = true;
}

// Our player in the host's scene (the PC's EnterCutsceneScene, LeaveCutsceneScene): where he stood is kept, he waits
// frozen at the scene's place from its start (its collision loads around him) and is of the scene's interior while held
// (a ped of another area is not drawn: an indoor scene's second CJ was nowhere, 23.11), and after it he stands where he
// was before it. Interiors lie high over the map: let go where the scene left him, he fell out of the sky over Grove
// Street, and the next scene found him in the air and was not loaded.
bool g_inScene = false;
CVector g_scenePos{};
float g_sceneHeading = 0.0f;
int8_t g_sceneArea = 0;
void EnterScene(void* me, const CVector& at, int area) {
    if (!g_inScene) {
        g_inScene = true;
        if (auto* m = Field<uint8_t*>(me, 0x18)) g_scenePos = *(CVector*)(m + 0x30);
        g_sceneHeading = Field<float>(me, 0x6C4);
        g_sceneArea = Field<int8_t>(me, 0x4B);
    }
    int h = GetPedRef(me);
    Field<int8_t>(me, 0x4B) = (int8_t)area;
    Cmd(0x04D7).I(h).I(1).Run();                     // FREEZE_CHAR_POSITION
    Cmd(0x00A1).I(h).F(at.x).F(at.y).F(at.z).Run();  // SET_CHAR_COORDINATES
}
void BackFromScene(void* me) {
    if (!g_inScene || !me) return;
    g_inScene = false;
    int h = GetPedRef(me);
    Cmd(0x04BB).I(g_sceneArea).Run();      // SET_AREA_VISIBLE
    Cmd(0x0860).I(h).I(g_sceneArea).Run();  // SET_CHAR_AREA_VISIBLE
    Cmd(0x04D7).I(h).I(0).Run();           // FREEZE_CHAR_POSITION off
    // the ground there first: the scene streamed its own place, and back where nothing was loaded he fell, and the next
    // scene found him in the air (23.11)
    Cmd(0x03CB).F(g_scenePos.x).F(g_scenePos.y).F(g_scenePos.z).Run();  // LOAD_SCENE
    Cmd(0x00A1).I(h).F(g_scenePos.x).F(g_scenePos.y).F(g_scenePos.z - 1.0f).Run();  // SET_CHAR_COORDINATES
    Field<float>(me, 0x6C4) = Field<float>(me, 0x6C8) = g_sceneHeading;
}

void LeaveScene() {
    partner::ReleaseAll();
    LetCopiesGo();
    void* me = FindPlayerPed(-1);
    BackFromScene(me);
    if (me && g_placed) {
        int h = GetPedRef(me);
        Cmd(0x04D7).I(h).I(0).Run();  // FREEZE_CHAR_POSITION off
        Cmd(0x0337).I(h).I(1).Run();  // SET_CHAR_VISIBLE
        void* clump = Field<void*>(me, 0x20);
        if (clump && BlendById) BlendById(clump, 0, 3, 4.0f);  // IDLE_STANCE
    }
    g_placed = g_walking = g_holding = false;
    g_way = nullptr;
    g_spots.clear();
}

// ---- the scene's CJ is the host (the PC's DressCutsceneCj, HookRebuildCutscenePlayer): LoadCutsceneData builds the
// cutscene CJ from our own player (CClothes::RebuildCutscenePlayer); in the host's cutscene it is built from the host's
// look. The cutscene's CJ takes its textures by name from the "player" TXD it shares with model 0, which holds whoever
// was dressed last: model 0 is built for the host's clothes first, and PlayerClothes says so, or our player's next
// rebuild took the host's build for its own. Built from ours, the host's chain, watch or hat had no texture there and
// its mesh crashed the PC's game (#72).
constexpr size_t kClothesSize = 0x78;  // CPedClothesDesc
alignas(8) uint8_t g_hostClothes[kClothesSize];
bool g_dressAsHost = false;  // while the host's cutscene loads here
bool g_loadingHost = false;  // LoadCutsceneData of the host's cutscene runs (its track is chosen in it, before g_cs)
void (*o_rebuildCs)(void*, int) = nullptr;
void (*ConstructPedModel)(uint32_t, void*, const void*, bool) = nullptr;
float* g_statsFloat = nullptr;  // CStats::StatTypesFloat: STAT_MUSCLE is 23

void HookRebuildCutscenePlayer(void* ped, int model) {
    uint8_t* built = (uint8_t*)game::Address(game::Unexported::PLAYER_CLOTHES);
    if (!g_dressAsHost || !built || !ConstructPedModel || !g_statsFloat) return o_rebuildCs(ped, model);
    float saved = g_statsFloat[23];
    g_statsFloat[23] = Field<float>(g_hostClothes, 0x74);  // the host's body: its look's muscle (the PC's MuscleFrom)
    ConstructPedModel(0, g_hostClothes, built, false);
    memcpy(built, g_hostClothes, kClothesSize);
    ConstructPedModel((uint32_t)model, g_hostClothes, nullptr, true);
    g_statsFloat[23] = saved;
    LOGI("Cutscene CJ dressed as the host");
}

// What the mission script does after a cutscene (the PC's PartnerClearCutscene): CLEAR_CUTSCENE, the camera, the area
// and the control back, our player into the car it was in; the screen clear unless the host's is still black (the
// host's fade in brings ours back then)
void ClearCutscene() {
    LeaveScene();
    Cmd(0x02EA).Run();  // CLEAR_CUTSCENE
    Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    void* me = FindPlayerPed(-1);
    if (me) Cmd(0x04BB).I(Field<int8_t>(me, 0x4B)).Run();  // SET_AREA_VISIBLE: our player's own
    void* car = g_car >= 0 ? GetVehicle(g_car) : nullptr;
    if (me && car && !InCar(me)) {
        int h = GetPedRef(me);
        if (g_seat < 0 && !Field<void*>(car, kDriver)) Cmd(0x036A).I(h).I(g_car).Run();  // WARP_CHAR_INTO_CAR
        else if (g_seat >= 0 && !Field<void*>(car, kPassengers + g_seat * 8)) Cmd(0x0430).I(h).I(g_car).I(g_seat).Run();
    }
    g_car = g_seat = -1;
    if (g_hostBlack) g_weFaded = true;
    else Cmd(0x016A).I(500).I(1).Run();  // DO_FADE in
    Cmd(0x01B4).I(0).I(1).Run();  // SET_PLAYER_CONTROL on
    if (g_weWide) Cmd(0x02A3).I(0).Run();
    g_weWide = g_weFroze = false;
    g_cs = 0;
    LOGI("Host cutscene finished here");
}

bool AirOrWater(int type) {
    return type == TYPE_HELI || type == TYPE_PLANE || type == TYPE_BOAT || type == TYPE_FHELI || type == TYPE_FPLANE;
}
// in an aircraft or a boat, or on foot more than 3 m above the ground (a parachute, a jetpack; not a jump): the PC's
// InAirOrWater
bool InAirOrWater(void* me) {
    int type = InCar(me) ? Field<int32_t>(Field<void*>(me, kPedVehicle), kSubclass) : -1;
    if (AirOrWater(type)) return true;
    if (type >= 0 || (Field<uint8_t>(me, 0x584) & 1)) return false;  // in a car, or bIsStanding
    CVector p = PosOf(me);
    bool found = false;
    float ground = FindGroundZ ? FindGroundZ(p.x, p.y, p.z, &found, nullptr) : 0.0f;
    return found && p.z - ground > 3.0f;
}

std::string g_hostSceneName;  // the host's cutscene loaded or playing here

void LoadCutscene(const std::string& name, const std::string& table) {
    // sent again to all for another partner who came in (its resync): ours loads or plays already, and loaded again it
    // started over and was cut at the host's end (the PC's 10.11 audit). The host sends an end before any next load.
    if ((g_cs == 1 || g_cs == 2) && !strcasecmp(name.c_str(), g_hostSceneName.c_str())) {
        LOGI("Host cutscene %s: here already, its load again is for another player", name.c_str());
        return;
    }
    if (g_cs == 2 && g_running && *g_running && SkipCutscene) SkipCutscene();
    if (g_cs != 0) ClearCutscene();  // the previous one first: our player stayed where it had put him otherwise
    void* me = FindPlayerPed(-1);
    if (!me || !ValidName(name) || !LoadCutsceneData || !StartCutscene) return;
    // busy with a job of its own, or dead: out of the scene, as out of the host's moves
    const char* busy = OnMission && OnMission() ? "a mission of its own" : Field<float>(me, kHealth) <= 0.0f ? "dead" : nullptr;
    // In an aircraft or a boat, or in the air on foot: the loading sets the player out of its vehicle
    // (CCutsceneMgr::LoadCutsceneData_preload), and after the scene it came back in mid-air or in the water, its aircraft
    // gone on. One that flew or sailed along with the host (300 m) is set down beside it when the host is on the ground,
    // and stays there after the scene, its vehicle left: it missed every scene of the story's end otherwise (the PC's #14).
    // Farther, or with the host up in the air too, it stays out.
    if (!busy && InAirOrWater(me)) {
        int hh = players::HandleOf(net::Net().HostId());
        void* host = hh >= 0 ? GetPed(hh) : nullptr;
        void* hv = host && InCar(host) ? Field<void*>(host, kPedVehicle) : nullptr;
        bool grounded = hv ? !AirOrWater(Field<int32_t>(hv, kSubclass)) : host && (Field<uint8_t>(host, 0x584) & 1);
        if (!grounded || Field<int8_t>(host, 0x4B) != 0 || Field<int8_t>(me, 0x4B) != 0 || !NearHost(300.0f)) {
            busy = "in the air or on the water";
        } else {
            CVector b = PosOf(hv ? hv : host), p;
            if (hv) {  // its right side, 3 m out
                auto* m = Field<uint8_t*>(hv, 0x18);
                CVector right = m ? *(CVector*)m : CVector{1.0f, 0.0f, 0.0f};
                p = {b.x + right.x * 3.0f, b.y + right.y * 3.0f, b.z};
            } else {
                int rank = std::max(players::PartnerRank(net::Net().MyId()), 0);
                float a = Field<float>(host, 0x6C4) + (rank == 1 ? 3.14159265f : rank >= 2 ? -1.5707963f : 0.0f);
                p = {b.x + std::cos(a) * 1.5f, b.y + std::sin(a) * 1.5f, b.z};
            }
            bool found = false;
            float ground = FindGroundZ ? FindGroundZ(p.x, p.y, p.z + 2.0f, &found, nullptr) : 0.0f;
            if (found) p.z = ground + 1.0f;
            int h = GetPedRef(me);
            if (InCar(me)) Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
            else Cmd(0x00A1).I(h).F(p.x).F(p.y).F(p.z - 1.0f).Run();     // SET_CHAR_COORDINATES
            LOGI("Host cutscene %s: our player was in the air or on the water, set down by the host for it", name.c_str());
        }
    }
    void* car = !busy && InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    // a cutscene of our own game loaded or playing (a new game's intro before the host's world came; ours of the host's
    // were cleared above): the host's is not loaded over it, both broke and the screen stayed white (23.11)
    if (!busy && ((g_loadStatus && *g_loadStatus) || (g_running && *g_running))) busy = "in a cutscene of its own";
    if (busy) {
        LOGI("Host cutscene %s: not here, our player is %s", name.c_str(), busy);
        return;
    }
    if (car) {
        g_car = GetVehicleRef(car);
        g_seat = -1;
        for (int i = 0; i < 8; ++i)
            if (Field<void*>(car, kPassengers + i * 8) == me) g_seat = i;
    }
    if (!table.empty()) game::UseMissionTable(table);  // its subtitles are keys of the mission's table
    // the story's CJ is the host: dressed as its look came (CJ's clothes; in a skin the scene's CJ stays ours)
    g_dressAsHost = o_rebuildCs && players::CjLookOf(net::Net().HostId(), g_hostClothes);
    partner::Prepare(name.c_str());  // before the cutscene's own streaming: no IFP is streamed while it runs
    g_loadingHost = true;
    LoadCutsceneData(name.c_str());
    g_loadingHost = false;
    g_dressAsHost = false;
    UseWayOf(name);
    g_cs = 1;
    g_hostSceneName = name;
    g_startAsked = false;
    g_csSinceMs = NowMs();
    LOGI("Host cutscene %s: loading here", name.c_str());
}

// ---- the host's mission moved the host (CS_FOLLOW, the PC's): we come to its side, the first partner at its right hand,
// the second at its left, the third behind it, wherever we are (the hotel's roof, a plane's hold), unless busy with a
// mission or a minigame of our own or dead.
bool IsBike(void* v) { return Field<int32_t>(v, kSubclass) == TYPE_BIKE || Field<int32_t>(v, kSubclass) == TYPE_BMX; }

// The second and the third partner's place (its left, behind it) may have a wall between in a narrow room (the PC's
// 10.11 audit): the first side of the host with no wall between. Asked as the word comes, the game finds no wall where
// the place is not in memory yet (CWorld::GetIsLineOfSightClear sees nothing of a model with no collision there): asked
// again once the ground under the host's spot is found here (StandClearOfWall).
struct WallCheck {
    bool on = false;
    CVector at{}, spot{};  // the host's spot, ours by it
    float heading = 0.0f;
    uint64_t sinceMs = 0;  // our player at ours since then
} g_wallCheck;
bool (*LineClear)(const CVector&, const CVector&, bool, bool, bool, bool, bool, bool, bool) = nullptr;
const bool* g_miniGame = nullptr;  // CTheScripts::bMiniGameInProgress: a minigame or a shop of ours

CVector ClearSide(const CVector& at, float heading, const CVector& ours) {
    // buildings, vehicles and objects, no peds (the PC's arguments)
    auto clear = [&](const CVector& q) { return !LineClear || LineClear(at, q, true, true, false, true, false, true, false); };
    if (clear(ours)) return ours;
    for (float turn : {3.14159265f, -1.5707963f, 1.5707963f, 0.0f}) {
        CVector q{at.x + std::cos(heading + turn) * 1.5f, at.y + std::sin(heading + turn) * 1.5f, at.z};
        if (clear(q)) return q;
    }
    return ours;
}

// by the host's spot: the first partner at its right hand, the second at its left, the third behind it
CVector BesideHost(const CVector& at, float heading, int rank) {
    float a = heading + (rank == 1 ? 3.14159265f : rank >= 2 ? -1.5707963f : 0.0f);
    return {at.x + std::cos(a) * 1.5f, at.y + std::sin(a) * 1.5f, at.z};
}

void StandClearOfWall() {
    WallCheck& w = g_wallCheck;
    void* me = FindPlayerPed(-1);
    if (!w.on || g_inScene || !me) return;  // a scene's end puts us there first
    if (!w.sinceMs) w.sinceMs = NowMs();
    CVector p = PosOf(me);
    // gone from there meanwhile (a seat in the host's vehicle, a walk, another move), or the place never came
    if (InCar(me) || Field<float>(me, kHealth) <= 0.0f || NowMs() - w.sinceMs > 5000 || std::hypot(p.x - w.spot.x, p.y - w.spot.y) > 3.0f) {
        w.on = false;
        return;
    }
    bool found = false;
    if (FindGroundZ) FindGroundZ(w.at.x, w.at.y, w.at.z + 1.0f, &found, nullptr);
    if (!found) return;  // not in memory yet
    w.on = false;
    CVector q = ClearSide(w.at, w.heading, w.spot);
    if (std::hypot(q.x - w.spot.x, q.y - w.spot.y) < 0.1f) return;
    Cmd(0x00A1).I(GetPedRef(me)).F(q.x).F(q.y).F(q.z - 1.0f).Run();  // SET_CHAR_COORDINATES
    LOGI("By the host after its mission's move: a wall stood between, over to a clear side of it");
}

// The host's mission put the host in a vehicle where it moved it (the Shamal in the air at "Freefall"'s end and on the
// flight back of "Saint Mark's Bistro"): set down beside the host up there, the partner fell into the sea (#149, #162).
// We get the free seat of our rank in that vehicle as soon as its copy is here (the last one with fewer seats); with none
// for us up in the air we go aboard it (features/aboard), tried again while the move is fresh (its driver's copy may sit
// in it a frame later). On the ground we stay beside it (and get one of our own: host-mission's FollowHost). The PC's
// SeatWithHost.
uint16_t g_followVeh = 0;
uint64_t g_followVehUntil = 0;
void SeatWithHost() {
    if (!g_followVeh) return;
    void* me = FindPlayerPed(-1);
    if (!me || NowMs() > g_followVehUntil || InCar(me) || Field<void*>(me, kAttachedTo)) {
        g_followVeh = 0;
        return;
    }
    void* v = vehicles::VehicleOf(g_followVeh);
    int handle = vehicles::HandleOf(g_followVeh);
    if (!v || handle < 0 || (Field<uint8_t>(v, 0x5A) >> 3) == 5) return;  // its copy comes with the next states near it
    std::vector<int> open;
    for (int seat = 0; seat < std::min<int>(Field<uint8_t>(v, kMaxPassengers), 8); ++seat)
        if (!players::SeatTaken(v, seat)) open.push_back(seat);
    if (open.empty()) {
        int type = Field<int32_t>(v, kSubclass);
        CVector at = PosOf(v);
        bool found = false;
        float ground = FindGroundZ ? FindGroundZ(at.x, at.y, at.z, &found, nullptr) : 0.0f;
        bool aloft = (type == TYPE_HELI || type == TYPE_PLANE) && (!found || at.z - ground > 6.0f);
        if (!aloft) {
            g_followVeh = 0;
        } else if (boardHostAircraft && boardHostAircraft(v)) {
            LOGI("Aboard the host's aircraft %04X where its mission put it: no seat in it", g_followVeh);
            g_followVeh = 0;
        }
        return;
    }
    int rank = std::max(players::PartnerRank(net::Net().MyId()), 0);
    int seat = open[std::min<size_t>((size_t)rank, open.size() - 1)];
    Cmd(0x0430).I(GetPedRef(me)).I(handle).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    LOGI("Seated in the host's vehicle %04X where its mission put it (seat %d)", g_followVeh, seat);
    g_followVeh = 0;
}

void Follow(Reader& r, int32_t area) {
    Vec3 to = r.Vec(), from = r.Vec();  // the host's new spot, where it was
    int8_t fromArea = r.I8();
    float heading = r.F32();
    uint8_t named = r.U8();  // none: all partners; else the ones away from the start point the host started at (Y)
    auto& s = net::Net();
    bool toUs = named == 0;
    for (uint8_t i = 0; i < named; ++i) toUs = r.U8() == s.MyId() || toUs;
    void* me = FindPlayerPed(-1);
    if (!r.Ok() || !toUs || !me || area < 0 || area > 255) return;
    const char* busy = OnMission && OnMission()           ? "a mission of its own"
                       : g_miniGame && *g_miniGame         ? "a minigame or a shop"
                       : Field<float>(me, kHealth) <= 0.0f ? "dead"
                                                           : nullptr;
    if (busy) {
        LOGI("The host's %s to area %d: we stay (%s)", named ? "start now" : "mission moved it", area, busy);
        return;
    }
    // a short way off, out of a cutscene (the PC host's kMovedAfterScene, 30 m at most): in a car (or put back into it by
    // the scene's end) we stay in it, it needs no carrying there
    if (!named && area == 0 && fromArea == 0 && std::hypot(to.x - from.x, to.y - from.y, to.z - from.z) <= 30.0f &&
        (g_inScene ? g_car >= 0 : InCar(me))) {
        LOGI("The host's mission moved it a few metres off: we are in a car and stay");
        return;
    }
    int rank = std::max(players::PartnerRank(s.MyId()), 0);
    CVector at{to.x, to.y, to.z}, p = BesideHost(at, heading, rank);
    if (rank >= 1) {
        p = ClearSide(at, heading, p);
        g_wallCheck = {true, at, p, heading, 0};
    }
    uint16_t hostRide = players::RideOf(s.HostId());
    if (g_inScene) {
        // the host's cutscene holds us at its place: its end puts us there, not back where we stood before it (nor into
        // the car we sat in then)
        g_scenePos = p, g_sceneArea = (int8_t)area, g_sceneHeading = heading;
        g_car = g_seat = -1;
    } else {
        if (onHostMove && onHostMove(area != 0, named != 0)) return;  // aboard: the vehicle brings us
        void* v = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
        void* driver = v ? Field<void*>(v, kDriver) : nullptr;
        bool gunCar = v && partnersCar && partnersCar(v);
        // riding with another player: its car brings us, into an interior too while it still drives (the plane's hold).
        // To a start point (start now) on foot, whoever drives. The partners' car of "Reuniting the Families" stays where
        // the chase left it, everyone out of it to the host on foot.
        int driverId = driver && driver != me ? players::CopyOf(driver) : -1;
        if (driverId >= 0 && !named && (area == 0 || players::RideOf((uint8_t)driverId)) && !gunCar) return;
        // Nor beside a host in a vehicle: 1.5 m from its car is on it, and a story race's start that moved the host's car
        // threw both cars up (the PC's 16.11). We come on foot then, ours stays. Two bikes fit.
        int hh = players::HandleOf(s.HostId());
        void* hp = hh >= 0 && GetPed ? GetPed(hh) : nullptr;
        void* hostVehicle = hp && InCar(hp) ? Field<void*>(hp, kPedVehicle) : nullptr;
        bool besideHostVehicle = hostRide && !(v && IsBike(v) && hostVehicle && IsBike(hostVehicle));
        bool ownLeft = v && driver == me && besideHostVehicle;  // read before the warp: it takes us out at once
        // A jetpack goes with the move: SET_CHAR_COORDINATES is CPed::Teleport, which flushes a player's tasks
        // (CPedIntelligence::FlushImmediately(true) for ped types 0 and 1, as the PC's), the jetpack's among them. "Green
        // Goo" gives the host its jetpack and moves it 92 m, and ours came from the host's state (host-mission's FollowHost)
        // a moment before: the move took it and none came again (the PC's 26.11). Put on again after it.
        static auto jetpackTask = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence14GetTaskJetPackEv");
        void* intel = Field<void*>(me, 0x538);  // CPed::m_pIntelligence
        bool jetpack = !named && intel && jetpackTask && jetpackTask(intel);
        int h = GetPedRef(me);
        if (v && (area != 0 || driver != me || named || gunCar || besideHostVehicle))
            Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD: the car stays
        if (ownLeft && forgetOwnRide) forgetOwnRide();     // a new one by the host's full one (host-mission)
        Cmd(0x04BB).I(area).Run();                           // SET_AREA_VISIBLE
        Cmd(0x0860).I(h).I(area).Run();                      // SET_CHAR_AREA_VISIBLE
        Cmd(0x00A1).I(h).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES (a car we drive outdoors comes along)
        Cmd(0x0173).I(h).F(heading * 57.29578f).Run();       // SET_CHAR_HEADING
        if (jetpack && game::ModelReady(370)) {  // its model was in use a moment ago
            Cmd(0x07A7).I(h).Run();  // TASK_JETPACK
            LOGI("The host's move took our jetpack: put on again");
        }
        game::radar::LightArea(area, p.x, p.y);
        game::radar::UseStreetDoor(area, p.x, p.y, from.x, from.y);
        if (named)
            chat::Add(Format(TR("%s начинает миссию. Вы перемещены к маркеру.",
                                "%s is starting a mission. You have been moved to the marker."),
                             s.PeerName(s.HostId()).c_str()),
                      0xFFC8C8C8);
    }
    if (hostRide && area == 0 && !g_inScene) g_followVeh = hostRide, g_followVehUntil = NowMs() + 3000;
    g_followMs = NowMs();
    if (named) LOGI("The host started its mission now without us at its start point: brought over");
    else LOGI("The host's mission moved it %.0f m (area %d to %d): following",
              std::sqrt((to.x - from.x) * (to.x - from.x) + (to.y - from.y) * (to.y - from.y) + (to.z - from.z) * (to.z - from.z)),
              fromArea, area);
}

// ---- the story's credits (g_credits)
constexpr int kCreditsTrack = 9, kSkipWidget = 0x29;       // the script's PRELOAD_BEAT_TRACK before them; their skip button
const CVector kAfterCredits{2494.48f, -1684.64f, 13.51f};  // where the script sets CJ down after them, by his house
constexpr float kAfterCreditsHeading = 3.546f;             // degrees

// The game draws them from here after its fade (Render2dStuffAfterFade, Idle). CCredits::bCreditsGoing is up for the time
// of the drawing alone and the skip button away: CCredits::Update ends them at a tap on it, and skipping is the host's.
void (*o_renderCredits)() = nullptr;
bool* g_creditsGoing = nullptr;
void** g_widgets = nullptr;  // CTouchInterface::m_pWidgets
// This build's lines stand three times further apart than the PC's (scale * 3 * 20 against scale * 20, the gaps * 25 the
// same way) and go up at the PC's pace (a pixel in 23 ms), so together a phone's credits lagged behind the PC's three times
// over, 12 minutes against 4 (23.12). Online they go three times faster: the same line at the same moment for everybody.
// A partner's by the real clock: this build's game clock drops each frame's part of a millisecond.
uint32_t* g_creditsStart = nullptr;       // CCredits::CreditsStartTime
const uint32_t* g_gameTime = nullptr;     // CTimer::m_snTimeInMilliseconds
constexpr uint32_t kCreditsPace = 3;
void H_renderCredits() {
    bool ours = g_credits.on && g_creditsGoing && g_widgets;
    if (!g_creditsStart || !g_gameTime || (!ours && !(net::Net().Online() && g_creditsGoing && *g_creditsGoing))) return o_renderCredits();
    uint32_t was = *g_creditsStart, passed = ours ? (uint32_t)(NowMs() - g_credits.toldMs) : *g_gameTime - was;
    *g_creditsStart = *g_gameTime - passed * kCreditsPace;
    if (ours) {
        void* button = std::exchange(g_widgets[kSkipWidget], nullptr);
        *g_creditsGoing = true;
        o_renderCredits();
        *g_creditsGoing = false;
        g_widgets[kSkipWidget] = button;
    } else {
        o_renderCredits();
    }
    *g_creditsStart = was;
}

void EndCredits() {
    bool on = std::exchange(g_credits, {}).on;
    void* me = on ? FindPlayerPed(-1) : nullptr;
    if (!me) return;
    Cmd(0x0955).Run();             // STOP_BEAT_TRACK
    Cmd(0x043C).I(1).Run();        // SET_MUSIC_DOES_FADE
    g_watchFollowed = false;       // not beside a host still up in the air (StopWatching)
    int h = GetPedRef(me);
    Cmd(0x04D7).I(h).I(0).Run();  // FREEZE_CHAR_POSITION off
    LOGI("The credits are over here");
    if (Down(me)) return;          // the hospital takes it from here
    Cmd(0x0792).I(h).Run();        // CLEAR_CHAR_TASKS_IMMEDIATELY, as the script: one of the places is the bay
    Cmd(0x03CB).F(kAfterCredits.x).F(kAfterCredits.y).F(kAfterCredits.z).Run();  // LOAD_SCENE
    float heading = kAfterCreditsHeading / 57.29578f;
    CVector p = ClearSide(kAfterCredits, heading, BesideHost(kAfterCredits, heading, std::max(players::PartnerRank(net::Net().MyId()), 0)));
    Cmd(0x00A1).I(h).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES
    Cmd(0x0173).I(h).F(kAfterCreditsHeading).Run();      // SET_CHAR_HEADING
}

// shortcut: a partner who joins while they roll sees none, worth a resend to it if anyone asks
void CreditsUpdate() {
    if (!g_credits.told) return;
    void* me = FindPlayerPed(-1);
    float x, y, z;
    int8_t area;
    int mode;
    bool host = players::StateOf(net::Net().HostId(), x, y, z, area, mode);
    if (!g_credits.on) {
        // after our copy of the last cutscene, and as any scene of the host's: not in a shop, in the air, on a vehicle's back
        if (!host || g_cs != 0 || g_inScene || (OnMission && OnMission()) || (g_miniGame && *g_miniGame) || Down(me) ||
            InAirOrWater(me) || Field<void*>(me, kAttachedTo) || Field<int8_t>(me, 0x4B) != 0)
            return;
        g_credits.on = g_credits.music = true;
        Cmd(0x043C).I(0).Run();              // SET_MUSIC_DOES_FADE: it plays on through the dark
        Cmd(0x0952).I(kCreditsTrack).Run();  // PRELOAD_BEAT_TRACK
        if (InCar(me)) {
            CVector p = PosOf(me);
            Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        }
        LOGI("The host's credits roll here (%d ms after its own)", (int)(NowMs() - g_credits.toldMs));
    }
    if (!host || Down(me)) return EndCredits();
    if (g_credits.music) {
        int status = 0;
        Cmd(0x0953).Out(&status).Run();  // GET_BEAT_TRACK_STATUS: 2 loaded
        if (status == 2) Cmd(0x0954).Run(), g_credits.music = false;  // PLAY_BEAT_TRACK
    }
    // apart from the host's copy and the other partners': SET_CHAR_COORDINATES clears its place of whoever stands in it
    CVector at{x, y, z + 3.0f * (float)(1 + std::max(players::PartnerRank(net::Net().MyId()), 0))};
    int h = GetPedRef(me);
    if (Dist(PosOf(me), at) > 0.05f) Cmd(0x00A1).I(h).F(at.x).F(at.y).F(at.z - 1.0f).Run();
    Cmd(0x04D7).I(h).I(1).Run();  // FREEZE_CHAR_POSITION
}

// ---- skipping a cutscene takes everybody (the PC's): the skip button only asks, the host skips once all players in its
// world said yes; the partners' copies of the cutscene end with the host's (CS_END). The button is the game's own
// (CCutsceneMgr::IsCutsceneSkipButtonBeingPressed: the pad, the keyboard, the touch button 41), asked by
// CCutsceneMgr::Update_overlay, which then skips (the call's place told by its return address: the scripts' own skips,
// CRunningScript::Process and its commands, ask it too and stay theirs).
bool g_skipHeld = false;      // the button was down in the last frame: one press, one vote
bool g_skipOpen = false;      // a vote is on
uint64_t g_skipSince = 0;     // host: when it began
std::set<uint8_t> g_skipYes;  // who said yes (as the host last told)
uint8_t g_skipNo = 0xFF;      // who wants to watch on (shown for a moment)
uint64_t g_skipNoMs = 0;
uintptr_t g_overlay = 0;      // CCutsceneMgr::Update_overlay
uint32_t (*CutsceneTimeMsFn)() = nullptr;
bool OurCutsceneRuns() { return g_running && *g_running; }

void SendSkipState() {
    Writer w(proto::G_CUTSCENE);
    w.U8(CS_SKIP_STATE);
    w.Str("", 32);
    w.I32(0);
    w.U8(g_skipOpen);
    w.U8(g_skipNo);
    w.U8((uint8_t)g_skipYes.size());
    for (uint8_t id : g_skipYes) w.U8(id);
    net::Net().Send(proto::CH_RELIABLE, w);
}
void CloseSkipVote(uint8_t no) {
    if (!g_skipOpen && no == 0xFF) return;
    g_skipOpen = false;
    g_skipYes.clear();
    g_skipNo = no;
    g_skipNoMs = no == 0xFF ? 0 : NowMs();
    if (net::Net().IsHost()) SendSkipState();
}
// a vote from a player (the host's own too); the host runs the vote
void SkipVote(uint8_t who, bool yes) {
    auto& s = net::Net();
    if (!s.IsHost()) {
        Writer w(proto::G_CUTSCENE);
        w.U8(CS_SKIP_VOTE);
        w.Str("", 32);
        w.I32(0);
        w.U8(yes);
        s.Send(proto::CH_RELIABLE, w);
        if (yes) g_skipYes.insert(who);  // shown at once, the host's answer follows
        return;
    }
    // none of ours runs (the partner's copy is late, or it is a scene of its own game): told so, or its yes stayed "said"
    if (!OurCutsceneRuns()) return who == s.MyId() ? void() : SendSkipState();
    if (!yes) return CloseSkipVote(who);
    if (!g_skipOpen) g_skipSince = NowMs(), g_skipNo = 0xFF, g_skipNoMs = 0;
    g_skipOpen = true;
    g_skipYes.insert(who);
    LOGI("Cutscene skip: player %u agreed (%zu of %zu)", who, g_skipYes.size(), s.Peers().size());
    SendSkipState();
}
bool (*o_skipButton)() = nullptr;
bool HookSkipButton() {
    bool down = o_skipButton();
    uintptr_t from = (uintptr_t)__builtin_return_address(0);
    if (!g_overlay || from < g_overlay || from > g_overlay + 0x800 || !net::Net().Online()) return down;
    // a partner's cutscene of its own game (no copy of the host's: a school, a date): its own to skip, as offline
    if (!net::Net().IsHost() && g_cs == 0) return down;
    bool press = down && !g_skipHeld;
    g_skipHeld = down;
    if (press && !g_skipYes.count(net::Net().MyId())) SkipVote(net::Net().MyId(), true);
    return false;
}
// a player in our world (its copy here): one waiting in the menu sees no cutscene and has no say
bool InOurWorld(uint8_t id) {
    if (id == net::Net().MyId()) return true;
    int h = players::HandleOf(id);
    return h >= 0 && GetPed(h);
}
void HostSkipUpdate() {
    if (!g_skipOpen) return;
    if (!OurCutsceneRuns() || NowMs() - g_skipSince > 15000) return CloseSkipVote(0xFF);  // over, or no answer
    // ours plays (its clock runs: not while it loads), and we said yes
    if (!g_skipYes.count(net::Net().MyId()) || !CutsceneTimeMsFn || CutsceneTimeMsFn() == 0) return;
    for (auto& [id, peer] : net::Net().Peers())
        if (InOurWorld(id) && !g_skipYes.count(id)) return;
    LOGI("Cutscene skipped: everybody agreed");
    CloseSkipVote(0xFF);
    if (SkipCutscene) SkipCutscene();
}
void HandleSkip(uint8_t from, uint8_t op, Reader& r) {
    auto& s = net::Net();
    if (op == CS_SKIP_VOTE) {
        bool yes = r.U8() != 0;
        if (r.Ok() && s.IsHost() && from != s.MyId()) SkipVote(from, yes);
        return;
    }
    bool open = r.U8() != 0;
    uint8_t no = r.U8(), n = r.U8();
    std::set<uint8_t> yes;
    for (uint8_t i = 0; i < n && r.Ok(); ++i) yes.insert(r.U8());
    if (!r.Ok() || from != s.HostId() || s.IsHost()) return;
    g_skipOpen = open;
    g_skipYes = std::move(yes);
    g_skipNo = no;
    g_skipNoMs = !open && no != 0xFF ? NowMs() : 0;  // a vote closes with the name of who wants to watch on
}

void HandleCutscene(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    std::string name = r.Str(32);
    int32_t area = r.I32();
    auto& session = net::Net();
    if (op == CS_SKIP_VOTE || op == CS_SKIP_STATE) return HandleSkip(from, op, r);
    if (from != session.HostId() || session.IsHost() || !FindPlayerPed(-1)) return;
    switch (op) {
    case CS_LOAD: {
        std::string table = r.Str(8);
        if (r.Ok()) LoadCutscene(name, table);
        break;
    }
    case CS_START:
        if (r.Ok() && area >= 0 && area <= 255) g_startAsked = true, g_csArea = area;
        break;
    case CS_END:
        LOGI("Host cutscene ended (state %d here)", g_cs);
        if (g_cs == 2 && g_running && *g_running && SkipCutscene) SkipCutscene();
        if (g_cs == 1 || g_cs == 2) g_cs = 3;
        break;
    case CS_FOLLOW: Follow(r, area); break;
    case CS_SPOT: {
        Spot s{};
        s.atMs = r.F32();
        Vec3 g = r.Vec();
        s.ground = {g.x, g.y, g.z};
        s.heading = r.F32();
        s.pose = r.U8();
        // the act, the walk, its turn and the seats of a car: the phone stands at the spot as it is
        if (r.Ok() && g_cs != 0 && std::isfinite(s.atMs) && g_spots.size() < 256) g_spots.push_back(s);
        break;
    }
    default: break;
    }
}

}  // namespace

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetVehicleRef = Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    OnMission = Fn<bool (*)()>("_ZN11CTheScripts18IsPlayerOnAMissionEv");
    LineClear = Fn<decltype(LineClear)>("_ZN6CWorld21GetIsLineOfSightClearERK7CVectorS2_bbbbbbb");
    FindGroundZ = Fn<decltype(FindGroundZ)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    g_miniGame = (const bool*)game::Addr("_ZN11CTheScripts19bMiniGameInProgressE");
    LoadCutsceneData = Fn<void (*)(const char*)>("_ZN12CCutsceneMgr16LoadCutsceneDataEPKc");
    StartCutscene = Fn<void (*)()>("_ZN12CCutsceneMgr13StartCutsceneEv");
    SkipCutscene = Fn<void (*)()>("_ZN12CCutsceneMgr12SkipCutsceneEv");
    ConstructPedModel = Fn<void (*)(uint32_t, void*, const void*, bool)>("_ZN8CClothes17ConstructPedModelEjR15CPedClothesDescPKS0_b");
    g_statsFloat = (float*)game::Addr("_ZN6CStats14StatTypesFloatE");
    if (game::Address(game::Unexported::PLAYER_CLOTHES))
        game::Hook("_ZN8CClothes21RebuildCutscenePlayerEP10CPlayerPedi", (void*)HookRebuildCutscenePlayer, (void**)&o_rebuildCs);
    CutsceneTimeMs = Fn<uint32_t (*)()>("_ZN12CCutsceneMgr29GetCutsceneTimeInMillesecondsEv");
    UpdateRwMatrix = Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    BlendById = Fn<void* (*)(void*, int, int, float)>("_ZN12CAnimManager14BlendAnimationEP7RpClump12AssocGroupId11AnimationIdf");
    HasCutsceneFinished = Fn<bool (*)()>("_ZN12CCutsceneMgr19HasCutsceneFinishedEv");
    g_loadStatus = (int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE");
    g_running = (bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    g_offset = (CVector*)game::Addr("_ZN12CCutsceneMgr17ms_cutsceneOffsetE");
    net::Net().SetHandler(proto::G_FADE, HandleScreen);
    net::Net().SetHandler(proto::G_CUTSCENE, HandleCutscene);
    g_camera = (void*)game::Addr("TheCamera");
    MoveLinear = Fn<void (*)(void*, CVector*, CVector*, float, bool)>("_ZN7CCamera16VectorMoveLinearEP7CVectorS1_fb");
    TrackLinear = Fn<void (*)(void*, CVector*, CVector*, float, bool)>("_ZN7CCamera17VectorTrackLinearEP7CVectorS1_fb");
    LerpFov = Fn<void (*)(void*, float, float, float, bool)>("_ZN7CCamera7LerpFOVEfffb");
    net::Net().SetHandler(proto::G_SCENE_CAM, HandleSceneCam);
    g_creditsGoing = (bool*)game::Addr("_ZN8CCredits13bCreditsGoingE");
    g_creditsStart = (uint32_t*)game::Addr("_ZN8CCredits16CreditsStartTimeE");
    g_gameTime = (const uint32_t*)game::Addr("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_widgets = (void**)game::Addr("_ZN15CTouchInterface10m_pWidgetsE");
    game::Hook("_ZN8CCredits6RenderEv", (void*)H_renderCredits, (void**)&o_renderCredits);
    g_overlay = (uintptr_t)game::Addr("_ZN12CCutsceneMgr14Update_overlayEv");
    partner::sceneHero = [] { return sceneHero ? sceneHero() : nullptr; };
    CutsceneTimeMsFn = Fn<uint32_t (*)()>("_ZN12CCutsceneMgr29GetCutsceneTimeInMillesecondsEv");
    game::Hook("_ZN12CCutsceneMgr32IsCutsceneSkipButtonBeingPressedEv", (void*)HookSkipButton, (void**)&o_skipButton);
    game::Hook("_ZN9CRenderer19ConstructRenderListEv", (void*)H_renderList, (void**)&o_renderList);
}

// The host's own story cutscene, played by the partners too (story-sender): their copies here on their ways (the PC's)
bool g_hostHolding = false;
void HostHoldPartners() {
    bool on = sharedCutscene && sharedCutscene() && g_running && *g_running && CutsceneTimeMs;
    if (!on) {
        if (g_hostHolding) partner::ReleaseAll(), LetCopiesGo();
        g_hostHolding = false;
        return;
    }
    g_hostHolding = true;
    partner::UpdateTalk();
    HoldCopies(SceneNameNow(), CutsceneTimeMs());
}

void Update() {
    if (!FindPlayerPed || !FindPlayerPed(-1)) return;
    mocap::Update();
    auto& s = net::Net();
    if (s.Online() && s.IsHost()) HostHoldPartners();
    if (s.Online() && s.IsHost()) HostSkipUpdate();
    if (s.Online() && !s.IsHost()) {
        // the host's vote while no cutscene of its runs here (it never started): nothing here can answer it, and the host
        // waited 15 s for us. A scene a little late here gets 3 s to start and be watched (the PC's)
        static uint64_t voteWithoutScene = 0;
        if (!g_skipOpen || OurCutsceneRuns() || g_skipYes.count(s.MyId())) voteWithoutScene = 0;
        else if (!voteWithoutScene) voteWithoutScene = NowMs();
        else if (NowMs() - voteWithoutScene > 3000) SkipVote(s.MyId(), true);
    }
    if (s.Online() && !s.IsHost()) CreditsUpdate(), SceneUpdate(), KeepFrozen();
    if (s.Online() && !s.IsHost()) SeatWithHost(), StandClearOfWall();
    if (g_cs == 0) return;
    if (g_cs == 1 && g_startAsked && g_loadStatus && *g_loadStatus == 2) {
        CVector o = g_offset ? *g_offset : CVector{};
        Cmd(0x01B4).I(0).I(0).Run();             // SET_PLAYER_CONTROL off
        Cmd(0x04BB).I(g_csArea).Run();           // SET_AREA_VISIBLE: cutscenes in interiors
        EnterScene(FindPlayerPed(-1), o, g_csArea);
        Cmd(0x03CB).F(o.x).F(o.y).F(o.z).Run();  // LOAD_SCENE around the cutscene
        StartCutscene();
        // the host's script faded out before its scene and fades in after START_CUTSCENE; that fade is not taken while
        // our scene plays (HandleScreen), and ours played on a black screen
        if (g_weFaded) Cmd(0x016A).I(500).I(1).Run();  // DO_FADE in
        g_weFaded = false;
        g_cs = 2;
        LOGI("Host cutscene started here");
    } else if (g_cs == 1 && !g_startAsked && NowMs() - g_csSinceMs > 60000) {
        LOGI("Host cutscene: no start in a minute, ours cleared");
        ClearCutscene();
    } else if (g_cs == 2 && HasCutsceneFinished && HasCutsceneFinished()) {
        LeaveScene();
        g_cs = 3;  // ours is through before the host's: we play on
    } else if (g_cs == 2) {
        FollowWay();
    } else if (g_cs == 3 && (!g_running || !*g_running || (HasCutsceneFinished && HasCutsceneFinished()))) {
        ClearCutscene();
    }
}

// The world goes: the host's scene here, our part in it and what we held for it go with it (the PC's Missions Reset); the
// next world's player has its control, its camera and its fade of its own
void OnWorldGone() {
    g_weFaded = g_weWide = g_weFroze = g_hostBlack = false;
    g_watching = g_sceneHave = false;
    g_credits = {};
    g_cs = 0;
    g_car = g_seat = -1;
    g_spots.clear();
    g_placed = g_walking = g_holding = false;
    g_copyHolds.clear();
    g_inScene = false;
    g_hostHolding = false;
}

void Clear() {
    if (g_hostHolding) partner::ReleaseAll(), LetCopiesGo();
    g_hostHolding = false;
    g_skipOpen = g_skipHeld = false;
    g_skipYes.clear();
    g_skipNo = 0xFF, g_skipNoMs = 0;
    if (FindPlayerPed) EndCredits();
    if (FindPlayerPed && FindPlayerPed(-1)) StopWatching();
    g_watching = g_sceneHave = false;
    if (g_cs == 2 && g_running && *g_running && SkipCutscene) SkipCutscene();
    if (g_cs != 0) ClearCutscene();
    if (g_weFaded) Cmd(0x016A).I(500).I(1).Run();
    if (g_weWide) Cmd(0x02A3).I(0).Run();
    g_weFaded = g_weWide = g_hostBlack = false;
    Freeze(false);
}

// the vote's line (the PC's CutsceneSkipText): who wants to skip, whom we wait for, or who wants to watch on
void Draw() {
    auto& s = net::Net();
    if (!s.Online()) return;
    uint8_t me = s.MyId();
    std::string line;
    if (!g_skipOpen) {
        if (g_skipNo != 0xFF && g_skipNo != me && g_skipNoMs && NowMs() - g_skipNoMs < 3000)
            line = Format(TR("%s хочет досмотреть катсцену", "%s wants to keep watching"), s.PeerName(g_skipNo).c_str());
    } else {
        std::string yes, wait;
        int yesCount = 0;
        for (auto& [id, peer] : s.Peers()) {
            if (id == me || (s.IsHost() && !InOurWorld(id))) continue;
            std::string& list = g_skipYes.count(id) ? yes : wait;
            list += (list.empty() ? "" : ", ") + s.PeerName(id);
            yesCount += g_skipYes.count(id) ? 1 : 0;
        }
        if (g_skipYes.count(me)) line = wait.empty() ? "" : Format(TR("Ждём ответа %s", "Waiting for %s to answer"), wait.c_str());
        else if (!yes.empty())
            line = Format(yesCount > 1 ? TR("%s хотят пропустить катсцену", "%s want to skip the cutscene")
                                       : TR("%s хочет пропустить катсцену", "%s wants to skip the cutscene"),
                          yes.c_str());
    }
    if (line.empty()) return;
    float W = ui::ScreenW(), H = ui::ScreenH(), size = ui::Within(line, 0.032f, W * 0.8f), lh = ui::LineHeight(size);
    float w = ui::TextWidth(line, size) + lh, y = H * 0.12f;
    ui::Rect(W * 0.5f - w * 0.5f, y - lh * 0.3f, W * 0.5f + w * 0.5f, y + lh * 1.2f, 0xB0000000);
    ui::Reserve(W * 0.5f - w * 0.5f, y - lh * 0.3f, W * 0.5f + w * 0.5f, y + lh * 1.2f);
    ui::Text(W * 0.5f, y, line, size, 0xFFFFFFFF, ui::CENTER);
}

bool SkipAsked() { return net::Net().Online() && g_skipOpen && !g_skipYes.count(net::Net().MyId()); }
bool HostSceneHere() { return g_cs != 0 || g_loadingHost; }
void PrepareScene(const char* name) { partner::Prepare(name); }
void KeepWatching() {
    if (SkipAsked()) SkipVote(net::Net().MyId(), false);
}

bool Watching() { return g_watching; }

}  // namespace coop::hostscenes
