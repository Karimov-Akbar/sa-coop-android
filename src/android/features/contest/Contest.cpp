#include "features/contest/Contest.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <strings.h>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"

namespace coop::contest {

std::function<bool()> hostOnMission, sideJoined;
std::function<void(uint8_t)> poolExpect;
std::function<void()> poolForget;
std::function<bool()> poolPlaying;
std::function<bool()> poolLeaves;
std::function<bool(uint8_t)> poolAsk;
std::function<bool()> poolBetting;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { OP_CALL = 1, OP_ACCEPT = 2, OP_DECLINE = 3, OP_STATE = 4, OP_CANCEL = 5 };
enum : uint8_t { BASKET = 1, POOL, BLACKJACK, ROULETTE, WHEEL, DANCE, LOWRIDER, KICKSTART, BLOODRING, RACE, TRIATHLON, KINDS };
enum : uint8_t { WAITING = 0, PLAYING = 1, DONE = 2 };
enum : uint8_t { WHY_NO = 0, WHY_BUSY = 1, WHY_LATE = 2, WHY_MISSION = 3, WHY_TAKEN = 4, WHY_TOGETHER = 5 };
enum class Metric { POINTS, MONEY, TIME };

constexpr uint64_t kCallMs = 20000, kAnswerMs = 20000, kStartMs = 180000, kResultMs = 10000;
constexpr uint32_t kSystem = 0xFFC8C8C8;
// The PC's globals in the phone's mainv1.scm (byte offsets; tools/scm_map.py, each with as many uses as the PC's):
// basketball's points $7696, the dance's $21184, the lowrider contest's $4072, Kickstart's $33048; the casino tables in
// use $36868 (blackjack), $37760 (wheel), $13956 (roulette plays); CPRACE's race $1408 and clock $27840
constexpr uint32_t kBasketPoints = 13244, kDancePoints = 26720, kLowPoints = 4104, kKickPoints = 38516;
constexpr uint32_t kBlackjackTable = 42296, kWheelTable = 43188, kRoulettePlays = 19492;
constexpr uint32_t kRaceIndex = 1404, kRaceClock = 33308;
constexpr uint32_t kTriathlonIndex = 12792;  // TRIA's which one, the PC's $7248
// The missions' locals on the phone (the same commands lined up, 22.11.2026): CPRACE's stage 49@ is 62@ there (13 on:
// over the line), its racers 256@ 268@ (1: against the clock), its place 450@ 60@; BLOOD's 91@ (1 won) 99@
constexpr int kRaceStage = 62, kRaceRacers = 268, kRacePlace = 60, kBloodWon = 99;
// TRIA's start (game ms) 767@ and place 942@ are 775@ and 950@ there (23.11.2026)
constexpr int kTriStart = 775, kTriPlace = 950;
constexpr int kScriptSpaceSize = 339000;
constexpr int kMatrix = 0x18, kArea = 0x4B, kRotation = 0x6C4;

uint8_t* g_space = nullptr;
const int32_t* g_mainSize = nullptr;
void* const* g_active = nullptr;
const int32_t* g_locals = nullptr;  // CTheScripts::LocalVariablesForCurrentMission
const uint32_t* g_timeMs = nullptr;
const uint32_t* g_clockVar = nullptr;  // CUserDisplay::OnscnTimer's clock: its variable, 0 while none shows
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;

int32_t Global(uint32_t off) { return g_space ? Field<int32_t>(g_space, (int)off) : 0; }
int32_t Local(int n) { return g_locals ? g_locals[n] : 0; }
uint32_t GameMs() { return g_timeMs ? *g_timeMs : 0; }
bool Named(void* script, const char* name) { return script && !strncasecmp((const char*)script + 0x10, name, 8); }
int32_t Money() {
    int32_t money = 0;
    Cmd(0x010B).I(0).Out(&money).Run();  // STORE_SCORE
    return money;
}
// our own mission (its code in the mission block past main.scm), null for none
void* RunningMission() {
    if (!g_space || !g_mainSize || !g_active) return nullptr;
    for (void* s = *g_active; s; s = Field<void*>(s, 0)) {
        uint8_t* ip = Field<uint8_t*>(s, 0x20);
        if (ip >= g_space + *g_mainSize && ip < g_space + kScriptSpaceSize) return s;
    }
    return nullptr;
}

Metric MetricOf(uint8_t kind) {
    switch (kind) {
        case POOL: case BLACKJACK: case ROULETTE: case WHEEL: return Metric::MONEY;
        case BLOODRING: case RACE: case TRIATHLON: return Metric::TIME;
        default: return Metric::POINTS;
    }
}
// pool: the phone plays second at another's table and offers its own (features/pool)
bool OnThePhone(uint8_t kind) { return kind != POOL || (poolExpect && poolPlaying); }

std::string KindName(uint8_t kind, int32_t variant) {
    switch (kind) {
        case BASKET: return TR("баскетбол", "basketball");
        case POOL: return TR("бильярд", "pool");
        case BLACKJACK: return TR("блэкджек", "blackjack");
        case ROULETTE: return TR("рулетка", "roulette");
        case WHEEL: return TR("колесо фортуны", "wheel of fortune");
        case DANCE: return TR("танцы", "dancing");
        case LOWRIDER: return TR("лоурайдеры", "lowriders");
        case KICKSTART: return "Kickstart";
        case BLOODRING: return "Blood Ring";
        case RACE: return variant == 25 ? "8-Track" : variant == 26 ? "Dirt Track" : TR("гонка", "race");
        case TRIATHLON:
            return variant == 2 ? TR("Beat the Cock! в Ред-Каунти", "Beat the Cock! in Red County")
                                : TR("Beat the Cock! в Лос-Сантосе", "Beat the Cock! in Los Santos");
    }
    return "?";
}

// what the one who said yes is to do (the phone's basketball starts its points challenge at the player's own touch)
std::string HowTo(uint8_t kind, const std::string& caller) {
    switch (kind) {
        case BASKET:
            return TR("Возьмите мяч на баскетбольной площадке, и испытание на очки начнётся само.",
                      "Take the ball on a basketball court and the points challenge will start.");
        case BLACKJACK: case ROULETTE: case WHEEL:
            return TR("Сядьте за такой же стол в казино. В счёт идёт то, что вы выиграете или проиграете.",
                      "Sit at the same kind of casino table. What you win or lose there counts.");
        case DANCE: return TR("Потанцуйте в любом клубе. В счёт идут очки.", "Dance in any club. Your points count.");
        case LOWRIDER: return TR("Выступите на встрече лоурайдеров. В счёт идут очки.", "Compete at the lowrider meet. Your points count.");
        case KICKSTART: return TR("Пройдите Kickstart на стадионе. В счёт идут очки.", "Play Kickstart at the stadium. Your points count.");
        case BLOODRING: return TR("Пройдите Blood Ring на стадионе. В счёт идёт время до победы.",
                                  "Play Blood Ring at the stadium. Your time to win counts.");
        case TRIATHLON: return TR("Начните тот же триатлон. В счёт идёт время.", "Start the same triathlon. Your time counts.");
        case POOL:
            return Format(TR("Партия вдвоём за столом игрока %s начнётся, как только он сделает ставку.",
                             "The game for two at %s's table will start once they place the bet."),
                          caller.c_str());
        case RACE:
            return Format(TR("Начните ту же гонку с того же места, что и игрок %s. В счёт идёт время.",
                             "Start the same race from the same place as %s. Your time counts."),
                          caller.c_str());
    }
    return "";
}

struct Result {
    uint8_t state = WAITING;
    bool ok = false;    // TIME: over the line (Blood Ring: won)
    int32_t value = 0;  // points, money won (lost: below 0), ms
    int32_t place = 0;  // a race's
};

struct Run {  // our player plays a contest's activity, from its start to its end
    uint8_t kind = 0;
    int32_t variant = 0;
    uint32_t gameStart = 0;  // GameMs at its start; Blood Ring's GO (its clock shown) when seen
    bool clockSeen = false;
    int32_t moneyStart = 0;
    bool moneyMoved = false;  // a table game with no bet made does not count
    bool finished = false;    // TIME: over the line
    int32_t value = 0, place = 0;
    uint64_t callUntil = 0;  // its challenge can be made until then
    bool bound = false;      // the contest's
} g_run;

enum class Phase { OFF, CALLING, CALLED, ON };
struct Contest {
    Phase phase = Phase::OFF;
    uint8_t with = 0xFF;  // the other player (CALLING: none yet)
    uint8_t kind = 0;
    int32_t variant = 0;
    uint64_t until = 0;  // CALLING, CALLED: the answer's time; ON: our run's start's
    int declines = 0;    // CALLING: the other players who said no
    Result me, them;
    uint64_t sentMs = 0;
    int32_t sentValue = INT32_MIN;
    uint8_t sentState = 0xFF;
} g_c;

struct Board {
    std::string title, me, them, themName;
    bool meLeads = false, themLeads = false;
    int verdict = 0;  // 1 we won, -1 the other one did, 2 a draw
} g_result;
uint64_t g_resultUntil = 0;

bool StoryRuns() { return !net::Net().IsHost() && hostOnMission && hostOnMission(); }
std::string Who(uint8_t id) { return net::Net().PeerName(id); }
// "игрока %s" with one other player, "других игроков" with more
std::string Others() {
    auto& s = net::Net();
    if (s.Peers().size() == 2)
        for (auto& [id, peer] : s.Peers())
            if (id != s.MyId()) return Format(TR("игрока %s", "%s"), Who(id).c_str());
    return TR("других игроков", "the other players");
}
size_t OthersCount() { return net::Net().Peers().size() > 0 ? net::Net().Peers().size() - 1 : 0; }

void Send(uint8_t op, uint8_t to, uint8_t why = WHY_NO) {
    Writer w(proto::G_CONTEST);
    w.U8(op);
    w.U8(to);
    w.U8(g_c.kind);
    w.I32(g_c.variant);
    w.U8(g_c.me.state);
    w.U8(g_c.me.ok);
    w.I32(g_c.me.value);
    w.I32(g_c.me.place);
    w.U8(why);
    net::Net().Send(proto::CH_RELIABLE, w);
}
void SendEmpty(uint8_t op, uint8_t to, uint8_t kind, int32_t variant, uint8_t why) {  // our own contest's fields are not this one's
    Writer w(proto::G_CONTEST);
    w.U8(op), w.U8(to), w.U8(kind), w.I32(variant), w.U8(0), w.U8(0), w.I32(0), w.I32(0), w.U8(why);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// The activity our game plays now (0: none) and its variant (the race): its own, never a story's, and none while it
// takes part in another's joint activity (its game runs nothing of it)
uint8_t Playing(int32_t& variant) {
    variant = 0;
    if (StoryRuns() || (sideJoined && sideJoined())) return 0;
    void* mission = RunningMission();
    if (mission) {
        if (Named(mission, "pool2")) return POOL;
        if (Named(mission, "kicksta")) return KICKSTART;
        if (Named(mission, "blood")) return BLOODRING;
        if (Named(mission, "cprace")) return variant = Global(kRaceIndex), RACE;
        if (Named(mission, "tria")) return variant = Global(kTriathlonIndex), TRIATHLON;
    }
    bool meet = mission && Named(mission, "lowr");
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0)) {
        if (Named(s, "bbchal")) return BASKET;
        if (meet && Named(s, "lowgame")) return LOWRIDER;
        if (!mission && Named(s, "dance")) return DANCE;
        if (Named(s, "blackj") && Global(kBlackjackTable)) return BLACKJACK;
        if (Named(s, "roulete") && Global(kRoulettePlays)) return ROULETTE;
        if (Named(s, "wof") && Global(kWheelTable)) return WHEEL;
    }
    return 0;
}

