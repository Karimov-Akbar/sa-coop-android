#include "features/minigames/Minigames.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <strings.h>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"

namespace coop::minigames {

std::function<bool()> hostOnMission, replicating;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { BEAT_PRELOAD = 1, BEAT_PLAY = 2, BEAT_STOP = 3, BEAT_DANCE = 5, BEAT_TIME = 6 };
enum : uint8_t { SCORE_JOIN = 1, SCORE_POINTS = 2, SCORE_DONE = 3 };
enum : uint8_t { KIND_LOWRIDER = 1, KIND_DANCE = 2 };
constexpr int kDanceScript = 35;  // the streamed DANCE (dance.scm): the same index in the PC's script.img and our scriptv1.img
// mainv1.scm's globals by byte offset (the PC's in brackets, paired by tools/scm_map.py and DANCE's code lined up)
constexpr uint32_t kLowRunning = 4100, kLowScore = 4104;                       // LOWGAME's ($4068, $4072)
constexpr uint32_t kDanceFlags = 26716, kDanceScore = 26720, kDanceQuit = 26728;  // ($21180, $21184, $21192)
constexpr uint32_t kDanceCams = 26796;  // its five cameras: six float arrays of five, x y z, then the aim's ($21260)
constexpr int kDanceCamFloats = 30;
constexpr int kLocals = 0x6C, kIsMission = 0x12C;  // CRunningScript (Script.cpp's layout)
constexpr int kScriptSpaceSize = 339000;
constexpr int kMatrix = 0x18, kHealth = 0x6AC, kPedFlags = 0x585, kPedVehicle = 0x708, kDriver = 0x5A0;
// the lowrider contest's partner side: a Savanna with hydraulics for one with no lowrider, HFYPRO on its door, the
// arrows' thread (BDISPLY, started by SWEET6 and LOWR at 0x1EFE0 of mainv1.scm) and its globals: the ring's flash
// ($4224), its stop ($4240), shown ($4256); the PC's $4172, $4176, $4192
constexpr int kLoanerModel = 567, kHydraulics = 1087, kGirlModel = 64;
constexpr uint32_t kBdisply = 0x1EFE0, kLowHit = 4224, kBeatStop = 4240, kBeatShown = 4256;
// SWEET6's cameras at the meet, for CJ's car there (the PC's: the same place in both games)
const CVector kMeetCar{1793.496f, -1907.423f, 12.399f};
const CVector kOpenCam{1788.516f, -1910.318f, 14.890f}, kOpenLook{1789.355f, -1909.843f, 14.627f};
const CVector kMeetCams[5] = {{1803.978f, -1909.369f, 15.067f}, {1795.369f, -1900.999f, 14.179f},
                              {1788.793f, -1902.990f, 13.720f}, {1789.377f, -1912.195f, 14.067f},
                              {1796.409f, -1912.231f, 13.832f}};

uint8_t* g_space = nullptr;
void* const* g_active = nullptr;
const int32_t* g_missionFlag = nullptr;
void* g_audio = nullptr;  // AEAudioHardware
void* (*FindPlayerPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
void* (*GetVehicle)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int32_t (*TrackPlayTime)(void*) = nullptr;  // CAEAudioHardware::GetTrackPlayTime: its stream thread's, -8 when none plays

int32_t& Var(uint32_t off) { return Field<int32_t>(g_space, (int)off); }
bool Named(void* s, const char* name) { return s && !strncasecmp((const char*)s + 0x10, name, 8); }
CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : CVector{};
}
void* VehicleOf(void* ped) { return ped && (Field<uint8_t>(ped, kPedFlags) & 1) ? Field<void*>(ped, kPedVehicle) : nullptr; }
bool OnOwnMission() {
    return g_missionFlag && *g_missionFlag > 0 && *g_missionFlag < kScriptSpaceSize && Var((uint32_t)*g_missionFlag) != 0;
}
// our place among the partners (the host left out): the right hand, behind, the left (the PC's PartnerSide)
float SideAngle() {
    auto& s = net::Net();
    int rank = 0;
    for (auto& [id, peer] : s.Peers()) rank += id != s.HostId() && id < s.MyId();
    return rank == 1 ? 3.14159265f : rank >= 2 ? -1.5707963f : 0.0f;
}

// ---------------------------------------------------------------- host
struct Taking {  // a partner who plays along
    int32_t lastBeat = -1, danceTotal = 0;
    bool done = false;
};
struct Host {
    uint8_t kind = 0;
    bool joined = false, done = false;
    uint64_t holdUntil = 0;  // the minigame's end held for the partners' last points
    std::map<uint8_t, Taking> took;
} g_host;

void SendBeat(uint8_t op, const std::function<void(Writer&)>& more = nullptr) {
    Writer w(proto::G_BEAT);
    w.U8(op);
    if (more) more(w);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// our playback position of the contest's track, ten times a second: the partners' arrows run on it
void SendBeatTime() {
    static uint64_t lastMs = 0;
    if (!TrackPlayTime || !g_audio || NowMs() - lastMs < 100) return;
    lastMs = NowMs();
    int32_t status = 0;
    Cmd(0x0953).Out(&status).Run();  // GET_BEAT_TRACK_STATUS: 3 playing
    int32_t t = status == 3 ? TrackPlayTime(g_audio) : -1;
    if (t < 0) return;
    Writer w(proto::G_BEAT);
    w.U8(BEAT_TIME);
    w.I32(t);
    net::Net().Send(proto::CH_STATE, w);
}

void ReleaseHold() {
    if (!g_host.holdUntil) return;
    g_host.holdUntil = 0;
    if (g_host.kind == KIND_LOWRIDER) Var(kLowRunning) = 0;  // the mission goes on to the result
    else Var(kDanceFlags) &= 0x7FFFFFFF;                     // bit 31: the dance runs
    LOGI("Minigame %u: its end goes on (%s)", g_host.kind, g_host.done ? "the partners are done" : "no word from them");
}

void HandleScore(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), kind = r.U8();
    int32_t beat = r.I32(), points = r.I32();
    if (!r.Ok() || !net::Net().IsHost() || from == net::Net().MyId() || kind != g_host.kind || !g_host.kind || !g_space) return;
    Taking& t = g_host.took[from];
    if (op == SCORE_JOIN) {
        g_host.joined = true;
        LOGI("Minigame %u: player %u plays along", kind, from);
    } else if (op == SCORE_POINTS && kind == KIND_LOWRIDER) {
        if (beat <= t.lastBeat) return;  // each beat once
        t.lastBeat = beat;
        Var(kLowScore) += std::clamp(points, 0, 500);
    } else if (op == SCORE_POINTS && kind == KIND_DANCE) {
        if (points > t.danceTotal) Var(kDanceScore) += std::min(points - t.danceTotal, 200);
        t.danceTotal = std::max(t.danceTotal, points);  // a quit zeroes only the partner's own run
    } else if (op == SCORE_DONE) {
        t.done = true;
        for (auto& [id, other] : g_host.took)  // the end waits for the last of those who play along
            if (!other.done) return;
        g_host.done = true;
        ReleaseHold();
    }
}

// ---------------------------------------------------------------- partner
struct Partner {
    uint8_t kind = 0;
    int stage = 0;  // 1 getting ready (the dance: its script loading), 2 playing
    int16_t track = 0;
    CVector at{};
    float heading = 0.0f;
    int32_t sent = -1;
    uint64_t since = 0;
    bool sawThread = false;
    float cams[kDanceCamFloats] = {};
    // the lowrider contest: our car, a loaner or our own; the host's word to play; LOWGAME's counts of the last four beats
    int car = -1;
    bool loaner = false, play = false;
    int32_t lastBeat = -1;
    int combo = 0, perfect = 0, good = 0, bad = 0, judged = 0;
    // the girl on our door and her mood (-1 idle, 0..5), her good and bad beats, our last move, a missed beat
    int girl = -1;
    bool girlOnCar = false, ifp = false;
    int level = -1, shown = -1, cheers = 0, boos = 0, lastMove = 0;
    bool slip = false;
    const char* once = nullptr;
    const char* loop = nullptr;
    uint64_t onceMs = 0;
    // the meet's cameras on our car: -2 none, -1 the opening shot, 0..4 the round
    CVector hostCar{}, camShift{};
    int cam = -2;
    uint64_t camMs = 0;
    bool camButton = false;
} g_part;

// The host's playback position of the contest's track, our clock's offset from it: our arrows and judging run on it and
// stay with the host's music, a stall of either game's stream no more moves the two apart
struct BeatClock {
    bool have = false;
    int64_t offset = 0;
    uint64_t recvMs = 0;
} g_clock;
void HearBeatTime(int32_t t) {
    int64_t sample = (int64_t)t - (int64_t)NowMs();
    if (!g_clock.have || std::llabs(sample - g_clock.offset) > 250) g_clock.offset = sample;
    else g_clock.offset += (sample - g_clock.offset) / 8;  // the network's jitter smoothed out
    g_clock.have = true, g_clock.recvMs = NowMs();
}
// CAEStreamThread::GetTrackPlayTime, read by CAEAudioHardware::GetBeatInfo: what GET_BEAT_PROXIMITY tells BDISPLY and our
// judge (the radio's play time too, off during the contest)
int32_t (*o_playTime)(void*) = nullptr;
int32_t HookPlayTime(void* thread) {
    int32_t own = o_playTime(thread);
    if (own < 0 || g_part.kind != KIND_LOWRIDER || g_part.stage != 2 || !g_clock.have || NowMs() - g_clock.recvMs > 2000) return own;
    return (int32_t)std::max<int64_t>(0, (int64_t)NowMs() + g_clock.offset);
}

void SendScore(uint8_t op, int32_t beat, int32_t points) {
    Writer w(proto::G_BEAT_SCORE);
    w.U8(op);
    w.U8(g_part.kind);
    w.I32(beat);
    w.I32(points);
    net::Net().Send(proto::CH_RELIABLE, w);
}

bool Eligible(const CVector& at, float range) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || Field<float>(me, kHealth) <= 0.0f || OnOwnMission() || !hostOnMission || !hostOnMission()) return false;
    CVector p = Pos(me);
    return std::hypot(p.x - at.x, p.y - at.y) < range;  // flat: the dance's spot has z -100 (the ground there)
}

