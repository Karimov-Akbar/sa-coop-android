#include "features/pool/Pool.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <strings.h>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Quat.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"

namespace coop::pool {

std::function<void()> onStart;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;
using proto::WireQuat;
namespace anim = game::anim;

enum : uint8_t {
    OP_START = 1, OP_END = 2, OP_FAIL = 3, OP_VIEW = 4, OP_OBJECTS = 5, OP_INPUT = 6, OP_RESULT = 7, OP_TABLE = 8, OP_STAKE = 9,
    OP_BUSY = 10
};
// the PC's pad buttons (CPad's order, the first 20 values of its state) POOL2 reads of the second pad (180@, whose turn)
constexpr int kSelect = 13, kTriangle = 15, kCross = 16;
constexpr uint64_t kExpectMs = 70000, kQuietMs = 10000, kGlideMs = 60, kTableQuietMs = 3000, kTapMs = 250;
constexpr int kMatrix = 0x18, kClump = 0x20, kEntityFlags = 0x28, kModel = 0x32, kArea = 0x4B, kMoveSpeed = 0x68, kPedType = 0x720,
              kLocals = 0x6C, kModelInfos = 20000;
constexpr uint32_t kVisible = 0x80;  // CEntity's flags: bIsVisible
constexpr uint32_t kSystem = 0xFFC8C8C8;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetObject)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void (*WorldRemove)(void*) = nullptr;
void (*WorldAdd)(void*) = nullptr;
void (*UpdateRwMatrix)(void*) = nullptr;
void (*UpdateRwFrame)(void*) = nullptr;
float (*FindGroundZ)(float, float, float, bool*, void**) = nullptr;
void (*DropHeld)(void*, uint8_t) = nullptr;  // CPed::DropEntityThatThisPedIsHolding
void* const* g_active = nullptr;              // CTheScripts::pActiveScripts
const int32_t* g_currArea = nullptr;          // CGame::currArea
void** g_modelInfos = nullptr;

CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : CVector{};
}
float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
CVector Lerp(const CVector& a, const CVector& b, float k) { return {a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k, a.z + (b.z - a.z) * k}; }
bool Visible(void* e) { return (Field<uint32_t>(e, kEntityFlags) & kVisible) != 0; }
std::string Name(uint8_t id) { return net::Net().PeerName(id); }
void* Thread(const char* name) {
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0))
        if (!strncasecmp((const char*)s + 0x10, name, 8)) return s;
    return nullptr;
}
bool OwnPool2() { return Thread("pool2") != nullptr; }  // a game of our own at a table here
bool TableModel(int model) { return model == 2964 || model == 3094; }  // k_pooltablesm, k_pooltableb
bool ObjectModel(int model) {
    return model >= 300 && model < kModelInfos && !(model >= 400 && model <= 611) && g_modelInfos && g_modelInfos[model];
}

void Send(uint8_t op, uint8_t to, uint8_t value = 0) {
    Writer w(proto::G_POOL);
    w.U8(op), w.U8(to), w.U8(value);
    net::Net().Send(proto::CH_RELIABLE, w);
}
void SendStake(uint8_t to, int32_t stake) {
    Writer w(proto::G_POOL);
    w.U8(OP_STAKE), w.U8(to), w.I32(stake);
    net::Net().Send(proto::CH_RELIABLE, w);
}
int32_t Money() {
    int32_t m = 0;
    Cmd(0x010B).I(0).Out(&m).Run();  // STORE_SCORE
    return m;
}
// the loser of a game for two gives the stake to the winner: each game pays or takes its own player's share
void Settle(int32_t stake, bool won) {
    if (stake <= 0) return;
    Cmd(0x0109).I(0).I(won ? stake : -stake).Run();  // ADD_SCORE
    chat::Add(Format(won ? TR("Выигрыш: $%d.", "You win $%d.") : TR("Проигрыш: $%d.", "You lose $%d."), stake), kSystem);
    LOGI("Pool for two: %s $%d", won ? "won" : "lost", stake);
}

// As the PC's copies of the owner's objects: out of the world, the matrix, back in (moved with no new place in the world's
// lists, the PC's balls were never seen)
void Place(void* o, const CVector& at, const WireQuat& q) {
    auto* m = Field<uint8_t*>(o, kMatrix);
    if (!m) return;
    WorldRemove(o);
    vehicles::Axes a = vehicles::ToAxes(q);
    *(CVector*)m = a.right, *(CVector*)(m + 0x10) = a.forward, *(CVector*)(m + 0x20) = a.up;
    *(CVector*)(m + 0x30) = at;
    UpdateRwMatrix(o);
    UpdateRwFrame(o);
    WorldAdd(o);
}

// ---- input from the touch screen (Android's UI thread), taken by the game's
struct Input {
    std::mutex mutex;
    float dx = 0, dy = 0;  // the drag since the game last took it, in pixels
    int dragFinger = -1;
    float lastX = 0, lastY = 0;
    int buttonFinger = -1, button = -1;  // the button a finger holds
    uint64_t tapUntil[20] = {};          // a button let go is held this long yet: a press of one frame could be missed there
} g_in;
std::atomic<bool> g_atTable{false}, g_ourTurn{false};

enum : int { B_STRIKE = 0, B_VIEW = 1, B_LEAVE = 2, B_COUNT = 3 };
constexpr int kButtonPad[B_COUNT] = {kCross, kSelect, kTriangle};
void ButtonRect(int b, float& x0, float& y0, float& x1, float& y1) {
    float W = ui::ScreenW(), H = ui::ScreenH();
    x0 = W * 0.84f, x1 = W * 0.98f;
    y0 = H * (0.52f + b * 0.14f), y1 = y0 + H * 0.11f;
}
int ButtonAt(float x, float y) {
    for (int b = 0; b < B_COUNT; ++b) {
        float x0, y0, x1, y1;
        ButtonRect(b, x0, y0, x1, y1);
        if (x >= x0 && x <= x1 && y >= y0 && y <= y1) return b;
    }
    return -1;
}

// ---- the second player: the table is the owner's
// The aim comes back from the owner's game a round trip and a view (50 ms) later, and the camera glided after it: the
// drag turned nothing for a quarter of a second, then too far (25.11). Our own drag turns at once what POOL2 hangs on the
// cue ball (its camera behind it, the aiming cue, the line's small balls, our player) until the owner's views have it.
constexpr uint16_t kCueBall = 3003;   // k_poolballcue: POOL2 sets it to the aim's heading; the line's balls are it at 0.3
constexpr uint16_t kAimingCue = 3004; // k_poolq2: the cue POOL2 lays at the cue ball while aiming (238@)
constexpr float kMouseTurn = -0.4f;   // degrees a mouse unit: the PC's POOL2 turns by its mouse's x * -0.4
// the phone's own POOL2 turns by a frame's touch delta * 0.33 * -0.4: a pixel is 0.33 of the PC's mouse units
constexpr float kTouchMouse = 0.33f;
constexpr float kDeg = 0.0174533f;

struct Mirror {
    int handle = -1;
    uint16_t model = 0;
    CVector from{}, to{};  // a view moves it from where it was shown to where it is there, in kGlideMs
    WireQuat qFrom, qTo;
    uint64_t ms = 0;
    float scale = 1.0f;
    float lead = 0.0f;  // our drag's turn it was last placed with (degrees)
};
bool AimMirror(const Mirror& m) { return (m.model == kCueBall && m.scale < 0.9f) || m.model == kAimingCue; }
struct Joined {
    uint8_t from = 0xFF;
    uint64_t viewMs = 0;
    CVector src{}, front{};  // the owner's camera
    bool camOn = false;
    CVector shownSrc{}, shownFront{};
    uint64_t shownMs = 0;
    CVector at{}, start{};  // the opponent's place now and at our first view
    float heading = 0.0f;    // radians
    float shownHeading = 1000.0f;
    int block = -1;
    uint32_t key = 0;
    float time = 0.0f, speed = 1.0f;
    uint16_t flags = 0;
    bool placed = false;
    void* applied = nullptr;  // the animation our player plays of the opponent's
    int cueBlock = -1;
    uint32_t cueKey = 0;
    float cueTime = 0.0f;
    uint16_t cueFlags = 0;
    int cueSlot = -1;  // the opponent's cue: in our player's hand
    void* cueApplied = nullptr;
    std::map<uint8_t, Mirror> mirrors;  // the owner's objects by their cleanup slot
    std::vector<int> hidden;            // our bar's own opponent at the table (ped handles)
    uint64_t hideMs = 0;
    int32_t stake = 0;
    int told = -1;
    int blends = 0;  // the opponent's animation put on our player anew this second (it should stay on)
    uint64_t blendsMs = 0;
    CVector ball{};          // the cue ball there
    uint64_t ballMs = 0;     // its place came then
    bool ballStill = false;  // it lies
    // the aiming cue shown at it: POOL2 lays it there while the aim is taken and deletes it for the shot (CROSS), when the
    // drag pulls the cue and the aim stands
    bool aiming = false;
    std::deque<std::pair<uint64_t, float>> sent;  // our aim's mouse units by when they went
} g_join;

