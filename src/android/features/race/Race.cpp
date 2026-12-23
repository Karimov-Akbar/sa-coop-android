#include "features/race/Race.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <strings.h>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"

namespace coop::race {

std::function<std::string()> hostMission;
std::function<std::vector<uint8_t>()> sideHelpers;
std::function<bool()> storyRace;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { OP_STATE = 1, OP_DONE = 2, OP_WATCH = 3 };
constexpr uint64_t kQuietMs = 3000;  // the owner sends its state 4 times a second: its race is over there after this
constexpr uint32_t kSystem = 0xFFC8C8C8;
constexpr int kMatrix = 0x18, kModel = 0x32, kArea = 0x4B, kPedFlags = 0x585, kHealth = 0x6AC, kPedVehicle = 0x708, kSubclass = 0x738;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
void* const* g_active = nullptr;                   // CTheScripts::pActiveScripts
int32_t* (*LocalVar)(void*, uint32_t) = nullptr;  // CRunningScript::GetPointerToLocalVariable

// ---- the owner (the PC's OwnerUpdate): CPRACE keeps its racers in arrays of its mission locals and its route in three
// more. mainv1.scm's CPRACE has them 12 or 13 further on than the PC's (its count of the racers ahead of its player at
// 61@), lined up command by command with main.scm's (23.11.2026): its stage (7..10 the countdown, 11 and 12 the race, 13
// its player finished), the laps, the route's checkpoints (a lap), the racers, the player's index among them, a
// checkpoint's radii, the race checkpoint's type and size; arrays of 16 racers: the ped, the laps done, the next
// checkpoint and its place; the route: x, y, z (82 each)
constexpr int kStage = 62, kLaps = 237, kCheckpoints = 262, kRacers = 268, kPlayer = 454, kRadius = 334, kType = 218, kSize = 337,
              kAhead = 61, kRacerPed = 407, kRacerLaps = 285, kRacerNext = 269, kNextX = 343, kNextY = 359, kNextZ = 375,
              kRouteX = 466, kRouteY = 548, kRouteZ = 630, kRoute = 82;
constexpr uint64_t kStateMs = 250;
void* g_race = nullptr;  // our CPRACE now (Update)
int32_t Int(int n) { return *LocalVar(g_race, n); }
float Float(int n) {
    float f;
    memcpy(&f, LocalVar(g_race, n), 4);
    return f;
}

struct Joined {
    uint8_t from = 0xFF;
    uint64_t heardMs = 0;
    int place = 0, racers = 0, ownerPlace = 0, lap = 0, laps = 0;
    CVector next{};
    int checkpoint = -1, blip = -1;
    uint64_t carTryMs = 0;  // the host's story race: the last look for a car of our own (StoryCar)
} g_join;
struct Watch {
    uint8_t from = 0xFF;
    uint64_t heardMs = 0;
    int place = 0, racers = 0;
} g_watch;

CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : CVector{};
}
void* VehicleOf(void* ped) { return (Field<uint8_t>(ped, kPedFlags) & 1) ? Field<void*>(ped, kPedVehicle) : nullptr; }
float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

CVector Route(int i) { return {Float(kRouteX + i), Float(kRouteY + i), Float(kRouteZ + i)}; }

void* Cprace() {
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0x00))
        if (Field<uint8_t>(s, 0x12C) && !strncasecmp((const char*)s + 0x10, "cprace", 8)) return s;  // m_bIsMission
    return nullptr;
}

struct Progress {
    bool done = false;
    int laps = 0, next = 0;
    float dist = 0;
};
// CPRACE's rule (its racers' loop): who finished, then more laps, then a later checkpoint, then nearer to it
bool Ahead(const Progress& a, const Progress& b) {
    if (a.done != b.done) return a.done;
    if (a.laps != b.laps) return a.laps > b.laps;
    if (a.next != b.next) return a.next > b.next;
    return a.dist < b.dist;
}
bool RacerOf(int i, Progress& p) {
    void* ped = GetPed(Int(kRacerPed + i));
    if (!ped || Field<float>(ped, kHealth) <= 0.0f) return false;  // CPRACE leaves a dead one out too
    p.laps = Int(kRacerLaps + i), p.next = Int(kRacerNext + i);
    p.done = p.laps >= Int(kLaps) || Float(kNextZ + i) == 99999.0f;  // a finished one's mark
    p.dist = Dist(Pos(ped), CVector{Float(kNextX + i), Float(kNextY + i), Float(kNextZ + i)});
    return true;
}