void StartDance(const CVector& at, float heading, int16_t track, const float* cams) {
    if (!Eligible(at, 40.0f)) return;
    float a = heading * 0.0174533f + SideAngle();
    CVector right{std::cos(a) * 1.8f, std::sin(a) * 1.8f, 0.0f};
    g_part = {};
    g_part.kind = KIND_DANCE, g_part.stage = 1, g_part.track = track, g_part.heading = heading;
    g_part.at = {at.x + right.x, at.y + right.y, at.z};  // beside the host, out of its CLEAR_AREA
    g_part.since = NowMs();
    for (int i = 0; i < kDanceCamFloats; ++i)  // the host's cameras moved over to our spot: the x and y arrays
        g_part.cams[i] = cams[i] + (i / 5 % 3 == 0 ? right.x : i / 5 % 3 == 1 ? right.y : 0.0f);
    void* me = FindPlayerPed(-1);
    if (VehicleOf(me)) {  // out where it is (the spot's z is -100, the ground the dance finds)
        CVector p = Pos(me);
        Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    }
    Cmd(0x08A9).I(kDanceScript).Run();  // STREAM_SCRIPT
    LOGI("Dance: ours beside the host's");
}

// ---- the lowrider contest ("Cesar Vialpando", a host's SWEET6): our car bounces beside the host's under BDISPLY's arrows,
// judged here by LOWGAME's rules (the PC's partner side), its points into the host's score
// The input: the right stick past 64 in eight directions as LOWGAME reads it (our touch screen moves it): 13 up, 11
// up-right, 15 up-left, 10 right, 9 left, 16 down-right, 12 down-left, 14 down
int Direction(int x, int y) {
    if (x * x + y * y <= 64 * 64) return 0;
    float a = std::atan2((float)x, (float)-y) * 57.29578f;  // 0 up, positive to the right
    float m = std::fabs(a);
    if (m < 15.0f) return 13;
    if (m < 75.0f) return a > 0 ? 11 : 15;
    if (m < 105.0f) return a > 0 ? 10 : 9;
    if (m < 165.0f) return a > 0 ? 16 : 12;
    return 14;
}
// LOWGAME's grade of a beat: t ms from it, key the beat's, dir the stick's; -1 not yet. 0 perfect, 1 good, 2 bad, 3 too
// late or missed, 4 too early, 5 the wrong way
int Grade(int t, int key, int dir) {
    if (!dir) return t < -200 ? 3 : -1;
    if (dir != key) return 5;
    int a = std::abs(t);
    return a < 35 ? 0 : a < 50 ? 1 : a < 100 ? 2 : t < 0 ? 3 : 4;
}