CVector Turned(const CVector& v, float deg) {  // about the vertical
    float c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    return {v.x * c - v.y * s, v.x * s + v.y * c, v.z};
}
CVector AroundBall(const CVector& p, float deg) {
    CVector d = Turned({p.x - g_join.ball.x, p.y - g_join.ball.y, p.z - g_join.ball.z}, deg);
    return {g_join.ball.x + d.x, g_join.ball.y + d.y, g_join.ball.z + d.z};
}
WireQuat TurnedQuat(const WireQuat& q, float deg) {
    vehicles::Axes a = vehicles::ToAxes(q);
    return vehicles::FromAxes({Turned(a.right, deg), Turned(a.forward, deg), Turned(a.up, deg)});
}

// The turn of our drag the owner's views do not have yet (degrees): what we sent within a round trip and a view of the
// cue ball's last place there. Only while we aim: our turn, the ball lying, the cue not being pulled.
float Lead() {
    uint64_t now = NowMs();
    if (!g_ourTurn || !g_join.aiming || !g_join.ballStill || now - g_join.ballMs > 300) return 0.0f;
    // shortcut: a fixed view's wait (40 ms) over the round trip to the server, the owner's own trip not counted; an
    // echo of our input's number in the views would be exact, and needs the PC's side too
    uint64_t lag = std::clamp<uint64_t>((uint64_t)net::Net().Rtt() + 40, 40, 400);
    float units = 0.0f;
    for (const auto& [ms, mx] : g_join.sent)
        if (ms + lag > g_join.ballMs) units += mx;
    return std::clamp(units * kMouseTurn, -45.0f, 45.0f);
}

uint8_t g_expectFrom = 0xFF;
uint64_t g_expectUntil = 0;

void DeleteMirror(Mirror& m) {
    if (m.handle >= 0 && GetObject(m.handle)) Cmd(0x0108).I(m.handle).Run();  // DELETE_OBJECT
    m.handle = -1;
}
int CueMirror() {
    auto it = g_join.mirrors.find((uint8_t)g_join.cueSlot);
    return g_join.cueSlot >= 0 && it != g_join.mirrors.end() && it->second.handle >= 0 && GetObject(it->second.handle) ? it->second.handle : -1;
}

void StopCamera() {
    if (!g_join.camOn) return;
    g_join.camOn = false;
    Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    Cmd(0x0373).Run();  // SET_CAMERA_BEHIND_PLAYER
}

void JoinStart(uint8_t from) {
    // Only the game we said yes to, in its time: a start from anyone would freeze our player at that table
    if (from != g_expectFrom || NowMs() >= g_expectUntil) {
        Send(OP_BUSY, from, 1);
        LOGI("Pool for two at %s's table refused: not a game we wait for", Name(from).c_str());
        return;
    }
    g_expectFrom = 0xFF;
    void* me = FindPlayerPed(-1);
    if (OwnPool2() || !me) {  // a game of our own runs all the same: the owner plays the second player's shots itself
        Send(OP_BUSY, from);
        chat::Add(Format(TR("У вас своя партия: за столом игрока %s удары второго игрока делает он сам.",
                            "You play a game of your own: at %s's table they take the second player's shots."),
                         Name(from).c_str()),
                  kSystem);
        return;
    }
    g_join = {};
    g_join.from = from;
    g_join.viewMs = NowMs();
    if (onStart) onStart();  // played together now
    int h = GetPedRef(me);
    Cmd(0x01B4).I(0).I(0).Run();  // SET_PLAYER_CONTROL off: our input plays at the owner's table
    Cmd(0x0581).I(0).Run();       // DISPLAY_RADAR off, as at a table of our own
    Cmd(0x0826).I(0).Run();       // DISPLAY_HUD
    Cmd(0x04D7).I(h).I(1).Run();  // FREEZE_CHAR_POSITION: placed by the view
    Cmd(0x06AB).I(h).I(1).Run();  // HIDE_CHAR_WEAPON_FOR_SCRIPTED_CUTSCENE: the cue in hand, as POOL2 has it
    g_atTable = true;
    chat::Add(Format(TR("Партия вдвоём за столом игрока %s: вы играете вторым, удары по очереди.",
                        "A game for two at %s's table: you play second, turn by turn."),
                     Name(from).c_str()),
              kSystem);
    chat::Add(TR("Прицел: ведите пальцем влево и вправо. Удар: кнопка «Удар», потом потяните палец вниз и резко вверх.",
                 "Aim: drag a finger left and right. To strike: the button \"Strike\", then pull the finger down and flick it up."),
              kSystem);
    LOGI("Pool for two at %s's table", Name(from).c_str());
}

struct Leave {
    CVector at{};
    uint64_t untilMs = 0;
} g_leave;

struct Table {
    int handle = -1;  // our own table, standing as the other game's
    CVector pos{};
    WireQuat q;
    uint64_t ms = 0;
};
std::map<uint8_t, Table> g_tables;  // by the player whose game moved its table