Result RunResult(uint8_t state) {  // the run's result so far (the last points seen stay when its thread is gone)
    Result r;
    r.state = state;
    r.ok = MetricOf(g_run.kind) != Metric::TIME || g_run.finished;
    r.value = g_run.value;
    r.place = g_run.place;
    return r;
}

std::string ValueText(uint8_t kind, const Result& r) {
    switch (MetricOf(kind)) {
        case Metric::MONEY: return r.value >= 0 ? Format("+$%d", r.value) : Format("-$%d", -r.value);
        case Metric::TIME: {
            if (!r.ok) return TR("без результата", "no result");
            int t = r.value / 100;  // tenths
            std::string s = Format("%d:%02d.%d", t / 600, t / 10 % 60, t % 10);
            if (r.place > 0) s += Format(TR(" (%d-е место)", " (place %d)"), r.place);
            return s;
        }
        default: return std::to_string(r.value);
    }
}

int Compare(uint8_t kind, const Result& a, const Result& b) {  // > 0: a is better
    if (MetricOf(kind) == Metric::TIME) {
        if (a.ok != b.ok) return a.ok ? 1 : -1;
        if (!a.ok) return 0;
        return a.value < b.value ? 1 : a.value > b.value ? -1 : 0;
    }
    return a.value > b.value ? 1 : a.value < b.value ? -1 : 0;
}