void GirlAnim(const char* name, bool loop) {  // TASK_PLAY_ANIM_NON_INTERRUPTABLE, a move held on its last frame
    Cmd(0x0812).I(g_part.girl).S(name).S("LOWRIDER").F(4.0f).I(loop).I(0).I(0).I(loop ? 0 : 1).I(-1).Run();
}
void GirlPlay(const char* once, const char* loop) {  // a move (if any), then the loop
    GirlAnim(once ? once : loop, !once);
    g_part.once = once, g_part.loop = loop, g_part.onceMs = NowMs();
}
float GirlProgress() {  // of her move, 1 once it is over (the task starts its animation a frame or two after it is given)
    if (!g_part.once) return 1.0f;
    float t = NowMs() - g_part.onceMs < 250 ? 0.0f : 1.0f;
    if (Cmd(0x0611).I(g_part.girl).S(g_part.once).Run()) Cmd(0x0613).I(g_part.girl).S(g_part.once).Out(&t).Run();  // IS_CHAR_PLAYING_ANIM
    return t;
}
void LoadNow(int model) {  // behind the host's black screen
    Cmd(0x0247).I(model).Run();  // REQUEST_MODEL
    Cmd(0x038B).Run();           // LOAD_ALL_MODELS_NOW
}
void SpawnGirl() {
    if (!Cmd(0x0248).I(kGirlModel).Run()) LoadNow(kGirlModel);  // HAS_MODEL_LOADED
    int girl = -1;
    Cmd(0x009A).I(24).I(kGirlModel).F(g_part.at.x).F(g_part.at.y).F(g_part.at.z + 2.0f).Out(&girl).Run();  // CREATE_CHAR
    if (girl < 0) return;
    g_part.girl = girl;
    Cmd(0x0430).I(girl).I(g_part.car).I(0).Run();                  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    if (!Cmd(0x0137).I(g_part.car).I(kLoanerModel).Run()) return;  // IS_CAR_MODEL: on a Savanna's door, as Cesar's in CJ's
    Cmd(0x0792).I(girl).Run();                                     // CLEAR_CHAR_TASKS_IMMEDIATELY
    Cmd(0x0464).I(girl).I(g_part.car).F(0.62f).F(0.31f).F(-0.167f).I(0).F(0.0f).I(0).Run();  // ATTACH_CHAR_TO_CAR
    g_part.girlOnCar = true;
    if (!Cmd(0x04EE).S("LOWRIDER").Run()) Cmd(0x04ED).S("LOWRIDER").Run(), g_part.ifp = true;  // REQUEST_ANIMATION
}
// her mood rises a level for six good beats and falls one for two bad ones (from the second up), she bounces at each new
// move of ours and slips back to the first after a missed beat
void MoveGirl(int move) {
    int& level = g_part.level;
    if (!g_part.girlOnCar || !GetPed(g_part.girl) || !Cmd(0x04EE).S("LOWRIDER").Run()) return;  // HAS_ANIMATION_LOADED
    static const char* const kLoop[] = {"LRGIRL_L0_LOOP", "LRGIRL_L1_LOOP", "LRGIRL_L2_LOOP",
                                        "LRGIRL_L3_LOOP", "LRGIRL_L4_LOOP", "LRGIRL_L5_LOOP"};
    static const char* const kUp[] = {"LRGIRL_L0_TO_L1", "LRGIRL_L1_TO_L2", "LRGIRL_L2_TO_L3", "LRGIRL_L3_TO_L4", "LRGIRL_L4_TO_L5"};
    static const char* const kBounce[] = {"LRGIRL_L0_BNCE", "LRGIRL_L1_BNCE", "LRGIRL_L2_BNCE",
                                          "LRGIRL_L3_BNCE", "LRGIRL_L4_BNCE", "LRGIRL_L5_BNCE"};
    if (g_part.shown == -1 && !g_part.loop) GirlPlay(nullptr, "LRGIRL_IDLELOOP");
    if (level == -1 && move) level = 0;
    if (level == 0 && g_part.cheers > 5) level = 1, g_part.cheers = 0;
    if (level == 1 && g_part.cheers > 5) level = 2, g_part.cheers = g_part.boos = 0;
    for (int n = 2; n <= 4; ++n)
        if (level == n) {
            if (g_part.cheers > 5) level = n + 1, g_part.cheers = g_part.boos = 0;
            if (g_part.boos > 1) level = n - 1, g_part.boos = 0;
        }
    if (level == 5 && g_part.boos > 1) level = 4, g_part.cheers = g_part.boos = 0;
    if (level != g_part.shown) {
        int from = g_part.shown;
        if (from == -1 && level == 0) GirlPlay("LRGIRL_IDLE_TO_L0", kLoop[0]);
        else if (from >= 0 && level == from + 1) GirlPlay(kUp[from], kLoop[level]);
        else if (from > 1 && level == 1) GirlPlay("LRGIRL_L345_TO_L1", kLoop[1]);
        else if (from == 1 && level == 0) GirlPlay("LRGIRL_L12_TO_L0", kLoop[0]);
        g_part.shown = level;
    }
    if (move && move != g_part.lastMove) {  // a new move: a bounce, unless she is still in the most of a change of level
        g_part.lastMove = move;
        if (level >= 0 && (!g_part.once || strstr(g_part.once, "_BNCE") || GirlProgress() >= 0.9f))
            GirlPlay(kBounce[level], g_part.loop ? g_part.loop : kLoop[level]);
    }
    if (g_part.slip) {
        g_part.slip = false;
        if (!move && level > 0) {
            if (!Cmd(0x0611).I(g_part.girl).S("LRGIRL_BDBNCE").Run()) GirlPlay("LRGIRL_BDBNCE", kLoop[1]);
            level = g_part.shown = 1;
        }
    }
    if (g_part.once && GirlProgress() >= 0.99f) {
        g_part.once = nullptr;
        GirlAnim(g_part.loop, true);
    }
}