// let go as POOL2 lets its own two go: on the floor at the table's 0,-1.8, and not before that floor is there
void LetGo(void* me) {
    void* table = nullptr;
    if (auto it = g_tables.find(g_join.from); it != g_tables.end() && it->second.handle >= 0) table = GetObject(it->second.handle);
    if (!table)
        for (int h : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE"))
            if (void* t = GetObject(h); t && TableModel(Field<uint16_t>(t, kModel)) && Dist(Pos(t), Pos(me)) < 3.0f) table = t;
    auto* m = table ? Field<uint8_t*>(table, kMatrix) : nullptr;
    if (m) {
        CVector p = *(CVector*)(m + 0x30), f = *(CVector*)(m + 0x10);
        g_leave.at = {p.x - f.x * 1.8f, p.y - f.y * 1.8f, p.z - f.z * 1.8f};
    } else {
        g_leave.at = Pos(me);
    }
    g_leave.untilMs = NowMs() + 5000;
}

void JoinEnd() {
    if (g_join.from == 0xFF) return;
    void* me = FindPlayerPed(-1);
    int cue = CueMirror();
    if (me && cue >= 0 && Cmd(0x0737).I(GetPedRef(me)).I(cue).Run()) Cmd(0x070B).I(GetPedRef(me)).I(0).Run();  // DROP_OBJECT
    for (auto& [slot, m] : g_join.mirrors) DeleteMirror(m);
    for (int h : g_join.hidden)
        if (void* p = GetPed(h)) Field<uint32_t>(p, kEntityFlags) |= kVisible;
    StopCamera();
    if (me) {
        void* clump = Field<void*>(me, kClump);
        for (void* a = anim::First(clump); a; a = anim::Next(a))
            if (anim::Hierarchy(a) == g_join.applied && anim::Delta(a) >= 0.0f) anim::FadeOut(a);
        LetGo(me);  // frozen until it stands on the floor
        Cmd(0x06AB).I(GetPedRef(me)).I(0).Run();  // HIDE_CHAR_WEAPON_FOR_SCRIPTED_CUTSCENE off
        Cmd(0x0792).I(GetPedRef(me)).Run();       // CLEAR_CHAR_TASKS_IMMEDIATELY: its own stance back
    }
    Cmd(0x01B4).I(0).I(1).Run();  // SET_PLAYER_CONTROL
    Cmd(0x0581).I(1).Run();       // DISPLAY_RADAR
    Cmd(0x0826).I(1).Run();       // DISPLAY_HUD
    LOGI("Pool for two at %s's table: over", Name(g_join.from).c_str());
    g_join = {};
    g_atTable = false, g_ourTurn = false;
}

void ReadView(Reader& r) {
    Vec3 s = r.Vec(), f = r.Vec();
    r.F32();  // the field of view: ours stays the game's
    Vec3 at = r.Vec();
    float heading = r.F32();
    int block = anim::BlockByKey(r.U32());  // by names: each game's indices are its own
    uint32_t key = r.U32();
    float time = r.F32(), speed = r.F32();
    uint16_t flags = r.U16();
    uint8_t turn = r.U8();
    r.I8();  // the opponent's area: a script's person keeps the street's
    int cueBlock = anim::BlockByKey(r.U32());
    uint32_t cueKey = r.U32();
    float cueTime = r.F32();
    uint16_t cueFlags = r.U16();
    float fl = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
    if (!r.Ok() || !std::isfinite(s.x + s.y + s.z) || !std::isfinite(at.x + at.y + at.z) || !(fl > 0.5f && fl < 1.5f) ||
        !std::isfinite(heading) || !std::isfinite(time) || !std::isfinite(speed) || !std::isfinite(cueTime))
        return;
    g_join.src = {s.x, s.y, s.z}, g_join.front = {f.x / fl, f.y / fl, f.z / fl};
    g_join.at = {at.x, at.y, at.z}, g_join.heading = heading;
    g_join.block = block, g_join.key = key, g_join.time = time, g_join.speed = std::clamp(speed, 0.0f, 10.0f), g_join.flags = flags;
    g_join.cueBlock = cueBlock, g_join.cueKey = cueKey, g_join.cueTime = cueTime, g_join.cueFlags = cueFlags;
    g_join.viewMs = NowMs();
    if ((turn == 1) != g_ourTurn) g_join.sent.clear();  // a turn's drag aims nothing in the next
    g_ourTurn = turn == 1;
    if (!g_join.placed) {  // into the owner's bar: its own area, by the owner's state
        float x, y, z;
        int8_t area = 0;
        int mode = 0;
        if (!players::StateOf(g_join.from, x, y, z, area, mode)) area = g_currArea ? (int8_t)*g_currArea : 0;
        players::MoveTo(at.x, at.y, at.z - 1.0f, area);
        g_join.start = g_join.at;
        g_join.placed = true;
    }
    if (!g_join.camOn) {
        g_join.shownSrc = g_join.src, g_join.shownFront = g_join.front, g_join.shownMs = NowMs();
        g_join.camOn = true;
    }
}

// the owner's camera, glided to its newest view: the fixed camera of the scripts, set each frame as a jump cut
void ApplyCamera() {
    uint64_t now = NowMs();
    float frame = std::min(0.1f, (now - g_join.shownMs) / 1000.0f);
    g_join.shownMs = now;
    CVector src = g_join.src, front = g_join.front;
    // behind the cue ball (POOL2's 0,-0.5,0.3 of it, 0.58 m; the view from above is 2.5 m over the table): turned with
    // our drag at once, and glided only to hide a view's step
    float lead = Lead();
    bool behind = lead != 0.0f && Dist(src, g_join.ball) < 0.8f;
    if (behind) src = AroundBall(src, lead), front = Turned(front, lead);
    if (Dist(src, g_join.shownSrc) > 3.0f) {  // a cut
        g_join.shownSrc = src, g_join.shownFront = front;
    } else {
        float k = 1.0f - std::exp((behind ? -40.0f : -12.0f) * frame);
        g_join.shownSrc = Lerp(g_join.shownSrc, src, k);
        g_join.shownFront = Lerp(g_join.shownFront, front, k);
    }
    CVector& f = g_join.shownFront;
    float l = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
    if (l > 1e-4f) f = {f.x / l, f.y / l, f.z / l};
    CVector s = g_join.shownSrc, look{s.x + f.x * 10.0f, s.y + f.y * 10.0f, s.z + f.z * 10.0f};
    Cmd(0x015F).F(s.x).F(s.y).F(s.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
    Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();             // POINT_CAMERA_AT_POINT, a jump cut
}

float Glide(const Mirror& m, uint64_t now) { return std::clamp((float)(now - m.ms) / (float)kGlideMs, 0.0f, 1.0f); }
void Shown(const Mirror& m, float k, CVector& at, WireQuat& q) {
    at = Lerp(m.from, m.to, k);
    q = vehicles::Slerp(m.qFrom, m.qTo, k);
}
bool Still(const Mirror& m) {
    return Dist(m.from, m.to) < 0.001f && m.qFrom.x == m.qTo.x && m.qFrom.y == m.qTo.y && m.qFrom.z == m.qTo.z && m.qFrom.w == m.qTo.w;
}

void MoveMirrors() {
    uint64_t now = NowMs();
    float lead = Lead();
    for (auto& [slot, m] : g_join.mirrors) {
        void* o = m.handle >= 0 ? GetObject(m.handle) : nullptr;
        if (!o || slot == g_join.cueSlot) continue;  // in our hand
        float turn = AimMirror(m) ? lead : 0.0f;
        if (turn == m.lead && (Still(m) || now - m.ms > kGlideMs + 100)) continue;  // placed already
        CVector at;
        WireQuat q;
        Shown(m, Glide(m, now), at, q);
        if (turn != 0.0f) at = AroundBall(at, turn), q = TurnedQuat(q, turn);
        m.lead = turn;
        Place(o, at, q);
    }
}

void ReadObjects(Reader& r) {
    uint8_t n = r.U8();
    std::set<uint8_t> seen;
    uint64_t now = NowMs();
    bool aimingCue = false;
    for (int k = 0; k < n; ++k) {
        uint8_t slot = r.U8();
        uint16_t model = r.U16();
        Vec3 p = r.Vec();
        WireQuat q;
        q.x = r.F32(), q.y = r.F32(), q.z = r.F32(), q.w = r.F32();
        uint8_t look = r.U8();
        bool visible = look & 1, held = look & 2;  // held: the opponent's cue, in our hand
        float scale = (look >> 2) ? (look >> 2) / 32.0f : 1.0f;
        if (!r.Ok() || !std::isfinite(p.x + p.y + p.z) || !std::isfinite(q.x + q.y + q.z + q.w)) return;
        if (held) g_join.cueSlot = slot;
        seen.insert(slot);
        if (model == kCueBall && scale >= 0.9f) {  // the aim turns about it while it lies
            CVector at{p.x, p.y, p.z};
            g_join.ballStill = g_join.ballMs && Dist(at, g_join.ball) < 0.005f;
            g_join.ball = at, g_join.ballMs = now;
        }
        if (model == kAimingCue && visible && !held) aimingCue = true;
        Mirror& m = g_join.mirrors[slot];
        if (m.handle >= 0 && (m.model != model || !GetObject(m.handle))) DeleteMirror(m);
        bool made = false;
        if (m.handle < 0) {
            // an object's model, and room for it (a full pool's CObject is null)
            if (!ObjectModel(model) || slot >= 64 || !game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects)) continue;
            if (!game::ModelReady(model)) continue;  // asked for: the next view makes it
            Cmd(0x0107).I(model).F(p.x).F(p.y).F(p.z).Out(&m.handle).Run();  // CREATE_OBJECT
            if (m.handle < 0) continue;
            m.model = model, m.scale = 1.0f;
            Cmd(0x0382).I(m.handle).I(0).Run();  // SET_OBJECT_COLLISION off: nothing here rolls it
            Cmd(0x0550).I(m.handle).I(1).Run();  // FREEZE_OBJECT_POSITION
            made = true;
        }
        void* o = GetObject(m.handle);
        if (!o) continue;
        // in the area our player is in, at the owner's table (a script's person keeps the street's area)
        if (g_currArea && Field<int8_t>(o, kArea) != (int8_t)*g_currArea) Cmd(0x0566).I(m.handle).I(*g_currArea).Run();  // SET_OBJECT_AREA_VISIBLE
        if (scale != m.scale) Cmd(0x08D2).I(m.handle).F(scale).Run(), m.scale = scale;  // SET_OBJECT_SCALE: the aiming line's small balls
        if (held) continue;  // our hand places and shows it
        CVector at, to{p.x, p.y, p.z};
        WireQuat shown;
        Shown(m, Glide(m, now), at, shown);
        bool jump = made || Dist(to, at) > 1.0f;  // new, or put back on the table: there at once
        m.from = jump ? to : at;
        m.qFrom = jump ? q : shown;
        m.to = to, m.qTo = q;
        m.ms = now;
        if (jump) Place(o, to, q), m.lead = 0.0f;
        if (Visible(o) != visible) Cmd(0x0750).I(m.handle).I(visible ? 1 : 0).Run();  // SET_OBJECT_VISIBLE
    }
    if (g_join.aiming && !aimingCue) g_join.sent.clear();  // the shot: the drag pulls the cue now
    g_join.aiming = aimingCue;
    for (auto it = g_join.mirrors.begin(); it != g_join.mirrors.end();)
        if (!seen.count(it->first)) {
            DeleteMirror(it->second);
            it = g_join.mirrors.erase(it);
        } else {
            ++it;
        }
    int shown = 0, hidden = 0;
    for (auto& [slot, m] : g_join.mirrors)
        if (void* o = m.handle >= 0 ? GetObject(m.handle) : nullptr) ++(Visible(o) ? shown : hidden);
    if ((shown << 8 | hidden) != g_join.told) {
        g_join.told = shown << 8 | hidden;
        LOGI("Pool for two: %d of the table's %d objects made here, %d shown", shown + hidden, (int)n, shown);
    }
}

// our player in the opponent's place, playing its animation at its time
void Puppet() {
    void* me = FindPlayerPed(-1);
    if (!g_join.placed || !me || ((Field<uint8_t>(me, 0x585) & 1) && Field<void*>(me, 0x708))) return;
    float lead = Lead();  // aiming: it stands with the cue ball's turn of our drag
    float heading = g_join.heading + lead * kDeg;
    if (std::fabs(heading - g_join.shownHeading) > 0.005f) {  // SET_CHAR_HEADING: the angle and the matrix together
        Cmd(0x0173).I(GetPedRef(me)).F(heading * 57.29578f).Run();
        g_join.shownHeading = heading;
    }
    if (auto* m = Field<uint8_t*>(me, kMatrix)) *(CVector*)(m + 0x30) = lead != 0.0f ? AroundBall(g_join.at, lead) : g_join.at;
    Field<CVector>(me, kMoveSpeed) = CVector{};
    void* clump = Field<void*>(me, kClump);
    void* h = g_join.block >= 0 ? anim::Find(g_join.block, g_join.key) : nullptr;
    if (!clump || !h) return;
    void* mine = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == h && anim::Delta(a) >= 0.0f) mine = a;
    if (!mine) {
        mine = anim::Blend(clump, h, g_join.flags, 8.0f);
        ++g_join.blends;
    }
    if (NowMs() - g_join.blendsMs >= 1000) {  // 25.11: the aim at the table shook; whether ours keeps losing it
        if (g_join.blends > 2) LOGD("Pool for two: the opponent's animation put on our player %d times in a second", g_join.blends);
        g_join.blends = 0, g_join.blendsMs = NowMs();
    }
    if (!mine) return;
    anim::Speed(mine) = g_join.speed;
    float t = g_join.time + (float)(NowMs() - g_join.viewMs) / 1000.0f * g_join.speed, total = anim::Total(h);
    t = (g_join.flags & anim::F_LOOPED) && total > 0.0f ? std::fmod(t, total) : std::min(t, total);
    if (std::fabs(anim::Time(mine) - t) > 0.15f) anim::SetTime(mine, t);
    g_join.applied = h;
}