void Reset() {
    if (g_c.kind == POOL && poolForget) poolForget();  // a game for two that has not begun is off with it
    g_run.bound = false;
    g_c = {};
}

void Settle() {
    std::string name = Who(g_c.with), kind = KindName(g_c.kind, g_c.variant);
    int c = Compare(g_c.kind, g_c.me, g_c.them);
    std::string verdict = c > 0 ? TR("побеждаете вы", "you win") : c < 0 ? Format(TR("побеждает %s", "%s wins"), name.c_str())
                                                                        : TR("ничья", "a draw");
    std::string scores = Format(TR("Вы: %s, %s: %s.", "You: %s, %s: %s."), ValueText(g_c.kind, g_c.me).c_str(), name.c_str(),
                                ValueText(g_c.kind, g_c.them).c_str());
    chat::Add(Format(TR("Соревнование (%s): %s. %s", "Contest (%s): %s. %s"), kind.c_str(), verdict.c_str(), scores.c_str()), kSystem);
    g_result = {kind, ValueText(g_c.kind, g_c.me), ValueText(g_c.kind, g_c.them), name, c > 0, c < 0, c > 0 ? 1 : c < 0 ? -1 : 2};
    g_resultUntil = NowMs() + kResultMs;
    LOGI("Contest %u with %s over: ours %d (%d), theirs %d (%d), %s", g_c.kind, name.c_str(), g_c.me.value, g_c.me.ok, g_c.them.value,
         g_c.them.ok, c > 0 ? "we won" : c < 0 ? "they won" : "a draw");
    Reset();
}