// SWEET6's cameras on our car (at that meet only): the opening shot, then round the five every 5 s or on the camera button
CVector Plus(const CVector& a, const CVector& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
void PlaceCamera() {
    CVector src = Plus(g_part.cam < 0 ? kOpenCam : kMeetCams[g_part.cam], g_part.camShift), look = Plus(kOpenLook, g_part.camShift);
    if (void* v = g_part.cam >= 0 ? GetVehicle(g_part.car) : nullptr) look = Pos(v);
    Cmd(0x015F).F(src.x).F(src.y).F(src.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
    Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();                 // POINT_CAMERA_AT_POINT, a jump cut
}
void StartCamera() {
    CVector d{g_part.hostCar.x - kMeetCar.x, g_part.hostCar.y - kMeetCar.y, g_part.hostCar.z - kMeetCar.z};
    if (d.x * d.x + d.y * d.y + d.z * d.z > 30.0f * 30.0f) return;  // another place: our own camera
    g_part.camShift = {g_part.at.x - g_part.hostCar.x, g_part.at.y - g_part.hostCar.y, g_part.at.z - g_part.hostCar.z};
    g_part.cam = -1, g_part.camMs = NowMs();
    Cmd(0x0826).I(0).Run();  // DISPLAY_HUD: off, as the host's
    Cmd(0x0581).I(0).Run();  // DISPLAY_RADAR
    PlaceCamera();
}
void TurnCamera() {
    if (g_part.cam == -2) return;
    bool button = Cmd(0x00E1).I(0).I(13).Run();  // IS_BUTTON_PRESSED: the camera button
    if ((button && !g_part.camButton) || NowMs() - g_part.camMs > 5000) {
        g_part.cam = (g_part.cam + 1) % 5, g_part.camMs = NowMs();
        PlaceCamera();
    }
    g_part.camButton = button;
}

void FinishLowrider() {
    Var(kBeatStop) = 1;  // BDISPLY takes its arrows away and ends
    int32_t status = 0;
    Cmd(0x0953).Out(&status).Run();       // GET_BEAT_TRACK_STATUS
    if (status == 3) Cmd(0x0955).Run();  // STOP_BEAT_TRACK
    Cmd(0x0221).I(0).I(0).Run();         // APPLY_BRAKES_TO_PLAYERS_CAR off
    Cmd(0x09EE).I(0).Run();              // FORCE_BIG_MESSAGE_AND_COUNTER off
    if (g_part.cam != -2) {
        Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
        Cmd(0x0373).Run();  // SET_CAMERA_BEHIND_PLAYER
        Cmd(0x0826).I(1).Run();  // DISPLAY_HUD
        Cmd(0x0581).I(1).Run();  // DISPLAY_RADAR
    }
    if (g_part.girl >= 0 && GetPed(g_part.girl)) Cmd(0x009B).I(g_part.girl).Run();  // DELETE_CHAR
    if (g_part.ifp) Cmd(0x04EF).S("LOWRIDER").Run();                            // REMOVE_ANIMATION
    if (GetVehicle(g_part.car)) {
        Cmd(0x020A).I(g_part.car).I(1).Run();  // LOCK_CAR_DOORS: unlocked
        if (g_part.loaner) Cmd(0x01C3).I(g_part.car).Run();  // MARK_CAR_AS_NO_LONGER_NEEDED
    }
    SendScore(SCORE_DONE, 0, 0);
    LOGI("Lowrider contest: our part is over");
    g_part = {};
    g_clock = {};
}

void StartLowrider(int16_t track, const CVector& hostCar, float heading) {
    void* me = FindPlayerPed(-1);
    if (!Eligible(hostCar, 60.0f)) return;
    float a = heading + SideAngle();
    CVector at{hostCar.x + std::cos(a) * 4.5f, hostCar.y + std::sin(a) * 4.5f, hostCar.z};  // beside the host's car, the same way
    int car = -1;
    bool loaner = false;
    void* v = VehicleOf(me);
    if (v && Field<void*>(v, kDriver) == me && Cmd(0x0803).I(GetVehicleRef(v)).Run()) car = GetVehicleRef(v);  // DOES_CAR_HAVE_HYDRAULICS
    if (car < 0) {
        if (!Cmd(0x0248).I(kLoanerModel).Run()) LoadNow(kLoanerModel);
        Cmd(0x00A5).I(kLoanerModel).F(at.x).F(at.y).F(at.z).Out(&car).Run();  // CREATE_CAR
        if (car < 0) return;
        loaner = true;
        Cmd(0x06E9).I(kHydraulics).Run();  // REQUEST_VEHICLE_MOD
        if (!Cmd(0x06EA).I(kHydraulics).Run()) Cmd(0x038B).Run();  // HAS_VEHICLE_MOD_LOADED, LOAD_ALL_MODELS_NOW
        int32_t mod = -1;
        Cmd(0x06E7).I(car).I(kHydraulics).Out(&mod).Run();  // ADD_VEHICLE_MOD
    }
    int h = GetPedRef(me);
    if (VehicleOf(me) != GetVehicle(car)) {
        if (VehicleOf(me)) {
            CVector p = Pos(me);
            Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        }
        Cmd(0x036A).I(h).I(car).Run();  // WARP_CHAR_INTO_CAR
    }
    Cmd(0x00AB).I(car).F(at.x).F(at.y).F(at.z).Run();  // SET_CAR_COORDINATES
    Cmd(0x0175).I(car).F(heading * 57.29578f).Run();    // SET_CAR_HEADING
    Cmd(0x020A).I(car).I(4).Run();                      // LOCK_CAR_DOORS: locked in
    Cmd(0x0221).I(0).I(1).Run();                        // APPLY_BRAKES_TO_PLAYERS_CAR
    Cmd(0x09EE).I(1).Run();                             // FORCE_BIG_MESSAGE_AND_COUNTER
    Cmd(0x0952).I(track).Run();                         // PRELOAD_BEAT_TRACK
    g_part = {};
    g_clock = {};
    g_part.kind = KIND_LOWRIDER, g_part.stage = 1, g_part.track = track, g_part.at = at, g_part.heading = heading;
    g_part.car = car, g_part.loaner = loaner, g_part.since = NowMs(), g_part.hostCar = hostCar;
    SpawnGirl();
    LOGI("Lowrider contest: our car beside the host's (%s, %s)", loaner ? "a loaner" : "our own",
         g_part.girlOnCar ? "a girl on its door" : g_part.girl >= 0 ? "a girl beside us" : "no girl");
}

// LOWGAME's word on every four beats, given ahead of the next one's points: four perfect ones are a combo (ten times the
// points once one runs), more good than bad keep it going, else it ends
void Combo() {
    if (g_part.judged < 4) return;
    const char* text;
    if (g_part.perfect == 4) {
        text = g_part.combo >= 1 ? "DNC_002" : "DNC_004";
        g_part.combo = g_part.combo >= 1 ? 2 : 1;
    } else if (g_part.good > g_part.bad || g_part.combo == 2) {
        text = "DNC_004";
        g_part.combo = 1;
    } else {
        text = "DNC_003";
        g_part.combo = 0;
    }
    Cmd(0x00BA).S(text).I(50000).I(7).Run();  // PRINT_BIG: up till the next word
    g_part.judged = g_part.perfect = g_part.good = g_part.bad = 0;
}

void JudgeBeat(int dir) {
    int32_t t = 0, key = 0, n = 0;
    Cmd(0x07B1).I(0).Out(&t).Out(&key).Out(&n).Run();  // GET_BEAT_PROXIMITY: the nearest beat
    if (n == g_part.lastBeat) return;
    int grade = Grade(t, key, dir);
    if (grade < 0) return;
    g_part.lastBeat = n;
    Combo();
    int points = (grade == 0 ? 50 : grade == 1 ? 20 : grade == 2 ? 10 : 0) * (g_part.combo == 2 ? 10 : 1);
    ++g_part.judged;
    if (grade == 0) ++g_part.perfect;
    else if (grade <= 2) ++g_part.good;  // LOWGAME counts a bad hit with the good ones
    else ++g_part.bad;
    if (grade <= 1) ++g_part.cheers;
    else ++g_part.boos;
    g_part.slip = grade >= 3;
    Var(kLowHit) = grade == 0 ? 3 : grade == 1 ? 2 : 1;  // BDISPLY's flash of the ring
    Cmd(0x015B).I(0).I(200).I(grade == 0 ? 255 : grade == 1 ? 200 : grade == 2 ? 110 : 50).Run();  // SHAKE_PAD
    SendScore(SCORE_POINTS, n, points);
}

void PlayLowrider() {
    int32_t t = 0, key = 0, n = 0;
    Cmd(0x07B1).I(-1).Out(&t).Out(&key).Out(&n).Run();  // GET_BEAT_PROXIMITY: the last beat
    if (key == 33) return FinishLowrider();             // the song's end
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    Cmd(0x0494).I(0).Out(&lx).Out(&ly).Out(&rx).Out(&ry).Run();  // GET_POSITION_OF_ANALOGUE_STICKS
    int dir = Direction(rx, ry);
    JudgeBeat(dir);
    MoveGirl(dir);
    TurnCamera();
}

void UpdateLowrider() {
    bool hostOn = hostOnMission && hostOnMission();
    if (!hostOn || !GetVehicle(g_part.car)) return FinishLowrider();
    if (g_part.stage == 1) {
        MoveGirl(0);
        int32_t status = 0;
        Cmd(0x0953).Out(&status).Run();  // GET_BEAT_TRACK_STATUS: 2 loaded
        if (!g_part.play || status != 2) {
            if (NowMs() - g_part.since > 30000) FinishLowrider();
            return;
        }
        Cmd(0x0954).Run();  // PLAY_BEAT_TRACK
        Var(kBeatShown) = 0;
        Var(kBeatStop) = 0;
        Cmd(0x004F).I((int32_t)kBdisply).End().Run();  // START_NEW_SCRIPT BDISPLY: the arrows
        SendScore(SCORE_JOIN, 0, 0);
        g_part.stage = 2;
        StartCamera();
        return;
    }
    PlayLowrider();
}

void* DanceThread() {
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0))
        if (Named(s, "dance")) return s;
    return nullptr;
}