// the opponent's cue in our player's hand (TASK_PICK_UP_OBJECT as POOL2 gives it), with its own animation at our pace
void HoldCue() {
    void* me = FindPlayerPed(-1);
    int cue = CueMirror();
    void* o = cue >= 0 ? GetObject(cue) : nullptr;
    if (!g_join.placed || !me || !o) return;
    int ref = GetPedRef(me);
    if (!Cmd(0x0737).I(ref).I(cue).Run()) {  // IS_CHAR_HOLDING_OBJECT
        if (DropHeld) DropHeld(me, 0);       // a new hold task over a held thing takes it out of the world
        Cmd(0x070A).I(ref).I(cue).F(0.0f).F(0.0f).F(0.0f).I(6).I(16).S("NULL").S("NULL").I(1).Run();
    }
    void* clump = Field<void*>(o, kClump);
    void* h = g_join.cueBlock >= 0 ? anim::Find(g_join.cueBlock, g_join.cueKey) : nullptr;
    if ((!h && g_join.cueBlock >= 0) || !anim::ReadyClump(clump)) return;  // its IFP loads, or the cue is not built yet
    void* mine = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == g_join.cueApplied && anim::Delta(a) >= 0.0f) mine = a;
    if (mine && h != g_join.cueApplied) {
        if (!h) anim::FadeOut(mine);
        mine = nullptr;
    }
    if (h && !mine) mine = anim::Blend(clump, h, g_join.cueFlags, 1000.0f);  // at once, as PLAY_OBJECT_ANIM's
    g_join.cueApplied = h;
    if (!mine) return;
    anim::Speed(mine) = 0.0f;  // its time is set here
    float t = g_join.cueTime + (float)(NowMs() - g_join.viewMs) / 1000.0f * g_join.speed, total = anim::Total(h);
    anim::SetTime(mine, (g_join.cueFlags & anim::F_LOOPED) && total > 0.0f ? std::fmod(t, total) : std::clamp(t, 0.0f, total));
}

// our own bar's opponent waits where the owner's stood at the start: two people in one place
void HideOwnOpponent() {
    if (!g_join.placed || NowMs() - g_join.hideMs < 500) return;
    g_join.hideMs = NowMs();
    auto hide = [](int h, void* ped) {
        if (!Visible(ped)) return;
        Field<uint32_t>(ped, kEntityFlags) &= ~kVisible;
        g_join.hidden.push_back(h);
    };
    for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
        void* ped = GetPed(h);
        if (ped && Field<int32_t>(ped, kPedType) > 1 && players::CopyOf(ped) < 0 && Dist(Pos(ped), g_join.start) <= 2.0f) hide(h, ped);
    }
    // the one the table's attractor (POOL) keeps in its 1@ waits by the table farther off
    if (void* s = Thread("pool"))
        if (int h = Field<int32_t>(s, kLocals + 1 * 4); void* own = GetPed(h))
            if (Field<int32_t>(own, kPedType) > 1) hide(h, own);
}

// our input to the owner's game, every frame: its second pad (CROSS, SELECT, TRIANGLE) and mouse (the finger's drag)
void SendInput() {
    int16_t pad[20] = {};
    float mx = 0, my = 0;
    {
        std::lock_guard<std::mutex> lock(g_in.mutex);
        uint64_t now = NowMs();
        for (int b = 0; b < B_COUNT; ++b)
            if ((g_in.buttonFinger >= 0 && g_in.button == b) || now < g_in.tapUntil[kButtonPad[b]]) pad[kButtonPad[b]] = 255;
        // as at a table of our own (the touch's pixels are the game's, AND_TouchEvent's): the aim 0.33 a pixel, the cue's
        // pull a unit a pixel (the phone's POOL2 adds the drag's y to its pull, 128 a full one, as the PC's adds the mouse's)
        mx = g_in.dx * kTouchMouse;
        my = g_in.dy;
        g_in.dx = g_in.dy = 0;
    }
    mx = std::clamp(mx, -200.0f, 200.0f), my = std::clamp(my, -200.0f, 200.0f);
    uint64_t now = NowMs();
    if (g_ourTurn && g_join.aiming && mx != 0.0f) g_join.sent.push_back({now, mx});
    while (!g_join.sent.empty() && now - g_join.sent.front().first > 1000) g_join.sent.pop_front();
    Writer w(proto::G_POOL);
    w.U8(OP_INPUT), w.U8(g_join.from);
    for (int16_t v : pad) w.I16(v);
    w.U8(0);  // IS_PC_USING_JOYPAD: no, the mouse
    w.F32(mx), w.F32(my);
    net::Net().Send(proto::CH_STATE, w);
}

void JoinUpdate() {
    if (g_join.from == 0xFF) return;
    if (NowMs() - g_join.viewMs > kQuietMs) {  // the owner's game went quiet: its POOL2 is told ours went
        LOGI("Pool for two: no view of the table for %llu s", (unsigned long long)(kQuietMs / 1000));
        Send(OP_BUSY, g_join.from, 1);
        return JoinEnd();
    }
    if (g_join.camOn) ApplyCamera();
    Puppet();
    HoldCue();
    MoveMirrors();
    HideOwnOpponent();
    SendInput();
}

// ---- the table: a PC's POOL2 lowers its table by 10 cm for a game and lays the balls on it there; ours stood where the
// map has it, and the copies of its balls lay inside it
void PutTableBack(Table& t) {
    if (void* o = t.handle >= 0 ? GetObject(t.handle) : nullptr) {
        Place(o, t.pos, t.q);
        LOGI("Pool table at %.2f,%.2f put back here", t.pos.x, t.pos.y);
    }
    t.handle = -1;
}

void ReadTable(uint8_t from, Reader& r) {
    uint16_t model = r.U16();
    Vec3 p = r.Vec();
    WireQuat q;
    q.x = r.F32(), q.y = r.F32(), q.z = r.F32(), q.w = r.F32();
    if (!r.Ok() || !TableModel(model) || !std::isfinite(p.x + p.y + p.z) || !std::isfinite(q.x + q.y + q.z + q.w) || OwnPool2()) return;
    CVector at{p.x, p.y, p.z};
    Table& t = g_tables[from];
    void* o = t.handle >= 0 ? GetObject(t.handle) : nullptr;
    if (!o || Field<uint16_t>(o, kModel) != model) {
        o = nullptr;  // the same table here: of its model, within a metre
        float best = 1.0f;
        for (int h : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE"))
            if (void* c = GetObject(h); c && Field<uint16_t>(c, kModel) == model && Field<uint8_t*>(c, kMatrix))
                if (float d = Dist(Pos(c), at); d < best) best = d, o = c, t.handle = h;
        if (!o) return;
        auto* m = Field<uint8_t*>(o, kMatrix);
        t.pos = Pos(o);
        t.q = vehicles::FromAxes({*(CVector*)m, *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)});
    }
    t.ms = NowMs();
    if (Dist(Pos(o), at) <= 0.005f) return;
    LOGI("Pool table at %.2f,%.2f: height %.2f here, as in %s's game", at.x, at.y, at.z, Name(from).c_str());
    Place(o, at, q);
}

void TablesUpdate() {
    if (OwnPool2()) return;  // our own game has our table: the other game's waits
    for (auto it = g_tables.begin(); it != g_tables.end();)
        if (NowMs() - it->second.ms > kTableQuietMs) {
            PutTableBack(it->second);
            it = g_tables.erase(it);
        } else {
            ++it;
        }
}