struct Owner {
    Progress them;      // that player's run
    bool racing = false;
    bool told = false;  // its end said
    uint64_t sentMs = 0;
};
std::map<uint8_t, Owner> g_own;  // who races in ours

void SendDone(uint8_t with, Owner& o, uint8_t place, uint8_t racers, bool finished) {
    Writer w(proto::G_RACE);
    w.U8(OP_DONE), w.U8(with), w.U8(place), w.U8(racers), w.U8(finished ? 1 : 0);
    net::Net().Send(proto::CH_RELIABLE, w);
    o.told = true;
    LOGI("Race for two: %s %s, place %u of %u", net::Net().PeerName(with).c_str(), finished ? "finished" : "stopped", place, racers);
}

// the places now: that player's and ours among the racers and those who race with us
void Places(const Owner& o, int& theirs, int& ours, int& racers) {
    int n = std::clamp(Int(kRacers), 0, 16), me = Int(kPlayer);
    Progress own;
    bool haveOwn = me >= 0 && me < n && RacerOf(me, own);
    theirs = ours = 1, racers = n + (int)g_own.size();
    for (int i = 0; i < n; ++i) {
        Progress p;
        if (!RacerOf(i, p)) continue;
        if (Ahead(p, o.them)) ++theirs;
        if (i != me && haveOwn && Ahead(p, own)) ++ours;
    }
    for (auto& [id, other] : g_own) {
        if (&other != &o && Ahead(other.them, o.them)) ++theirs;
        if (haveOwn && Ahead(other.them, own)) ++ours;
    }
}

// Cesar's races are the story's (CESAR and BCESAR launch CPRACE as they launch his missions): everyone by the host at its
// countdown races too (the PC's StoryRacers, #139); the mission's own result is still the host's race
std::vector<uint8_t> StoryRacers() {
    std::vector<uint8_t> out;
    void* me = FindPlayerPed(-1);
    if (!storyRace || !storyRace() || !me) return out;
    bool countdown = Int(kStage) < 11;
    for (auto& [id, peer] : net::Net().Peers()) {
        if (id == net::Net().MyId()) continue;
        int h = players::HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        bool near = ped && Field<int8_t>(ped, kArea) == Field<int8_t>(me, kArea) && Dist(Pos(ped), Pos(me)) < 150.0f;
        if (g_own.count(id) || (countdown && near)) out.push_back(id);
    }
    return out;
}

void OwnerRun(uint8_t with, Owner& o) {
    int h = players::HandleOf(with);
    void* ped = h >= 0 ? GetPed(h) : nullptr;
    if (!ped) return;
    int stage = Int(kStage), count = Int(kCheckpoints), laps = Int(kLaps);
    if (stage < 7 || count <= 0 || count > kRoute || laps <= 0) return;
    Progress& t = o.them;
    CVector at = Pos(ped);
    if (stage < 11) {
        t = {};  // the countdown: from the start line
    } else if (!t.done && !o.told) {
        o.racing = true;
        CVector next = Route(t.next);
        if (std::fabs(at.x - next.x) < Float(kRadius) && std::fabs(at.y - next.y) < Float(kRadius + 1) &&
            std::fabs(at.z - next.z) < Float(kRadius + 2)) {
            if (++t.next >= count) t.next = 0, ++t.laps;  // as CPRACE does for its racers
            if (t.laps >= laps) {
                int done = 1, n = std::clamp(Int(kRacers), 0, 16);  // the ones that finished before it
                for (int i = 0; i < n; ++i)
                    if (Progress p; RacerOf(i, p) && p.done) ++done;
                for (auto& [id, other] : g_own) done += &other != &o && other.them.done;
                t.done = true;
                SendDone(with, o, (uint8_t)done, (uint8_t)(n + (int)g_own.size()), true);
                return;
            }
        }
    }
    if (o.told || NowMs() - o.sentMs < kStateMs) return;
    o.sentMs = NowMs();
    t.dist = Dist(at, Route(t.next));
    int theirs, ours, racers;
    Places(o, theirs, ours, racers);
    bool last = t.laps == laps - 1 && t.next == count - 1;  // its next one is the finish
    CVector next = Route(t.next), after = Route((t.next + 1) % count);
    Writer w(proto::G_RACE);
    w.U8(OP_STATE), w.U8(with), w.U8((uint8_t)theirs), w.U8((uint8_t)racers), w.U8((uint8_t)ours);
    w.U8((uint8_t)std::min(t.laps + 1, laps)), w.U8((uint8_t)laps);
    w.Vec({next.x, next.y, next.z}), w.Vec({after.x, after.y, after.z});
    w.U8(last ? 1 : (uint8_t)std::clamp(Int(kType), 0, 8)), w.F32(last ? 6.0f : Float(kSize));
    net::Net().Send(proto::CH_STATE, w);
}