void UpdatePartner() {
    if (g_part.kind == KIND_LOWRIDER) return UpdateLowrider();
    if (g_part.kind != KIND_DANCE) return;
    bool hostOn = hostOnMission && hostOnMission();
    if (g_part.stage == 1) {
        if (!Cmd(0x08AB).I(kDanceScript).Run()) {  // HAS_STREAMED_SCRIPT_LOADED
            if (NowMs() - g_part.since > 10000 || !hostOn) g_part = {};
            return;
        }
        memcpy(&Var(kDanceCams), g_part.cams, sizeof g_part.cams);  // no mission of ours set them
        Var(kDanceQuit) = 0;
        Cmd(0x0913).I(kDanceScript).F(g_part.at.x).F(g_part.at.y).F(-100.0f).F(g_part.heading).I(g_part.track).I(-1).End().Run();
        SendScore(SCORE_JOIN, 0, 0);
        g_part.stage = 2, g_part.since = NowMs();
        return;
    }
    if (DanceThread()) {
        g_part.sawThread = true;
        if (!hostOn) Var(kDanceQuit) = 1;  // the host's mission is over: ours ends cleanly
        if (Var(kDanceScore) != g_part.sent) g_part.sent = Var(kDanceScore), SendScore(SCORE_POINTS, 0, g_part.sent);
        return;
    }
    if (!g_part.sawThread && NowMs() - g_part.since < 5000) return;
    SendScore(SCORE_DONE, 0, 0);
    Cmd(0x090F).I(kDanceScript).Run();  // MARK_STREAMED_SCRIPT_AS_NO_LONGER_NEEDED
    LOGI("Dance: ours is over");
    g_part = {};
}