void LeaveUpdate() {
    void* me = FindPlayerPed(-1);
    if (!me || g_join.from != 0xFF) {
        g_leave = {};
        return;
    }
    bool found = false;
    float z = FindGroundZ ? FindGroundZ(g_leave.at.x, g_leave.at.y, g_leave.at.z + 1.0f, &found, nullptr) : 0.0f;
    bool floor = found && z > g_leave.at.z - 2.5f;  // not the ground under the interior
    if (!floor && NowMs() < g_leave.untilMs) return;
    int h = GetPedRef(me);
    if (floor) Cmd(0x00A1).I(h).F(g_leave.at.x).F(g_leave.at.y).F(z).Run();  // SET_CHAR_COORDINATES: on it
    Cmd(0x04D7).I(h).I(0).Run();  // FREEZE_CHAR_POSITION off
    LOGI("Pool for two: let go at %.1f,%.1f%s", g_leave.at.x, g_leave.at.y, floor ? "" : ", no floor found there");
    g_leave = {};
}

// ---------------------------------------------------------------- the owner: the table is ours (the PC's owner side)
// POOL2's locals here (mainv1.scm's lined up with main.scm's: 9 on, 8 from the cue's sight on): our cue, the
// opponent's, the opponent (the second player's place), the mode for two, whose turn (the pad of it), the table, the bet,
// the stage (3: the bet screen), the shot being taken (the cue's pull)
constexpr int kOurCue = 115, kTheirCue = 116, kOpponent = 222, kTwoPlayers = 187, kTurn = 189, kTable = 172, kBet = 164,
              kStage = 44, kShooting = 238;
// Its touch widgets: 90 accept, take the shot, go on; 18 the view; 74 back, leave; 175 the drag (the aim, the cue's
// pull, the spin's values); 35 the spin; 36 the cue ball's place. Each step of POOL2 has one, as the phone's own player
// plays by touch; the pad's and controller's ways (189@, HID_IMPLEMENTS) are left to it otherwise.
enum : int { W_GO = 90, W_VIEW = 18, W_BACK = 74, W_DRAG = 175, W_SPIN = 35, W_BALL = 36 };
constexpr uint64_t kAskMs = 60000, kViewMs = 50, kTableMs = 1000, kQuitHoldMs = 1000;
constexpr int kCleanups = 75;  // CTheScripts::MissionCleanUp: 75 of {u8 type, i32 handle}

int32_t* (*LocalVar)(void*, uint32_t) = nullptr;  // CRunningScript::GetPointerToLocalVariable
const uint8_t* g_camera = nullptr;                  // TheCamera: its matrix's forward 0x980, place 0x9A0
const float* g_fov = nullptr;                       // CDraw::ms_fFOV
const uint8_t* g_cleanup = nullptr;                 // CTheScripts::MissionCleanUp
const uint32_t* g_frame = nullptr;                  // CTimer::m_FrameCounter

void* Pool2() {
    void* s = Thread("pool2");
    return s && Field<uint8_t>(s, 0x12C) ? s : nullptr;  // CRunningScript::m_bIsMission
}
int32_t Local(int n) {
    void* s = Pool2();
    int32_t* v = s && LocalVar ? LocalVar(s, (uint32_t)n) : nullptr;
    return v ? *v : 0;
}
uint32_t Frame() { return g_frame ? *g_frame : 0; }

struct Owner {
    uint8_t with = 0xFF;      // the second player
    uint64_t askUntil = 0;    // asked of the bet screen, not on yet
    bool on = false;
    bool alone = false;       // it left mid-game: our own touch plays its turns
    bool accepted = false;    // our bet made on the bet screen: the game for two starts with it
    int32_t stake = 0;        // what the loser gives the winner
    int16_t pad[20] = {};     // its buttons and sticks
    bool joypad = false;
    float mx = 0.0f, my = 0.0f;  // its mouse since we last made our widgets' values of it
    int turn = 0, opponent = -1, cue = -1;
    uint64_t sentMs = 0, inputMs = 0;
    // its buttons let go as our widgets' releases (0 W_GO by CROSS, 1 W_VIEW by SELECT, 2 W_BACK by TRIANGLE): pending till
    // POOL2 asks, then shown that whole frame
    bool pending[3] = {};
    uint32_t shownFrame[3] = {};
    uint64_t triangleSince = 0;
    // the drag (W_DRAG) of its mouse or sticks: the aim's turn, shown a frame more at 0 (POOL2 keeps the last value); the
    // cue's pull and its strike (the PC's push forward: our POOL2 strikes at the lift, with the pull)
    float aimX = 0.0f;
    int aimFrames = 0;
    float acc = 0.0f, pullMax = 0.0f, pullY = 0.0f;
    bool pulling = false, strike = false;
    uint32_t strikeFrame = 0;
    int lastPressed = 0;  // the widget POOL2 last asked about being pressed (35's values come with 175's)
    const uint8_t* ip = nullptr;  // the command's arguments now (OwnerBefore)
} g_own;
CVector g_toldTable{};
uint64_t g_toldTableMs = 0;

bool TheirTurn() { return g_own.on && !g_own.alone && g_own.turn == 1; }

void HandCue() {
    int h = players::HandleOf(g_own.with);
    void* copy = h >= 0 ? GetPed(h) : nullptr;
    int cue = Local(kTheirCue);
    if (!copy || ((Field<uint8_t>(copy, 0x585) & 1) && Field<void*>(copy, 0x708)) || !GetObject(cue)) return;
    // held by the hidden opponent, it hid with it: the copy aimed and struck with empty hands (the PC's 28.10)
    if (Cmd(0x0737).I(g_own.opponent).I(cue).Run()) Cmd(0x070B).I(g_own.opponent).I(0).Run();  // IS_CHAR_HOLDING_OBJECT, DROP_OBJECT
    Cmd(0x06AB).I(h).I(1).Run();  // HIDE_CHAR_WEAPON_FOR_SCRIPTED_CUTSCENE, as POOL2 hides both players'
    if (!Cmd(0x0737).I(h).I(cue).Run()) {  // TASK_PICK_UP_OBJECT as POOL2 gives it: into the right hand, no animation
        if (DropHeld) DropHeld(copy, 0);
        Cmd(0x070A).I(h).I(cue).F(0.0f).F(0.0f).F(0.0f).I(6).I(16).S("NULL").S("NULL").I(1).Run();
    }
    g_own.cue = cue;
}
void CueBack() {  // the cue back to the bar's opponent: POOL2 picks it up again once told the truth
    int h = g_own.with != 0xFF ? players::HandleOf(g_own.with) : -1;
    if (h >= 0 && g_own.cue >= 0 && GetObject(g_own.cue) && Cmd(0x0737).I(h).I(g_own.cue).Run()) Cmd(0x070B).I(h).I(0).Run();
    if (h >= 0 && GetPed(h)) Cmd(0x06AB).I(h).I(0).Run();
    g_own.cue = -1;
}
void ShowOpponent() {
    if (void* npc = g_own.opponent >= 0 ? GetPed(g_own.opponent) : nullptr) Field<uint32_t>(npc, kEntityFlags) |= kVisible;
}

void OwnerStart() {
    g_own.on = true, g_own.askUntil = 0, g_own.inputMs = NowMs();
    // POOL2 gives the bet back when its second pad joins and pays nothing: the game for money is ours
    g_own.stake = g_own.accepted ? std::clamp(Local(kBet), 0, 1000) : 0;
    Send(OP_START, g_own.with);
    if (g_own.stake > 0) SendStake(g_own.with, g_own.stake);
    if (onStart) onStart();  // played together now: the game's winner is the result
    chat::Add(Format(TR("Партия вдвоём: %s играет вторым, удары по очереди.", "A game for two: %s plays second, turn by turn."),
                     Name(g_own.with).c_str()),
              kSystem);
    if (g_own.stake > 0)
        chat::Add(Format(TR("Ставка $%d: проигравший отдаёт её победителю.", "The stake is $%d: the loser gives it to the winner."),
                         g_own.stake),
                  kSystem);
    LOGI("Pool for two with %s at our table, stake $%d", Name(g_own.with).c_str(), g_own.stake);
}

void OwnerEnd() {
    ShowOpponent();
    CueBack();
    if (g_own.with != 0xFF) players::SetAvatar(g_own.with, -1);
    if (!g_own.on) {
        Send(OP_FAIL, g_own.with, Pool2() ? 0 : 1);  // our game began alone, or the table was left
        LOGI("Pool for two: our game began alone or the table was left");
    } else if (!g_own.alone) {
        Send(OP_END, g_own.with);
        LOGI("Pool for two over");
    }
    g_own = {};
}

// the second player gone mid-game: its turns are ours, and the bar's opponent stands there again
void OwnerAlone(bool busy) {
    ShowOpponent();
    CueBack();
    players::SetAvatar(g_own.with, -1);
    g_own.alone = true;
    chat::Add(Format(busy ? TR("У игрока %s своя партия: удары второго игрока теперь ваши.",
                               "%s plays a game of their own: the second player's shots are yours now.")
                          : TR("%s нет в игре: удары второго игрока теперь ваши.", "%s is gone: the second player's shots are yours now."),
                     Name(g_own.with).c_str()),
              kSystem);
}