void OwnerUpdate() {
    g_race = LocalVar ? Cprace() : nullptr;
    std::vector<uint8_t> helpers;
    if (g_race) {
        std::vector<uint8_t> side = sideHelpers ? sideHelpers() : std::vector<uint8_t>{};
        helpers = !side.empty() ? side : StoryRacers();
    }
    for (auto it = g_own.begin(); it != g_own.end();) {  // its end, or that player left it
        if (std::find(helpers.begin(), helpers.end(), it->first) != helpers.end()) {
            ++it;
            continue;
        }
        if (g_race && it->second.racing && !it->second.told) {
            int theirs, ours, racers;
            Places(it->second, theirs, ours, racers);
            SendDone(it->first, it->second, (uint8_t)theirs, (uint8_t)racers, false);
        }
        it = g_own.erase(it);
    }
    for (uint8_t with : helpers) {
        if (!g_own.count(with)) LOGI("Race for two with %s", net::Net().PeerName(with).c_str());
        OwnerRun(with, g_own[with]);
    }
}

// our race for the other player riding with us or near us without racing itself: our place as our screen shows it,
// twice a second
uint64_t g_watchSentMs = 0;
void SendWatch() {
    int stage = g_race ? Int(kStage) : 0, racers = g_race ? Int(kRacers) : 0;
    if (!g_race || stage < 11 || stage > 13 || racers < 2 || racers > 16 || NowMs() - g_watchSentMs < 500) return;
    g_watchSentMs = NowMs();
    Writer w(proto::G_RACE);
    w.U8(OP_WATCH), w.U8(0xFF), w.U8((uint8_t)std::clamp(Int(kAhead) + 1, 1, racers)), w.U8((uint8_t)racers);
    net::Net().Send(proto::CH_STATE, w);
}

void Unmark() {
    if (g_join.checkpoint != -1) Cmd(0x06D6).I(g_join.checkpoint).Run();  // DELETE_CHECKPOINT
    if (g_join.blip != -1) Cmd(0x0164).I(g_join.blip).Run(), game::radar::Forget(g_join.blip);  // REMOVE_BLIP
    g_join.checkpoint = g_join.blip = -1;
}
void JoinEnd() {
    if (g_join.from == 0xFF) return;
    if (FindPlayerPed && FindPlayerPed(-1)) Unmark();
    g_join = {};
}