void HandleBeat(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    auto& s = net::Net();
    if (from != s.HostId() || s.IsHost() || !g_space || !FindPlayerPed || !FindPlayerPed(-1)) return;
    if (op == BEAT_PRELOAD) {
        int16_t track = r.I16();
        uint8_t kind = r.U8();
        Vec3 at = r.Vec();
        float heading = r.F32();
        if (r.Ok() && kind == KIND_LOWRIDER && track >= 0 && track < 14 && std::isfinite(heading) && std::isfinite(at.x + at.y + at.z) &&
            !g_part.kind && GetVehicleRef && GetVehicle)
            StartLowrider(track, {at.x, at.y, at.z}, heading);
    } else if (op == BEAT_PLAY) {
        if (g_part.kind == KIND_LOWRIDER) g_part.play = true;
    } else if (op == BEAT_TIME) {
        int32_t t = r.I32();
        if (r.Ok() && g_part.kind == KIND_LOWRIDER && t >= 0) HearBeatTime(t);
    } else if (op == BEAT_STOP) {
        if (g_part.kind == KIND_LOWRIDER) FinishLowrider();
    } else if (op == BEAT_DANCE) {
        uint8_t index = r.U8();
        Vec3 at = r.Vec();
        float heading = r.F32();
        int16_t track = r.I16();
        float cams[kDanceCamFloats];
        bool finite = std::isfinite(heading) && std::isfinite(at.x) && std::isfinite(at.y);
        for (float& c : cams) c = r.F32(), finite = finite && std::isfinite(c);
        if (r.Ok() && finite && index == kDanceScript && track >= 0 && track < 14 && !g_part.kind)
            StartDance({at.x, at.y, at.z}, heading, track, cams);
    }
}