void Won(bool second) {
    Send(OP_RESULT, g_own.with, second ? 1 : 0);
    chat::Add(second ? Format(TR("Партия: побеждает %s.", "The game: %s wins."), Name(g_own.with).c_str())
                     : std::string(TR("Партия: побеждаете вы.", "The game: you win.")),
              kSystem);
    LOGI("Pool for two: %s won", second ? "the second player" : "we");
    Settle(g_own.stake, !second);
    g_own.stake = 0;
}

void SendView(void* npc) {
    CVector src = Field<CVector>(g_camera, 0x9A0), front = Field<CVector>(g_camera, 0x980), at = Pos(npc);
    float heading = 0.0f;
    Cmd(0x0172).I(g_own.opponent).Out(&heading).Run();  // GET_CHAR_HEADING: degrees
    void* a = anim::Main(Field<void*>(npc, kClump));
    int block = -1;
    if (!a || !anim::Locate(anim::Hierarchy(a), block)) a = nullptr;
    // the opponent's cue's own animation (POOL_*_O, in step with its holder's): the second player's hand holds its mirror
    void* cue = GetObject(Local(kTheirCue));
    void* cc = cue ? Field<void*>(cue, kClump) : nullptr;
    void* ca = anim::HasAnims(cc) ? anim::Main(cc) : nullptr;
    int cueBlock = -1;
    if (!ca || !anim::Locate(anim::Hierarchy(ca), cueBlock)) ca = nullptr;
    Writer w(proto::G_POOL);
    w.U8(OP_VIEW), w.U8(g_own.with);
    w.Vec({src.x, src.y, src.z}), w.Vec({front.x, front.y, front.z}), w.F32(g_fov ? *g_fov : 70.0f);
    w.Vec({at.x, at.y, at.z}), w.F32(heading * 0.0174533f);
    w.U32(a ? anim::BlockKeyOf(block) : 0), w.U32(a ? anim::NameKey(anim::Hierarchy(a)) : 0);
    w.F32(a ? anim::Time(a) : 0.0f), w.F32(a ? anim::Speed(a) : 1.0f), w.U16(a ? anim::Flags(a) : 0);
    w.U8((uint8_t)g_own.turn);
    w.I8(Field<int8_t>(npc, kArea));
    w.U32(ca ? anim::BlockKeyOf(cueBlock) : 0), w.U32(ca ? anim::NameKey(anim::Hierarchy(ca)) : 0);
    w.F32(ca ? anim::Time(ca) : 0.0f), w.U16(ca ? anim::Flags(ca) : 0);
    net::Net().Send(proto::CH_STATE, w);
}

// the game's objects (the balls, the opponent's cue, the aiming line): ours is in our copy's hand there, the opponent's
// in the second player's own hand there
void SendObjects() {
    if (!g_cleanup) return;
    struct Entry {
        uint8_t slot;
        uint16_t model;
        CVector pos;
        WireQuat q;
        uint8_t look;  // 1: shown, 2: held there, its size in 32nds in bits 2-7
    };
    std::vector<Entry> list;
    int ourCue = Local(kOurCue), theirCue = Local(kTheirCue);
    for (int i = 0; i < kCleanups; ++i) {
        const uint8_t* e = g_cleanup + i * 8;
        int h = 0;
        memcpy(&h, e + 4, 4);
        void* o = e[0] == 3 ? GetObject(h) : nullptr;  // MISSION_CLEANUP_ENTITY_TYPE_OBJECT
        auto* m = o ? Field<uint8_t*>(o, kMatrix) : nullptr;
        if (!m || h == ourCue) continue;
        int scale = std::clamp((int)std::lround(Field<float>(o, 0x1C0) * 32.0f), 1, 63);  // CObject::m_fScale
        WireQuat q = vehicles::FromAxes({*(CVector*)m, *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)});
        list.push_back({(uint8_t)i, Field<uint16_t>(o, kModel), *(CVector*)(m + 0x30), q,
                        (uint8_t)((Visible(o) ? 1 : 0) | (h == theirCue ? 2 : 0) | (scale << 2))});
    }
    Writer w(proto::G_POOL);
    w.U8(OP_OBJECTS), w.U8(g_own.with);
    w.U8((uint8_t)list.size());
    for (const Entry& x : list) {
        w.U8(x.slot), w.U16(x.model), w.Vec({x.pos.x, x.pos.y, x.pos.z});
        w.F32(x.q.x), w.F32(x.q.y), w.F32(x.q.z), w.F32(x.q.w);
        w.U8(x.look);
    }
    net::Net().Send(proto::CH_STATE, w);
}

// our POOL2's table lowered for its game (10 cm): the others' tables go there too (the PC's SendTable)
void SendTable() {
    void* t = Pool2() ? GetObject(Local(kTable)) : nullptr;
    auto* m = t ? Field<uint8_t*>(t, kMatrix) : nullptr;
    if (!m || !TableModel(Field<uint16_t>(t, kModel))) return;
    CVector at = *(CVector*)(m + 0x30);
    if (Dist(at, g_toldTable) < 0.01f && NowMs() - g_toldTableMs < kTableMs) return;
    g_toldTable = at, g_toldTableMs = NowMs();
    WireQuat q = vehicles::FromAxes({*(CVector*)m, *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)});
    Writer w(proto::G_POOL);
    w.U8(OP_TABLE), w.U8(0xFF);
    w.U16(Field<uint16_t>(t, kModel)), w.Vec({at.x, at.y, at.z});
    w.F32(q.x), w.F32(q.y), w.F32(q.z), w.F32(q.w);
    net::Net().Send(proto::CH_STATE, w);
}

// The second player's mouse or sticks as our drag widget's values this frame: the aim's turn the PC's POOL2 makes (a
// stick's degree a frame at full, the mouse's 0.4 a unit) as ours makes of a drag (0.33 x -0.4 a unit); the cue pulled
// back by its mouse or right stick down and struck by a push (24 units back from the furthest pull, or the stick up past 32)
void TheirDrag() {
    float mx = g_own.mx, my = g_own.my;
    g_own.mx = g_own.my = 0.0f;
    int lx = g_own.pad[0], ry = g_own.pad[3];
    if (Local(kShooting) != 1) {
        g_own.pulling = false, g_own.acc = g_own.pullMax = g_own.pullY = 0.0f;
        float turn = (std::abs(lx) > 8 ? lx / 128.0f : 0.0f) + mx * -0.4f;
        if (turn != 0.0f) g_own.aimX = -turn / 0.132f, g_own.aimFrames = 2;
        else g_own.aimX = 0.0f;  // a frame more at 0: POOL2 turns by the last value it read
        return;
    }
    g_own.aimFrames = 0;
    g_own.acc = g_own.joypad ? (float)ry : std::clamp(g_own.acc + my, -128.0f, 128.0f);
    bool push = g_own.joypad ? ry < -32 : g_own.acc < g_own.pullMax - 24.0f;
    if (g_own.pulling && push && g_own.pullMax > 8.0f) {
        g_own.strike = true, g_own.pulling = false;  // lifted at its furthest pull
        return;
    }
    if (!g_own.pulling && g_own.acc > 4.0f && !g_own.strike) g_own.pulling = true, g_own.pullMax = 0.0f;
    if (g_own.pulling && g_own.acc > g_own.pullMax) g_own.pullY += g_own.acc - g_own.pullMax, g_own.pullMax = g_own.acc;
}

void ReadInput(Reader& r) {
    int16_t v[20] = {};
    for (int16_t& x : v) x = r.I16();
    bool joypad = r.U8() != 0;
    float mx = r.F32(), my = r.F32();
    if (!r.Ok() || !std::isfinite(mx) || !std::isfinite(my)) return;
    for (int i = 0; i < 4; ++i) v[i] = (int16_t)std::clamp<int>(v[i], -128, 128);  // the sticks, as a pad of the game has them
    const int buttons[3] = {kCross, kSelect, kTriangle};
    for (int k = 0; k < 3; ++k) {
        bool was = g_own.pad[buttons[k]] != 0, now = v[buttons[k]] != 0;
        if (k == 2 && now && !was) g_own.triangleSince = NowMs();
        // TRIANGLE: back from the shot at once; anywhere else it leaves the table, held a second as at the PC's own
        if (was && !now && (k != 2 || Local(kShooting) == 1 || NowMs() - g_own.triangleSince >= kQuitHoldMs)) g_own.pending[k] = true;
    }
    memcpy(g_own.pad, v, sizeof v);
    g_own.joypad = joypad;
    g_own.inputMs = NowMs();
    if (g_own.turn == 1)
        g_own.mx = std::clamp(g_own.mx + std::clamp(mx, -200.0f, 200.0f), -2000.0f, 2000.0f),
        g_own.my = std::clamp(g_own.my + std::clamp(my, -200.0f, 200.0f), -2000.0f, 2000.0f);
}