// The host's story race: a car like the host's beside us while its car stands at the start (CPRACE seats CJ a moment
// after it starts and moves the car to its grid, which brings us over on foot: CS_FOLLOW). Its passenger, or right by
// its car: aside first. Once the host drives off, one on foot watches.
void StoryCar() {
    auto& s = net::Net();
    if (g_join.from != s.HostId() || !hostMission || strcasecmp(hostMission().c_str(), "cprace") || NowMs() - g_join.carTryMs < 1000)
        return;
    g_join.carTryMs = NowMs();
    int hh = players::HandleOf(s.HostId());
    void* host = hh >= 0 ? GetPed(hh) : nullptr;
    void* me = FindPlayerPed(-1);
    if (!host || !me || Field<float>(me, kHealth) <= 0.0f) return;
    void* hv = VehicleOf(host);
    void* mine = VehicleOf(me);
    if (!hv || (mine && mine != hv)) return;
    float speed = 0.0f;
    Cmd(0x02E3).I(GetVehicleRef(hv)).Out(&speed).Run();  // GET_CAR_SPEED
    CVector hp = Pos(hv), mp = Pos(me);
    if (speed > 1.0f || Dist(hp, mp) > 60.0f) return;
    if (mine || Dist(hp, mp) < 3.0f) {
        auto* m = Field<uint8_t*>(hv, kMatrix);
        float heading = m ? std::atan2(-*(float*)(m + 0x10), *(float*)(m + 0x14)) : 0.0f;  // the car's: its forward at 0x10
        int rank = 0;  // the right hand of the car, its left, behind it
        for (auto& [id, peer] : s.Peers()) rank += id != s.HostId() && id < s.MyId();
        float a = heading + (rank == 1 ? 3.14159265f : rank >= 2 ? -1.5707963f : 0.0f);
        int h = GetPedRef(me);
        if (mine) Cmd(0x0362).I(h).F(mp.x).F(mp.y).F(mp.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        players::MoveTo(hp.x + std::cos(a) * 3.5f, hp.y + std::sin(a) * 3.5f, Pos(host).z - 1.0f, Field<int8_t>(host, kArea));
        LOGI("The host's story race: beside the host's car for one of our own");
        return;
    }
    int type = Field<int32_t>(hv, kSubclass);
    if (type != 0 && type != 1 && type != 2 && type != 9 && type != 10) return;  // AUTOMOBILE, MTRUCK, QUAD, BIKE, BMX
    int model = Field<uint16_t>(hv, kModel), car = players::CarBeside(model);
    if (car < 0) return;
    Cmd(0x036A).I(GetPedRef(me)).I(car).Run();  // WARP_CHAR_INTO_CAR
    Cmd(0x01C3).I(car).Run();                   // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary car from now on
    LOGI("The host's story race: a car like the host's for us (model %d)", model);
}

void ReadState(uint8_t from, Reader& r) {
    int place = r.U8(), racers = r.U8(), ownerPlace = r.U8(), lap = r.U8(), laps = r.U8();
    Vec3 n = r.Vec(), a = r.Vec();
    int type = r.U8();
    float size = r.F32();
    if (!r.Ok() || !std::isfinite(n.x) || !std::isfinite(n.y) || !std::isfinite(n.z) || !std::isfinite(a.x) || !std::isfinite(a.y) ||
        !std::isfinite(a.z) || !std::isfinite(size) || size <= 0.0f || size > 50.0f || type > 8 || racers > 19)
        return;
    if (g_join.from != from) {
        JoinEnd();
        g_join.from = from;
        chat::Add(TR("Гонка вдвоём. Вы тоже участвуете. Ваше место показано справа.",
                     "A race for two. You are racing too. Your place is shown on the right."),
                  kSystem);
        LOGI("Race for two at %s's race", net::Net().PeerName(from).c_str());
    }
    g_join.heardMs = NowMs();
    g_join.place = place, g_join.racers = racers, g_join.ownerPlace = ownerPlace, g_join.lap = lap, g_join.laps = laps;
    CVector next{n.x, n.y, n.z};
    if (g_join.checkpoint != -1 && Dist(next, g_join.next) < 0.5f) return;
    Unmark();  // our next checkpoint moved on
    g_join.next = next;
    Cmd(0x06D5).I(type).F(n.x).F(n.y).F(n.z).F(a.x).F(a.y).F(a.z).F(size).Out(&g_join.checkpoint).Run();  // CREATE_CHECKPOINT
    Cmd(0x018A).F(n.x).F(n.y).F(n.z).Out(&g_join.blip).Run();  // ADD_BLIP_FOR_COORD
    game::radar::Mine(g_join.blip);  // the other racer's route: into no save of ours
}

// "2-е место из 5": Russian puts the ending after the number
std::string Place(int place, int of) { return Format(TR("%d-е место из %d", "place %d of %d"), place, of); }

void ReadWatch(uint8_t from, Reader& r) {
    int place = r.U8(), racers = r.U8();
    if (!r.Ok() || racers < 2 || racers > 16 || place < 1 || place > racers || g_join.from == from) return;  // racing ourselves
    int h = players::HandleOf(from);
    void* ped = h >= 0 ? GetPed(h) : nullptr;
    void* me = FindPlayerPed(-1);
    if (!ped || !me || Field<int8_t>(ped, kArea) != Field<int8_t>(me, kArea) || Dist(Pos(ped), Pos(me)) > 150.0f) return;  // elsewhere
    if (g_watch.from != from) LOGI("Watching %s's race", net::Net().PeerName(from).c_str());
    g_watch = {from, NowMs(), place, racers};
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    auto& s = net::Net();
    if (!r.Ok() || (to != s.MyId() && to != 0xFF) || from == s.MyId() || !FindPlayerPed(-1)) return;
    if (op == OP_WATCH) return ReadWatch(from, r);
    if (to != s.MyId()) return;
    if (op == OP_STATE) return ReadState(from, r);
    if (op != OP_DONE || from != g_join.from) return;
    int place = r.U8(), racers = r.U8();
    bool finished = r.U8() != 0;
    if (!r.Ok()) return;
    chat::Add(Format(finished ? TR("Финиш: %s.", "Finish: %s.") : TR("Гонка окончена: %s.", "The race is over: %s."), Place(place, racers).c_str()),
              kSystem);
    LOGI("Race for two: %s, place %d of %d", finished ? "finished" : "over", place, racers);
    JoinEnd();
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    LocalVar = game::Fn<int32_t* (*)(void*, uint32_t)>("_ZN14CRunningScript25GetPointerToLocalVariableEj");
    if (!g_active) LocalVar = nullptr;
    net::Net().SetHandler(proto::G_RACE, Handle);
}

void Update() {
    if (!net::Net().Online() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    OwnerUpdate();
    SendWatch();
    StoryCar();
    if (g_join.from != 0xFF && NowMs() - g_join.heardMs > kQuietMs) JoinEnd();  // its race is over there
    if (g_watch.from != 0xFF && NowMs() - g_watch.heardMs > 2000) g_watch = {};
}

void Draw() {
    if (!net::Net().Online() || (g_join.from == 0xFF && g_watch.from == 0xFF)) return;
    struct Row {
        std::string label, value;
        uint32_t colour;
    };
    std::vector<Row> rows;
    if (g_join.from == 0xFF) {  // the place of the one we ride with
        rows.push_back({Format(TR("Место игрока %s", "%s's place"), net::Net().PeerName(g_watch.from).c_str()),
                        Format("%d/%d", g_watch.place, g_watch.racers), 0xFFE2C063});
    } else {
        if (!g_join.racers) return;
        rows.push_back({TR("Место", "Place"), Format("%d/%d", g_join.place, g_join.racers), 0xFFE2C063});
        if (g_join.laps > 1) rows.push_back({TR("Круг", "Lap"), Format("%d/%d", g_join.lap, g_join.laps), 0xFFFFFFFF});
        rows.push_back({net::Net().PeerName(g_join.from), Format("%d/%d", g_join.ownerPlace, g_join.racers), 0xFFB4C8DC});
    }
    // Where and how the game shows a race of our own (its race board's widget, the timers' place at the top middle): a
    // dark band each, the label left and the value right, under the host's timers when they show too (ui::BandsTop). At
    // the right edge by the middle before, the lines stood under the buttons of the car we race in (28.11, by the
    // game's layout).
    float W = ui::ScreenW(), H = ui::ScreenH(), size = 0.034f, step = ui::LineHeight(size) * 1.25f;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (!ui::GameWidget(ui::kRaceWidget, x0, y0, x1, y1) || x1 - x0 < W * 0.1f) x0 = W * 0.5f - H * 0.21f, x1 = W * 0.5f + H * 0.21f, y0 = 0;
    float y = ui::BandsTop(std::max(y0, H * 0.1f)), top = y;
    for (const Row& r : rows) {
        ui::Rect(x0, y - step * 0.1f, x1, y + step * 0.9f, 0xB0000000);
        // a long nickname smaller, inside the band before its value
        float room = (x1 - x0) - ui::TextWidth(r.value, size) - H * 0.05f, wide = ui::TextWidth(r.label, size);
        ui::Text(x0 + H * 0.015f, y, r.label, wide > room && wide > 0.0f ? size * std::max(0.5f, room / wide) : size, r.colour);
        ui::Text(x1 - H * 0.015f, y, r.value, size, 0xFF5D8EBE, ui::RIGHT);
        y += step;
    }
    ui::Reserve(x0, top - step * 0.1f, x1, y);  // the chat wraps its lines before them
    ui::BandsUsed(y);
}

// The world goes: the race's checkpoints and blips with it (the PC's OnGameShutdown)
void OnWorldGone() {
    g_join = {};
    g_own.clear();
    g_watch = {};
}

void Clear() {
    JoinEnd();
    g_watch = {};
    g_own.clear();
}

}  // namespace coop::race