std::string NameOf(void* s) { return std::string((const char*)s + 0x10, strnlen((const char*)s + 0x10, 8)); }

}  // namespace

void Install() {
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    g_missionFlag = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    g_audio = (void*)game::Addr("AEAudioHardware");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    GetVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    TrackPlayTime = game::Fn<int32_t (*)(void*)>("_ZN16CAEAudioHardware16GetTrackPlayTimeEv");
    if (!g_space || !g_active || !FindPlayerPed || !GetPedRef) {
        LOGW("Minigames for two: the game's scripts were not found, they stay each player's own");
        return;
    }
    if (!game::Hook("_ZN15CAEStreamThread16GetTrackPlayTimeEv", (void*)HookPlayTime, (void**)&o_playTime))
        LOGW("Minigames: the host's beat clock is not taken, our arrows run on our own track");
    net::Net().SetHandler(proto::G_BEAT, HandleBeat);
    net::Net().SetHandler(proto::G_BEAT_SCORE, HandleScore);
}

void Update() {
    auto& s = net::Net();
    if (!g_space || !s.Online() || !FindPlayerPed(-1)) return;
    if (s.IsHost()) {
        if (g_host.holdUntil && (g_host.done || NowMs() > g_host.holdUntil)) ReleaseHold();
        if (g_host.kind && !g_host.holdUntil && !(replicating && replicating())) g_host = {};
        if (g_host.kind == KIND_LOWRIDER && s.Peers().size() > 1) SendBeatTime();
    } else {
        UpdatePartner();
    }
}

// The world goes: the dance, the lowrider meet and their clocks with it (the PC's OnGameStarted)
void OnWorldGone() { g_host = {}, g_part = {}, g_clock = {}; }

void Clear() {
    if (g_part.kind == KIND_LOWRIDER && FindPlayerPed && FindPlayerPed(-1)) FinishLowrider();  // our camera, HUD and car back
    g_host = {}, g_part = {}, g_clock = {};
}