int Released(int k) {
    if (g_own.pending[k]) {
        g_own.pending[k] = false;
        g_own.shownFrame[k] = Frame();
        return 1;
    }
    return g_own.shownFrame[k] == Frame() && Frame() ? 1 : 0;
}

void OwnerUpdate() {
    if (g_own.with == 0xFF) return;
    if (!Pool2() || (g_own.on && Local(kTwoPlayers) != 1)) return OwnerEnd();  // the game is over
    if (!g_own.on) {
        if (Local(kTwoPlayers) == 1) OwnerStart();
        else if (NowMs() > g_own.askUntil) OwnerEnd();
        return;
    }
    int turn = Local(kTurn);
    if (turn != g_own.turn) {  // what it did before its turn plays nothing
        g_own.mx = g_own.my = 0.0f, g_own.aimFrames = 0, g_own.pulling = g_own.strike = false;
        g_own.acc = g_own.pullMax = g_own.pullY = 0.0f;
        for (bool& p : g_own.pending) p = false;
    }
    g_own.turn = turn;
    if (g_own.alone) return;
    // the second player's game stands (a window minimized, a hang): its input comes every frame, and with none for 10 s
    // POOL2 would wait for its shot for good
    if (NowMs() - g_own.inputMs > kQuietMs) return OwnerAlone(false);
    if (turn == 1) TheirDrag();
    g_own.opponent = Local(kOpponent);
    void* npc = GetPed(g_own.opponent);
    if (!npc) return;
    Field<uint32_t>(npc, kEntityFlags) &= ~kVisible;  // the copy stands there instead
    players::SetAvatar(g_own.with, g_own.opponent);
    HandCue();
    if (NowMs() - g_own.sentMs < kViewMs) return;
    g_own.sentMs = NowMs();
    SendView(npc);
    SendObjects();
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    auto& s = net::Net();
    if (!FindPlayerPed || !FindPlayerPed(-1)) return;
    if (op == OP_TABLE) {  // to everyone
        if (r.Ok() && from != s.MyId()) ReadTable(from, r);
        return;
    }
    if (!r.Ok() || to != s.MyId() || from == s.MyId()) return;
    switch (op) {
        case OP_START:
            JoinStart(from);
            break;
        case OP_END:
            if (from == g_join.from) JoinEnd();
            break;
        case OP_FAIL: {
            if (from == g_expectFrom) g_expectFrom = 0xFF;
            bool away = r.U8() != 0;
            chat::Add(Format(away ? TR("Игрок %s сейчас не за столом: сыграйте свою партию на деньги, сравнится выигрыш.",
                                       "%s is not at the table now: play your own game for money, the winnings are compared.")
                                  : TR("У игрока %s уже идёт партия с соперником из бара.", "%s plays the bar's player already."),
                             Name(from).c_str()),
                      kSystem);
            break;
        }
        case OP_RESULT: {
            bool second = r.U8() != 0;
            if (!r.Ok() || from != g_join.from) return;
            chat::Add(second ? TR("Партия: побеждаете вы.", "The game: you win.")
                             : Format(TR("Партия: побеждает %s.", "The game: %s wins."), Name(from).c_str()),
                      kSystem);
            Settle(g_join.stake, second);
            g_join.stake = 0;
            break;
        }
        case OP_STAKE: {
            int32_t stake = r.I32();
            if (r.Ok() && from == g_own.with && g_own.on && stake >= 0 && stake < g_own.stake) {  // the second player has less
                g_own.stake = stake;
                chat::Add(stake ? Format(TR("У игрока %s только $%d: ставка теперь такая.", "%s has only $%d: that is the stake now."),
                                         Name(from).c_str(), stake)
                                : Format(TR("У игрока %s нет денег: партия без ставки.", "%s has no money: the game has no stake."),
                                         Name(from).c_str()),
                          kSystem);
                return;
            }
            if (!r.Ok() || stake <= 0 || stake > 1000 || from != g_join.from) return;
            g_join.stake = std::min(stake, std::max(Money(), 0));  // ours is no more than we have, and the owner is told so
            if (g_join.stake < stake) SendStake(from, g_join.stake);
            chat::Add(g_join.stake > 0 ? Format(TR("Ставка $%d: проигравший отдаёт её победителю.", "The stake is $%d: the loser gives it to the winner."),
                                                g_join.stake)
                                       : TR("У вас нет денег: партия без ставки.", "You have no money: the game has no stake."),
                      kSystem);
            break;
        }
        case OP_VIEW:
            if (from == g_join.from) ReadView(r);
            break;
        case OP_OBJECTS:
            if (from == g_join.from) ReadObjects(r);
            break;
        case OP_INPUT:
            if (from == g_own.with && g_own.on && !g_own.alone) ReadInput(r);
            break;
        case OP_BUSY:  // the second player's own game runs, or (1) its world went: its shots are ours
            if (from == g_own.with && g_own.on && !g_own.alone) OwnerAlone(r.U8() == 0);
            break;
        default:
            break;
    }
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetObject = game::Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    WorldRemove = game::Fn<void (*)(void*)>("_ZN6CWorld6RemoveEP7CEntity");
    WorldAdd = game::Fn<void (*)(void*)>("_ZN6CWorld3AddEP7CEntity");
    UpdateRwMatrix = game::Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    UpdateRwFrame = game::Fn<void (*)(void*)>("_ZN7CEntity13UpdateRwFrameEv");
    FindGroundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    DropHeld = game::Fn<void (*)(void*, uint8_t)>("_ZN4CPed30DropEntityThatThisPedIsHoldingEh");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    g_currArea = (const int32_t*)game::Addr("_ZN5CGame8currAreaE");
    g_modelInfos = (void**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    LocalVar = game::Fn<int32_t* (*)(void*, uint32_t)>("_ZN14CRunningScript25GetPointerToLocalVariableEj");
    g_camera = (const uint8_t*)game::Addr("TheCamera");
    g_fov = (const float*)game::Addr("_ZN5CDraw7ms_fFOVE");
    g_cleanup = (const uint8_t*)game::Addr("_ZN11CTheScripts14MissionCleanUpE");
    g_frame = (const uint32_t*)game::Addr("_ZN6CTimer14m_FrameCounterE");
    if (!FindPlayerPed || !GetPed || !GetObject || !GetPedRef || !WorldRemove || !WorldAdd || !UpdateRwMatrix || !UpdateRwFrame ||
        !g_active || !anim::Init()) {
        LOGW("Pool for two: a function of the game is missing, the phone plays at no one's table");
        FindPlayerPed = nullptr;
        return;
    }
    net::Net().SetHandler(proto::G_POOL, Handle);
}

void Update() {
    if (!FindPlayerPed) return;
    if (g_leave.untilMs && FindPlayerPed(-1)) LeaveUpdate();  // after a session's end too
    if (!net::Net().Online() || !FindPlayerPed(-1)) return;
    JoinUpdate();
    TablesUpdate();
    if (LocalVar && g_camera && OwnPool2()) {
        OwnerUpdate();
        SendTable();
    } else if (g_own.with != 0xFF) {
        OwnerEnd();  // our POOL2 gone
    }
    if (g_expectFrom != 0xFF && NowMs() >= g_expectUntil) g_expectFrom = 0xFF;
}

void Draw() {
    if (!g_atTable || !g_ourTurn) return;
    int held = -1;
    {
        std::lock_guard<std::mutex> lock(g_in.mutex);
        held = g_in.buttonFinger >= 0 ? g_in.button : -1;
    }
    float line = ui::LineHeight(0.032f);
    for (int b = 0; b < B_COUNT; ++b) {
        float x0, y0, x1, y1;
        ButtonRect(b, x0, y0, x1, y1);
        ui::Rect(x0, y0, x1, y1, held == b ? 0xC0405060 : 0x90000000);
        const char* label = b == B_STRIKE ? TR("Удар", "Strike") : b == B_VIEW ? TR("Вид", "View") : TR("Выйти", "Leave");
        ui::Text((x0 + x1) / 2, y0 + (y1 - y0 - line) * 0.5f, label, 0.032f, 0xFFFFFFFF, ui::CENTER);
    }
    float W = ui::ScreenW(), H = ui::ScreenH();
    ui::Text(W * 0.5f, H * 0.93f,
             TR("Прицел: палец влево и вправо. Удар: «Удар», потом палец вниз и резко вверх. Выйти: держать.",
                "Aim: finger left and right. Strike: \"Strike\", then the finger down and quickly up. Leave: hold."),
             0.026f, 0xFFE1E1E1, ui::CENTER);
}

// The world goes: our table and the game at another's with it (the PC's OnGameShutdown). The owner of a table we played
// at is told: its POOL2 waited for our pad for good.
void OnWorldGone() {
    if (g_join.from != 0xFF) Send(OP_BUSY, g_join.from, 1);
    g_own = {};
    g_join = {};
    g_expectFrom = 0xFF;
    g_tables.clear();
    g_atTable = false, g_ourTurn = false;
}

void Clear() {
    if (g_join.from != 0xFF && FindPlayerPed && FindPlayerPed(-1)) JoinEnd();  // our camera, HUD and control back
    if (g_own.with != 0xFF && FindPlayerPed && FindPlayerPed(-1)) {  // the bar's opponent at our table again, its cue back
        ShowOpponent();
        CueBack();
    }
    g_own = {};
    g_join = {};
    g_expectFrom = 0xFF;
    if (FindPlayerPed && !OwnPool2())
        for (auto& [id, t] : g_tables) PutTableBack(t);
    g_tables.clear();
    g_atTable = false, g_ourTurn = false;
}

void OnPeerLeave(uint8_t id) {
    if (id == g_join.from) JoinEnd();
    if (id == g_own.with && g_own.on && !g_own.alone) OwnerAlone(false);
    else if (id == g_own.with && !g_own.on) g_own = {};
    if (id == g_expectFrom) g_expectFrom = 0xFF;
    if (auto it = g_tables.find(id); it != g_tables.end()) it->second.ms = 0;  // put back by TablesUpdate
}

bool Touch(int type, int id, float x, float y) {
    if (!g_atTable) return false;
    std::lock_guard<std::mutex> lock(g_in.mutex);
    if (type == 2) {  // down or moved
        if (id == g_in.buttonFinger || id == g_in.dragFinger) {
            if (id == g_in.dragFinger) g_in.dx += x - g_in.lastX, g_in.dy += y - g_in.lastY, g_in.lastX = x, g_in.lastY = y;
            return true;
        }
        if (y < ui::ScreenH() * 0.09f) return false;  // the top row: SA:COOP's own buttons
        int b = g_ourTurn ? ButtonAt(x, y) : -1;
        if (b >= 0 && g_in.buttonFinger < 0) {
            g_in.buttonFinger = id, g_in.button = b;
        } else if (g_in.dragFinger < 0) {
            g_in.dragFinger = id, g_in.lastX = x, g_in.lastY = y;
        }
        return true;  // the game's own controls take no touch at the table
    }
    if (type == 1) {
        if (id == g_in.buttonFinger) {
            if (g_in.button >= 0) g_in.tapUntil[kButtonPad[g_in.button]] = NowMs() + kTapMs;
            g_in.buttonFinger = -1, g_in.button = -1;
        }
        if (id == g_in.dragFinger) g_in.dragFinger = -1;
        return true;
    }
    return true;
}

void Expect(uint8_t owner) {
    g_expectFrom = owner;
    g_expectUntil = NowMs() + kExpectMs;
    LOGI("Pool for two: waiting for %s's bet", Name(owner).c_str());
}

void Forget() {
    if (g_join.from == 0xFF) g_expectFrom = 0xFF;
}

bool Playing() { return g_own.on || g_join.from != 0xFF || (g_expectFrom != 0xFF && NowMs() < g_expectUntil); }

bool AtOthersTable() { return g_join.from != 0xFF; }

bool Ask(uint8_t partner) {
    if (!Pool2() || Local(kTwoPlayers) == 1 || g_own.with != 0xFF) {
        Send(OP_FAIL, partner, Pool2() ? 0 : 1);  // it was told a game for two starts now
        return false;
    }
    g_own = {};
    g_own.with = partner;
    g_own.askUntil = NowMs() + kAskMs;
    chat::Add(Format(TR("%s принимает вызов. Сделайте ставку: проигравший отдаст её победителю.",
                        "%s takes the challenge. Make your bet: the loser gives it to the winner."),
                     Name(partner).c_str()),
              kSystem);
    LOGI("Pool for two asked of our table (%s)", Name(partner).c_str());
    return true;
}

bool Betting() { return g_own.with != 0xFF && !g_own.on && g_own.askUntil != 0; }

bool OwnerWatched(void* script) { return g_own.with != 0xFF && !g_own.alone && script && script == Pool2(); }

void OwnerBefore(void* script, uint16_t op, const uint8_t* ip) { g_own.ip = ip; }

int OwnerAnswer(void* script, uint16_t op) {
    const uint8_t* ip = g_own.ip;
    int32_t a0 = -1, a1 = -1;
    if (!ip || !game::ArgValue(script, ip, a0)) return -1;
    if (const uint8_t* next = game::NextArg(ip); op == 0x00E1 || op == 0x0737) game::ArgValue(script, next, a1);
    // IS_CHAR_HOLDING_OBJECT of the opponent and its cue: our copy of the second player holds it (HandCue)
    if (op == 0x0737) return g_own.cue >= 0 && a0 == g_own.opponent && a1 == g_own.cue ? 1 : -1;
    if (!g_own.on) {
        // the bet screen: our bet made (its accept, released now, would start a game with the bar's player): the second
        // pad's START comes right after it in POOL2's loop, and the game for two starts with that bet
        if (op == 0x0A52 && a0 == W_GO && Local(kStage) == 3 && g_own.askUntil && Field<uint8_t>(script, 0x115)) {
            g_own.accepted = true;
            return 0;
        }
        if (op == 0x00E1 && a0 == 1 && a1 == 12) return g_own.accepted ? 1 : -1;  // START on the second pad: it joins
        return -1;
    }
    if (!TheirTurn()) return -1;
    switch (op) {
        case 0x00E1: return a0 == 1 ? 0 : -1;  // IS_BUTTON_PRESSED on its pad: it plays by our widgets
        case 0x0A76: case 0x0A8D: case 0x0A90: return 0;  // HID_IMPLEMENTS, IS_HID_RELEASED, IS_HID_PRESSED: no controller
        case 0x0A51: {  // IS_WIDGET_PRESSED
            g_own.lastPressed = a0;
            bool stick = std::abs(g_own.pad[0]) > 8 || std::abs(g_own.pad[1]) > 8;
            if (a0 == W_DRAG) return Local(kShooting) == 1 ? (g_own.pulling ? 1 : 0) : (g_own.aimFrames > 0 ? 1 : 0);
            if (a0 == W_SPIN || a0 == W_BALL) return stick ? 1 : 0;
            return 0;
        }
        case 0x0A52:  // IS_WIDGET_RELEASED
            if (a0 == W_GO) return Released(0);
            if (a0 == W_VIEW) return Released(1);
            if (a0 == W_BACK) return Released(2);
            if (a0 == W_DRAG) {
                if (g_own.strike) {
                    g_own.strike = false, g_own.strikeFrame = Frame();
                    g_own.acc = g_own.pullMax = g_own.pullY = 0.0f;
                    return 1;
                }
                return g_own.strikeFrame == Frame() && Frame() ? 1 : 0;
            }
            return 0;
    }
    return -1;
}

void OwnerAfter(void* script, uint16_t op, const uint8_t* ip) {
    if (op == 0x00BA && g_own.on && !g_own.alone && ip) {  // PRINT_BIG: the first player won (PL_08), or the second (PL_09)
        char key[9] = {};
        if (ip[0] == 0x09 || ip[0] == 0x0F) memcpy(key, ip + 1, 8);
        else if (ip[0] == 0x0E) memcpy(key, ip + 2, std::min<int>(ip[1], 8));
        if (!strncasecmp(key, "PL_08", 6) || !strncasecmp(key, "PL_09", 6)) Won(key[4] == '9');
        return;
    }
    if (op != 0x0A5B || !TheirTurn() || !ip) return;  // GET_WIDGET_VALUE2: its drag's values
    int32_t widget = -1;
    if (!game::ArgValue(script, ip, widget)) return;
    const uint8_t* a = game::NextArg(ip);
    int32_t* outX = a ? game::ArgVar(script, a) : nullptr;
    int32_t* outY = a ? game::ArgVar(script, game::NextArg(a)) : nullptr;
    float lx = g_own.pad[0], ly = g_own.pad[1], x = 0.0f, y = 0.0f;
    if (widget == W_BALL) {  // the cue ball's place: as the stick's way (x / 128, y / -128) is made of it (x 0.01)
        x = lx / 1.28f, y = -ly / 1.28f;
    } else if (widget == W_DRAG && g_own.lastPressed == W_SPIN) {  // the spin: as the stick's way (x 5 / 128)
        x = lx * 5.0f / 128.0f, y = ly * 5.0f / 128.0f;
    } else if (widget == W_DRAG && Local(kShooting) == 1) {
        y = g_own.pullY, g_own.pullY = 0.0f;
    } else if (widget == W_DRAG) {
        x = g_own.aimX;
        if (g_own.aimFrames > 0) --g_own.aimFrames;
    } else {
        return;
    }
    if (outX) memcpy(outX, &x, 4);
    if (outY) memcpy(outY, &y, 4);
}

}  // namespace coop::pool