// our run's state to the other, on a change and twice a second while it goes on (its board shows our points)
void SendState(bool force) {
    if (g_c.phase != Phase::ON) return;
    uint64_t now = NowMs();
    bool changed = g_c.me.state != g_c.sentState || (g_c.me.value != g_c.sentValue && now - g_c.sentMs >= 500);
    if (!force && !changed) return;
    g_c.sentState = g_c.me.state, g_c.sentValue = g_c.me.value, g_c.sentMs = now;
    Send(OP_STATE, g_c.with);
    if (g_c.me.state == DONE && g_c.them.state == DONE) Settle();
}

void Cancel(uint8_t why, const std::string& line) {
    if (g_c.phase == Phase::ON || g_c.phase == Phase::CALLED) Send(g_c.phase == Phase::ON ? OP_CANCEL : OP_DECLINE, g_c.with, why);
    if (!line.empty()) chat::Add(line, kSystem);
    LOGI("Contest %u called off (%u)", g_c.kind, why);
    Reset();
}

void StartRun(uint8_t kind, int32_t variant) {
    g_run = {};
    g_run.kind = kind, g_run.variant = variant;
    g_run.gameStart = GameMs();
    g_run.moneyStart = Money();
    g_run.callUntil = g_c.phase == Phase::OFF && OthersCount() ? NowMs() + kCallMs : 0;
    LOGI("Contest activity %u (%d) started", kind, variant);
    if (g_run.callUntil)
        chat::Add(Format(TR("Соревнование: %s. Вызвать %s можно в окне SA:COOP.",
                            "Contest: %s. You can challenge %s in the SA:COOP window."),
                         KindName(kind, variant).c_str(), Others().c_str()),
                  kSystem);
    // another race or triathlon than the contest's
    if (g_c.phase == Phase::ON && g_c.kind == kind && g_c.me.state == WAITING && variant != g_c.variant)
        chat::Add(Format(kind == TRIATHLON ? TR("Это другой триатлон. Вам нужен тот же, что у игрока %s.",
                                                "This is a different triathlon. You need the same one as %s.")
                                           : TR("Это другая гонка. Вам нужна та же, что у игрока %s.",
                                                "This is a different race. You need the same one as %s."),
                         Who(g_c.with).c_str()),
                  kSystem);
}

// The run on now is the contest's: begun after the yes, or under way at it. Not our pool table that is being left for the
// caller's; one that stays after all (the caller has no table to offer) counts from then on
void Bind() {
    if (g_c.phase != Phase::ON || g_c.me.state != WAITING || g_run.bound || g_run.kind != g_c.kind || g_run.variant != g_c.variant ||
        (g_run.kind == POOL && poolLeaves && poolLeaves()))
        return;
    g_run.bound = true;
    g_c.me = RunResult(PLAYING);
    SendState(true);
}

void UpdateRun() {
    int32_t money = Money();
    if (money != g_run.moneyStart) g_run.moneyMoved = true;
    switch (g_run.kind) {
        case BASKET: g_run.value = Global(kBasketPoints); break;
        case DANCE: g_run.value = Global(kDancePoints); break;
        case LOWRIDER: g_run.value = Global(kLowPoints); break;
        case KICKSTART: g_run.value = Global(kKickPoints); break;
        case POOL: case BLACKJACK: case ROULETTE: case WHEEL: g_run.value = money - g_run.moneyStart; break;
        case RACE:
            if (!g_run.finished && Local(kRaceStage) >= 13) {
                g_run.finished = true;
                g_run.place = Local(kRacePlace);
                g_run.value = Local(kRaceRacers) == 1 ? Global(kRaceClock) : (int32_t)(GameMs() - (uint32_t)Global(kRaceClock));
                LOGI("Contest race %d: over the line in %d ms, place %d", g_run.variant, g_run.value, g_run.place);
            }
            break;
        case BLOODRING:
            if (!g_run.clockSeen && g_clockVar && *g_clockVar) g_run.gameStart = GameMs(), g_run.clockSeen = true;  // its GO
            if (!g_run.finished && Local(kBloodWon) == 1) {
                g_run.finished = true;
                g_run.value = (int32_t)(GameMs() - g_run.gameStart);
                LOGI("Contest Blood Ring won in %d ms", g_run.value);
            }
            break;
        default: break;
    }
    if (g_run.bound) {
        g_c.me = RunResult(PLAYING);
        SendState(false);
    }
}