void OnPeerLeave(uint8_t id) {
    auto& s = net::Net();
    if (id == s.HostId() && !s.IsHost()) {  // the host gone: our dance plays to its end alone; our contest ends here
        if (g_part.kind == KIND_LOWRIDER && FindPlayerPed && FindPlayerPed(-1)) FinishLowrider();
        g_part = {}, g_clock = {};
        return;
    }
    g_host.took.erase(id);
    g_host.joined = !g_host.took.empty();
    if (!g_host.joined) ReleaseHold();
}

void AfterCommand(void* script, uint16_t op, const uint8_t* ip) {
    if (op != 0x0952 && op != 0x0954 && op != 0x0955 && op != 0x0913 && op != 0x0004 && op != 0x08C0) return;
    auto& s = net::Net();
    if (!g_space || !script || !ip || !s.Online() || !s.IsHost()) return;
    bool story = Field<uint8_t>(script, kIsMission) && replicating && replicating();
    if (op == 0x0952 && story && Named(script, "sweet6")) {  // PRELOAD_BEAT_TRACK of Cesar's meet: the contest
        void* me = FindPlayerPed(-1);
        void* v = VehicleOf(me);
        int32_t track = 0;
        if (!v || !game::ArgValue(script, ip, track)) return;
        g_host = {};
        g_host.kind = KIND_LOWRIDER;
        CVector at = Pos(v);
        auto* m = Field<uint8_t*>(v, kMatrix);
        float heading = m ? std::atan2(-*(float*)(m + 0x10), *(float*)(m + 0x14)) : 0.0f;  // its forward at 0x10
        SendBeat(BEAT_PRELOAD, [&](Writer& w) { w.I16((int16_t)track), w.U8(KIND_LOWRIDER), w.Vec({at.x, at.y, at.z}), w.F32(heading); });
        LOGI("Lowrider contest (track %d): the partners may join", track);
        return;
    }
    if (op == 0x0954 && story && g_host.kind == KIND_LOWRIDER) return SendBeat(BEAT_PLAY);  // PLAY_BEAT_TRACK
    if (op == 0x0955 && g_host.kind == KIND_LOWRIDER) return SendBeat(BEAT_STOP);  // STOP_BEAT_TRACK, LOWGAME's at the song's end
    int32_t index = -1;
    if (op == 0x0913 && story && game::ArgValue(script, ip, index) && index == kDanceScript) {  // START_NEW_STREAMED_SCRIPT
        // the new thread heads the active list, "noname" (CRunningScript::Init) till its SCRIPT_NAME 'DANCE' runs
        void* dance = *g_active;
        if (!dance || (!Named(dance, "noname") && !Named(dance, "dance"))) return;
        const int32_t* loc = &Field<int32_t>(dance, kLocals);  // 0@..5@: x, y, z, heading, the track, the opponent
        if (loc[5] != -1) return;                              // a dance against a club's dancer: the host's own
        float x, y, z, heading;
        memcpy(&x, &loc[0], 4), memcpy(&y, &loc[1], 4), memcpy(&z, &loc[2], 4), memcpy(&heading, &loc[3], 4);
        g_host = {};
        g_host.kind = KIND_DANCE;
        int16_t track = (int16_t)loc[4];
        SendBeat(BEAT_DANCE, [&](Writer& w) {
            w.U8((uint8_t)kDanceScript), w.Vec({x, y, z}), w.F32(heading), w.I16(track);
            for (int i = 0; i < kDanceCamFloats; ++i) w.F32(Field<float>(g_space, (int)(kDanceCams + i * 4)));
        });
        LOGI("Dance (track %d): the partners may join", track);
        return;
    }
    // the minigame's end, held while the partners' last points are on their way: LOWGAME's SET_VAR_INT $4100 0, DANCE's
    // CLEAR_GLOBAL_VAR_BIT_CONST $26716 31 (the mission reads the score right after)
    if (!g_host.joined || g_host.done || g_host.holdUntil || ip[0] != 0x02) return;
    uint16_t var;
    memcpy(&var, ip + 1, 2);
    std::string name = NameOf(script);
    if (op == 0x0004 && g_host.kind == KIND_LOWRIDER && name == "lowgame" && var == kLowRunning && Var(kLowRunning) == 0) {
        Var(kLowRunning) = 1;
        g_host.holdUntil = NowMs() + 3000;
    } else if (op == 0x08C0 && g_host.kind == KIND_DANCE && name == "dance" && var == kDanceFlags) {
        Var(kDanceFlags) |= (int32_t)0x80000000;
        g_host.holdUntil = NowMs() + 3000;
    }
    if (g_host.holdUntil) LOGI("Minigame %u: its end waits for the partners' last points", g_host.kind);
}

bool HostRuns() { return g_host.kind != 0; }

bool OwnDance() { return g_part.kind == KIND_DANCE && g_part.stage == 2; }

bool PartnerJudges(void* script) { return g_host.kind == KIND_LOWRIDER && g_host.joined && Named(script, "lowgame"); }

}  // namespace coop::minigames