void EndRun() {
    LOGI("Contest activity %u ended: %d", g_run.kind, g_run.value);
    if (g_run.bound && g_c.phase != Phase::OFF) {
        if (MetricOf(g_run.kind) == Metric::MONEY && !g_run.moneyMoved) {  // left with no bet made: the next one counts
            g_c.me = {};
            g_c.until = NowMs() + kStartMs;
            if (g_c.phase == Phase::ON) {
                SendState(true);
                chat::Add(TR("Эта игра не считается: ставок не было.", "This game does not count: there were no bets."), kSystem);
            }
        } else {
            g_c.me = RunResult(DONE);
            SendState(true);
        }
    }
    g_run = {};
}

void Track() {
    int32_t variant = 0;
    uint8_t kind = FindPlayerPed(-1) ? Playing(variant) : 0;
    if (g_run.kind && (kind != g_run.kind || variant != g_run.variant)) EndRun();
    if (kind && !g_run.kind) StartRun(kind, variant);
    if (!g_run.kind) return;
    Bind();
    UpdateRun();
}

void Answer(bool yes) {
    uint8_t from = g_c.with;
    std::string name = Who(from), kind = KindName(g_c.kind, g_c.variant);
    if (!yes) {
        Send(OP_DECLINE, from, WHY_NO);
        LOGI("Contest of %s declined", name.c_str());
        Reset();
        return;
    }
    g_c.phase = Phase::ON;
    g_c.until = NowMs() + kStartMs;
    g_c.me = {};
    Send(OP_ACCEPT, from);
    // the one who said yes comes over: onto the caller's dance spot (the club starts our own dance on its marker), or
    // beside it at its court; not when at that court already
    std::string how = HowTo(g_c.kind, name);
    if (g_c.kind == POOL && poolExpect) poolExpect(from);  // its bet starts the game for two (features/pool)
    int h = players::HandleOf(from);
    void* caller = h >= 0 ? GetPed(h) : nullptr;
    void* me = FindPlayerPed(-1);
    auto pos = [](void* e) {
        auto* m = Field<uint8_t*>(e, kMatrix);
        return m ? *(CVector*)(m + 0x30) : CVector{};
    };
    if (caller && me && (g_c.kind == DANCE || g_c.kind == BASKET) && g_run.kind != g_c.kind) {
        CVector c = pos(caller), p = pos(me);
        bool there = game::PlayerArea(me) == Field<int8_t>(caller, kArea) && std::hypot(c.x - p.x, c.y - p.y) < 25.0f;
        if (!there) {
            float r = Field<float>(caller, kRotation), side = g_c.kind == DANCE ? 0.0f : 1.5f;
            players::MoveTo(c.x + std::cos(r) * side, c.y + std::sin(r) * side, c.z - 1.0f, Field<int8_t>(caller, kArea));
            how = g_c.kind == DANCE ? Format(TR("Вы на танцполе рядом с игроком %s. Встаньте на маркер, и танец начнётся. В счёт идут очки.",
                                                "You are on the dance floor next to %s. Stand on the marker to start the dance. Your "
                                                "points count."),
                                             name.c_str())
                                    : Format(TR("Вы на площадке рядом с игроком %s. Возьмите мяч, и испытание на очки начнётся само.",
                                                "You are on the court next to %s. Take the ball and the points challenge will start."),
                                             name.c_str());
            LOGI("Over to %s for the contest", name.c_str());
        }
    }
    chat::Add(Format(TR("Вы приняли вызов: %s. %s У вас 3 минуты, чтобы начать.",
                        "You accepted the challenge: %s. %s You have 3 minutes to start."),
                     kind.c_str(), how.c_str()),
              kSystem);
    LOGI("Contest %u of %s accepted", g_c.kind, name.c_str());
    SendState(true);
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8(), kind = r.U8();
    int32_t variant = r.I32();
    Result res;
    res.state = r.U8();
    res.ok = r.U8() != 0;
    res.value = r.I32();
    res.place = r.I32();
    uint8_t why = r.U8();
    auto& s = net::Net();
    if (!r.Ok() || (to != 0xFF && to != s.MyId()) || from == s.MyId() || !s.Peers().count(from) || !kind || kind >= KINDS ||
        res.state > DONE)
        return;
    std::string name = Who(from);
    if (op == OP_CALL) {
        bool busy = g_c.phase != Phase::OFF || !FindPlayerPed(-1) || StoryRuns() || (sideJoined && sideJoined()) || !OnThePhone(kind) ||
                    !ui::DialogsAvailable() || (poolPlaying && poolPlaying());  // at a table with another player
        if (busy) {
            SendEmpty(OP_DECLINE, from, kind, variant, WHY_BUSY);
            LOGI("Contest %u of %s declined: %s", kind, name.c_str(), OnThePhone(kind) ? "busy" : "not on the phone");
            return;
        }
        g_c = {};
        g_c.phase = Phase::CALLED;
        g_c.with = from, g_c.kind = kind, g_c.variant = variant;
        g_c.until = NowMs() + kAnswerMs;
        g_c.them = res;
        LOGI("Contest %u (%d) offered by %s", kind, variant, name.c_str());
        ui::AskYesNo(Format(TR("%s вызывает вас на соревнование: %s", "%s challenges you: %s"), name.c_str(), KindName(kind, variant).c_str()),
                     HowTo(kind, name), TR("Принять", "Accept"), TR("Отказаться", "Decline"), [from, kind](bool yes) {
                         if (g_c.phase != Phase::CALLED || g_c.with != from || g_c.kind != kind) return;  // too late, or withdrawn
                         Answer(yes);
                     });
    } else if (op == OP_ACCEPT) {
        if (g_c.phase != Phase::CALLING || kind != g_c.kind) {  // over, or another took it first
            SendEmpty(OP_CANCEL, from, kind, variant, g_c.phase == Phase::OFF ? WHY_NO : WHY_TAKEN);
            return;
        }
        g_c.phase = Phase::ON;
        g_c.with = from;
        g_c.until = NowMs() + kStartMs;
        g_c.them = res;
        chat::Add(Format(TR("%s принимает вызов: %s.",
                            "%s accepts the challenge: %s."), name.c_str(), KindName(kind, variant).c_str()), kSystem);
        LOGI("Contest %u accepted by %s", kind, name.c_str());
        SendState(true);
        if (kind == POOL && poolAsk) poolAsk(from);  // our table for two, while its bet screen is up (features/pool)
    } else if (op == OP_DECLINE) {
        if (g_c.phase != Phase::CALLING || kind != g_c.kind) return;
        chat::Add(Format(why == WHY_BUSY   ? TR("%s сейчас не может соревноваться.", "%s cannot compete right now.")
                         : why == WHY_LATE ? TR("Игрок %s не ответил на вызов.", "%s did not answer the challenge.")
                                           : TR("%s отказывается от соревнования.", "%s declines the contest."),
                         name.c_str()),
                  kSystem);
        if (++g_c.declines >= (int)OthersCount()) Reset();
    } else if (op == OP_STATE) {
        if (g_c.phase != Phase::ON || from != g_c.with || kind != g_c.kind) return;
        g_c.them = res;
        if (g_c.me.state == DONE && g_c.them.state == DONE) Settle();
    } else if (op == OP_CANCEL) {
        if (from != g_c.with || (g_c.phase != Phase::ON && g_c.phase != Phase::CALLED)) return;
        if (why == WHY_TOGETHER) {  // its game goes on with us or another player in it: ours ends the same way
            LOGI("Contest %u of %s is played together instead", g_c.kind, name.c_str());
            return Reset();
        }
        const char* line = why == WHY_LATE      ? TR("Соревнование отменено: игрок %s не начал игру за 3 минуты.",
                                                     "The contest is off: %s did not start within 3 minutes.")
                           : why == WHY_MISSION ? TR("Соревнование отменено: у игрока %s началась миссия.",
                                                     "The contest is off: %s has started a mission.")
                           : why == WHY_TAKEN   ? TR("Игрок %s уже участвует в другом соревновании.", "%s is already in another contest.")
                                                : TR("%s отменяет соревнование.", "%s calls off the contest.");
        chat::Add(Format(line, name.c_str()), kSystem);
        LOGI("Contest %u called off by %s (%u)", g_c.kind, name.c_str(), why);
        Reset();
    }
}

// TRIA says its end only by its commands: its winner's tune, or "Loser!" (RACES_8) at the line, both only when our racer
// is over it (the PC's AfterCommand)
void TriathlonLine(void* script, uint16_t op, const uint8_t* ip) {
    if (op != 0x0394 && op != 0x00BC) return;  // PLAY_MISSION_PASSED_TUNE, PRINT_NOW
    if (g_run.kind != TRIATHLON || g_run.finished || !script || !Field<uint8_t>(script, 0x12C) || !Named(script, "tria")) return;
    if (op == 0x00BC && !(ip && ip[0] == 0x09 && !strncmp((const char*)ip + 1, "RACES_8", 8))) return;  // its parameters
    g_run.finished = true;
    g_run.place = Local(kTriPlace);
    g_run.value = (int32_t)(GameMs() - (uint32_t)Local(kTriStart));
    LOGI("Contest triathlon %d: over the line in %d ms, place %d", g_run.variant, g_run.value, g_run.place);
}

}  // namespace

void Install() {
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_mainSize = (const int32_t*)game::Addr("_ZN11CTheScripts14MainScriptSizeE");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    g_locals = (const int32_t*)game::Addr("_ZN11CTheScripts31LocalVariablesForCurrentMissionE");
    g_timeMs = (const uint32_t*)game::Addr("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_clockVar = (const uint32_t*)game::Addr("_ZN12CUserDisplay10OnscnTimerE");  // m_Clock.m_nVarId at 0 (340 bytes, as the PC's)
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    net::Net().SetHandler(proto::G_CONTEST, Handle);
}

void Update() {
    if (!net::Net().Online() || !FindPlayerPed) return;
    Track();
    uint64_t now = NowMs();
    if (g_c.phase == Phase::CALLED && now > g_c.until) {
        Cancel(WHY_LATE, "");
    } else if (g_c.phase == Phase::CALLING && now > g_c.until + 3000) {  // the other's own 20 s end a moment later
        chat::Add(Format(TR("Игрок %s не ответил на вызов.", "%s did not answer the challenge."), Others().c_str()), kSystem);
        Reset();
    } else if (g_c.phase == Phase::ON && g_c.me.state == WAITING) {
        if (StoryRuns())
            Cancel(WHY_MISSION, TR("Соревнование отменено: началась миссия.", "The contest is off: a mission has started."));
        else if (now > g_c.until)
            Cancel(WHY_LATE, TR("Соревнование отменено: вы не начали игру за 3 минуты.",
                                "The contest is off: you did not start within 3 minutes."));
    }
}

void Draw() {
    if (!net::Net().Online()) return;
    bool result = NowMs() < g_resultUntil;
    if (!result && g_c.phase != Phase::ON) return;
    Board b;
    std::string wait, how;
    if (result) {
        b = g_result;
    } else {
        auto shown = [](const Result& r, bool me) -> std::string {
            if (r.state == DONE) return ValueText(g_c.kind, r);
            if (r.state == WAITING) return TR("не начата", "not started");
            if (MetricOf(g_c.kind) == Metric::TIME && !r.ok) return me ? TR("играете", "playing") : TR("играет", "playing");
            return ValueText(g_c.kind, r);
        };
        b.title = KindName(g_c.kind, g_c.variant);
        b.me = shown(g_c.me, true), b.them = shown(g_c.them, false), b.themName = Who(g_c.with);
        if (g_c.me.state != WAITING && g_c.them.state != WAITING && (MetricOf(g_c.kind) != Metric::TIME || (g_c.me.ok && g_c.them.ok))) {
            int c = Compare(g_c.kind, g_c.me, g_c.them);
            b.meLeads = c > 0, b.themLeads = c < 0;
        }
        if (g_c.kind == POOL && poolBetting && poolBetting()) {  // our table: the bet screen takes the other one as second
            wait = TR("Сделайте ставку. Проигравший отдаст её победителю.", "Place your bet. The loser pays it to the winner.");
        } else if (g_c.me.state == WAITING) {  // the 3 minutes to start our game, and how
            uint64_t left = g_c.until > NowMs() ? (g_c.until - NowMs()) / 1000 : 0;
            wait = Format(TR("Начните свою игру. Осталось %d:%02d",
                             "Start your game. Time left: %d:%02d"), (int)(left / 60), (int)(left % 60));
            how = HowTo(g_c.kind, Who(g_c.with));
        }
    }
    // right of the middle, between the chat (which wraps its lines before it) and the HUD's clock and money: as wide as
    // its longest line (25.11: the chat's lines ran through it)
    float W = ui::ScreenW(), H = ui::ScreenH(), y = H * 0.1f, size = 0.032f, line = ui::LineHeight(size) * 1.2f;
    // under the game's own clock and counters of our activity (basketball's points, the dance's score) at the top middle
    float tx0, ty0, tx1, ty1;
    bool timers = false;
    if (ui::GameWidget(ui::kTimersWidget, tx0, ty0, tx1, ty1, &timers) && timers) y = std::max(y, ty1 + line * 0.5f);
    y = ui::BandsTop(y) + (ui::BandsTop(0) > 0 ? line * 0.5f : 0.0f);  // and under our own bands there (the host's timers, a race)
    float waitSize = ui::Within(wait, size * 0.9f, W * 0.4f), howSize = ui::Within(how, size * 0.8f, W * 0.4f);
    float bw = std::max({H * 0.8f, ui::TextWidth(wait, waitSize), ui::TextWidth(how, howSize)}) + line;
    float cx = std::min(W * 0.6f, W * 0.79f - bw * 0.5f);
    int lines = 3 + (wait.empty() ? 0 : 2) + (b.verdict ? 1 : 0);
    ui::Rect(cx - bw * 0.5f, y - line * 0.3f, cx + bw * 0.5f, y + line * (float)lines, 0xB0000000);
    ui::Reserve(cx - bw * 0.5f, y - line * 0.3f, cx + bw * 0.5f, y + line * (float)lines);
    ui::Text(cx, y, Format(TR("Соревнование: %s", "Contest: %s"), b.title.c_str()), size, 0xFFE2C063, ui::CENTER);
    y += line;
    ui::Text(cx, y, Format(TR("Вы: %s", "You: %s"), b.me.c_str()), size, b.meLeads ? 0xFF78DC78 : 0xFFFFFFFF, ui::CENTER);
    y += line;
    ui::Text(cx, y, b.themName + ": " + b.them, size, b.themLeads ? 0xFF78DC78 : 0xFFFFFFFF, ui::CENTER);
    y += line;
    if (b.verdict) {
        ui::Text(cx, y,
                 b.verdict == 1    ? TR("Вы победили", "You won")
                 : b.verdict == -1 ? Format(TR("Победил игрок %s", "%s won"), b.themName.c_str())
                                   : TR("Ничья", "A draw"),
                 size, b.verdict == 1 ? 0xFF78DC78 : 0xFFFFFFFF, ui::CENTER);
        y += line;
    }
    if (!wait.empty()) {
        ui::Text(cx, y, wait, waitSize, 0xFFC8C8C8, ui::CENTER);
        y += line;
        ui::Text(cx, y, how, howSize, 0xFFC8C8C8, ui::CENTER);
    }
}

void Clear() {
    g_run = {};
    g_c = {};
    g_resultUntil = 0;
}

void OnPeerLeave(uint8_t id) {
    if (g_c.phase == Phase::OFF || !(g_c.with == id || (g_c.phase == Phase::CALLING && OthersCount() == 0))) return;
    if (g_c.phase == Phase::ON)
        chat::Add(Format(TR("Соревнование отменено: игрок %s вышел.", "The contest is off: %s has left."), Who(id).c_str()), kSystem);
    Reset();
}

void OnPeerResync(uint8_t id) {
    if (g_c.with != id || g_c.phase != Phase::ON) return;
    chat::Add(Format(TR("Соревнование отменено: у игрока %s перезапустилась игра.", "The contest is off: %s's game restarted."),
                     Who(id).c_str()), kSystem);
    Reset();
}

void Drop() {
    if (g_c.kind != POOL) return;
    LOGI("Contest of pool: played as a game for two now");
    g_c = {};  // the game's winner is the result (no Reset: the game for two goes on)
    g_run.bound = false;
}

void JointCalled() { g_run.callUntil = 0; }

bool Active() { return g_run.kind != 0 || g_c.phase != Phase::OFF; }

void PlayedTogether() {
    if (g_c.phase == Phase::OFF) return;
    LOGI("Contest %u played together instead", g_c.kind);
    Cancel(WHY_TOGETHER, "");
}

bool CanCall() {
    return net::Net().Online() && g_run.kind && !g_run.bound && g_c.phase == Phase::OFF && NowMs() < g_run.callUntil && OthersCount();
}

std::string CallText() { return Format(TR("Вызвать: %s", "Challenge: %s"), KindName(g_run.kind, g_run.variant).c_str()); }

void Call() {
    if (!CanCall()) return;
    g_c = {};
    g_c.phase = Phase::CALLING;
    g_c.kind = g_run.kind, g_c.variant = g_run.variant;
    g_c.until = NowMs() + kAnswerMs;
    g_c.me = RunResult(PLAYING);
    g_run.bound = true;
    g_run.callUntil = 0;
    Send(OP_CALL, 0xFF);
    chat::Add(g_c.kind == POOL ? Format(TR("Ждём ответа %s. Сделайте ставку после него, и партия будет вдвоём.",
                                           "Waiting for %s to answer. Place your bet after that, and you will play together."),
                                        Others().c_str())
                               : Format(TR("Ждём ответа %s", "Waiting for %s to answer"), Others().c_str()),
              kSystem);
    LOGI("Contest %u (%d) offered", g_c.kind, g_c.variant);
}

void AfterCommand(void* script, uint16_t op, const uint8_t* ip) { TriathlonLine(script, op, ip); }

}  // namespace coop::contest
