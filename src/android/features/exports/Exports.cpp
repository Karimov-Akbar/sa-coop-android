#include "features/exports/Exports.h"

#include <algorithm>
#include <cstring>
#include <strings.h>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::exports {

namespace {

using game::Cmd;
using game::Field;

// mainv1.scm's globals (byte offsets, VarMap's pairs of the PC's $4196 $4240 $4304 $4724 $4736 $11320)
constexpr int kStage = 4300, kFlags = 4344, kImports = 4408, kSetUp = 4820, kAllDone = 4832, kGenerators = 16856;
constexpr int kCars = 10, kImportSlots = 42, kLastStage = 2;
constexpr int kMode = 16, kStep = 17, kPaid = 30;  // the PC's 15@ (0 exports, 1 imports), 16@ (a delivery's steps), 29@ (its pay)
// IMPEXPM's loop right after its WAIT and where it sets up its board (the PC's 0x1DCAF and 0x1D8D5), and their first bytes:
// IF 0, IS_INT_VAR_EQUAL_TO_NUMBER $13184 0 or 1
constexpr uint32_t kIdleIp = 0x20C02, kRedrawIp = 0x20828;
constexpr uint8_t kIdleCode[] = {0xD6, 0x00, 0x04, 0x00, 0x38, 0x00, 0x02, 0x80, 0x33, 0x04, 0x00};
constexpr uint8_t kRedrawCode[] = {0xD6, 0x00, 0x04, 0x00, 0x38, 0x00, 0x02, 0x80, 0x33, 0x04, 0x01};
// the cars of the three lists in the generators' order (both scripts' CREATE_CAR_GENERATOR into $11320 and on): a
// generator crossed out here is ours only if it makes that car (the host's values with no generators of our own)
constexpr int16_t kModels[3 * kCars] = {402, 405, 411, 483, 445, 470, 468, 409, 533, 534, 415, 489, 439, 514, 480,
                                        535, 496, 580, 475, 521, 429, 506, 508, 579, 424, 536, 463, 500, 477, 587};
constexpr int kProgressSlots[] = {16, 28, 40};  // the imports' slots whose delivery is PLAYER_MADE_PROGRESS
constexpr int32_t kMaxPay = 1000000, kMaxMoney = 999999999;
constexpr int kExportedStat = 213;
constexpr uint64_t kResendMs = 15000;
constexpr uint64_t kHoldMs = 15000;  // a delivery of ours lasts seconds: its step can stay up after a death in it
constexpr uint32_t kSystem = 0xFFC8C8C8;

struct List {
    int32_t stage, allDone, flags[kCars], imports[kImportSlots];
};
struct Incoming {
    int8_t car;
    int32_t paid;
    List list;
    uint64_t ms;
};

uint8_t* g_space = nullptr;           // CTheScripts::ScriptSpace
void* const* g_active = nullptr;      // CTheScripts::pActiveScripts
const uint8_t* g_generators = nullptr;  // CTheCarGenerators::CarGeneratorArray: 500 of 0x20 bytes, the model first
const int32_t* g_generatorCount = nullptr;  // CTheCarGenerators::NumOfCarGenerators
int32_t* (*LocalVar)(void*, uint32_t) = nullptr;  // CRunningScript::GetPointerToLocalVariable
void* (*FindPlayerPed)(int) = nullptr;

std::vector<Incoming> g_incoming;
List g_seen{}, g_sent{};
bool g_based = false, g_sentAny = false;
uint64_t g_sentMs = 0;

int32_t& Global(int off) { return Field<int32_t>(g_space, off); }
int32_t Local(void* s, int n) { return *LocalVar(s, n); }
bool Same(const List& a, const List& b) { return !memcmp(&a, &b, sizeof a); }

void* Thread() {
    for (void* s = *g_active; s; s = Field<void*>(s, 0x00))
        if (!strncasecmp((const char*)s + 0x10, "impexpm", 8)) return s;
    return nullptr;
}

List Now() {
    List l;
    l.stage = Global(kStage);
    l.allDone = Global(kAllDone);
    for (int i = 0; i < kCars; ++i) l.flags[i] = Global(kFlags + i * 4);
    for (int i = 0; i < kImportSlots; ++i) l.imports[i] = Global(kImports + i * 4);
    return l;
}

void Put(const List& l) {
    Global(kStage) = l.stage;
    Global(kAllDone) = l.allDone;
    for (int i = 0; i < kCars; ++i) Global(kFlags + i * 4) = l.flags[i];
    for (int i = 0; i < kImportSlots; ++i) Global(kImports + i * 4) = l.imports[i];
}

bool Valid(const List& l) {
    if (l.stage < 0 || l.stage > kLastStage || (l.allDone != 0 && l.allDone != 1)) return false;
    return std::all_of(std::begin(l.flags), std::end(l.flags), [](int32_t f) { return f == 0 || f == 1; }) &&
           std::all_of(std::begin(l.imports), std::end(l.imports), [](int32_t m) { return m == -1 || (m >= 400 && m <= 611); });
}

int Filled(const List& l) { return (int)(std::find(std::begin(l.imports), std::end(l.imports), -1) - std::begin(l.imports)); }

void Send(const List& l, int car, int32_t paid) {
    Writer w(proto::G_EXPORT);
    w.I8((int8_t)car);
    w.I32(paid);
    w.Bytes(&l, sizeof l);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// a full list goes on to the next as at the board (the script's list set-up): far from the docks ours would stay behind
void NextList(List& l) {
    if (!std::all_of(std::begin(l.flags), std::end(l.flags), [](int32_t f) { return f != 0; })) return;
    if (l.stage == kLastStage) {
        l.allDone = 1;
        return;
    }
    ++l.stage;
    std::fill(std::begin(l.flags), std::end(l.flags), 0);
}

bool CodeIs(uint32_t at, const uint8_t* code, size_t n) { return !memcmp(g_space + at, code, n); }

// What is crossed out stops spawning, and the board by a player at the docks shows it: the script's own way back to its
// board, as after a delivery (the PC's Show)
void Show(void* s, const List& l) {
    for (int i = 0; i < kCars; ++i) {
        int k = l.stage * kCars + i, g = Global(kGenerators + k * 4);
        if (l.flags[i] && g >= 0 && g < *g_generatorCount && Field<int16_t>(g_generators, g * 0x20) == kModels[k])
            Cmd(0x014C).I(g).I(0).Run();  // SWITCH_CAR_GENERATOR
    }
    static const bool ours = CodeIs(kIdleIp, kIdleCode, sizeof kIdleCode) && CodeIs(kRedrawIp, kRedrawCode, sizeof kRedrawCode);
    if (!ours) {
        static bool said = false;
        if (!said) LOGW("exports: IMPEXPM is not mainv1.scm's of 2.11.311 here, its board is not redrawn");
        said = true;
        return;
    }
    uint8_t*& ip = Field<uint8_t*>(s, 0x20);  // CRunningScript::m_pCurrentIP
    if (ip == g_space + kIdleIp && !Local(s, kMode) && !Local(s, kStep)) ip = g_space + kRedrawIp;
}

int32_t Money() {
    int32_t money = 0;
    Cmd(0x010B).I(0).Out(&money).Run();  // STORE_SCORE
    return money;
}

// The other game's delivery. A player in the marker delivers the same car in its own game, and both are paid so: with the
// car crossed out here this one is not counted twice.
void TakeDelivery(void* s, const Incoming& in) {
    List l = Now();
    if (in.list.stage < l.stage || (in.list.stage == l.stage && l.flags[in.car])) return;
    int before = Filled(l), after = Filled(in.list);
    if (in.list.stage > l.stage) memcpy(l.flags, in.list.flags, sizeof l.flags);
    else
        for (int i = 0; i < kCars; ++i) l.flags[i] |= in.list.flags[i];
    l.stage = in.list.stage;
    l.allDone |= in.list.allDone;
    memcpy(l.imports, in.list.imports, sizeof l.imports);
    List shown = l;
    NextList(l);
    Put(l);
    g_seen = l;
    Cmd(0x0623).I(kExportedStat).I(1).Run();  // INCREMENT_INT_STAT
    if (net::Net().IsHost())  // the world's progress: the partners' follows it
        for (int slot : kProgressSlots)
            if (before <= slot && slot < after) Cmd(0x030C).I(1).Run();  // PLAYER_MADE_PROGRESS
    int32_t room = kMaxMoney - std::max(0, Money());
    Cmd(0x0109).I(0).I(std::min(in.paid, std::max(room, 0))).Run();  // ADD_SCORE
    Show(s, shown);
    chat::Add(Format(TR("Машина сдана на экспорт. Вы получаете $%d.", "A car has been exported. You get $%d."), in.paid), kSystem);
    LOGI("The other player's export: car %d of list %d, $%d", in.car, in.list.stage, in.paid);
}

void TakeList(void* s, const List& list) {
    if (Same(list, Now())) return;
    Put(list);
    g_seen = list;
    Show(s, list);
    LOGI("The host's export list: list %d", list.stage);
}

void Handle(uint8_t from, Reader& r) {
    Incoming in;
    in.car = r.I8();
    in.paid = r.I32();
    std::vector<uint8_t> bytes = r.Bytes(sizeof(List));
    auto& session = net::Net();
    if (!r.Ok() || from == session.MyId() || bytes.size() != sizeof(List) || in.car < -1 || in.car >= kCars || in.paid < 0 ||
        in.paid > kMaxPay || g_incoming.size() >= 32)
        return;
    memcpy(&in.list, bytes.data(), sizeof(List));
    if (!Valid(in.list) || (in.car < 0 && (from != session.HostId() || session.IsHost()))) return;
    in.ms = NowMs();
    g_incoming.push_back(in);
}

}  // namespace

void Install() {
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    g_generators = (const uint8_t*)game::Addr("_ZN17CTheCarGenerators17CarGeneratorArrayE");
    g_generatorCount = (const int32_t*)game::Addr("_ZN17CTheCarGenerators18NumOfCarGeneratorsE");
    LocalVar = game::Fn<int32_t* (*)(void*, uint32_t)>("_ZN14CRunningScript25GetPointerToLocalVariableEj");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (!g_space || !g_active || !g_generators || !g_generatorCount || !LocalVar || !FindPlayerPed) {
        LOGE("exports: a part of the game is missing, the export list stays each game's own");
        g_space = nullptr;
        return;
    }
    net::Net().SetHandler(proto::G_EXPORT, Handle);
}

void Update() {
    auto& session = net::Net();
    if (!g_space || !session.Online() || !FindPlayerPed(-1) || Global(kSetUp) != 99) return;
    void* s = Thread();
    if (!s) return;
    List now = Now();
    if (!g_based) g_seen = now, g_based = true;
    for (int i = 0; i < kCars; ++i)
        if (now.stage == g_seen.stage && now.flags[i] && !g_seen.flags[i]) {
            Send(now, i, Local(s, kPaid));
            g_sent = now;  // it carries the list
            LOGI("Our export: car %d of list %d, $%d", i, now.stage, Local(s, kPaid));
        }
    g_seen = now;
    // our delivery of the same car counts it itself: looked at after it
    bool delivering = !Local(s, kMode) && Local(s, kStep) > 0;
    if (!g_incoming.empty() && (!delivering || NowMs() - g_incoming.front().ms >= kHoldMs)) {
        for (const Incoming& in : g_incoming) {
            if (in.car >= 0) TakeDelivery(s, in);
            else TakeList(s, in.list);
        }
        g_incoming.clear();
        now = Now();
    }
    if (session.IsHost() && session.Peers().size() > 1 && (!g_sentAny || !Same(now, g_sent) || NowMs() - g_sentMs >= kResendMs)) {
        Send(now, -1, 0);
        g_sent = now, g_sentAny = true, g_sentMs = NowMs();
    }
}

// The world goes: the next one's list is ours from its start (the PC's OnGameStarted)
void OnWorldGone() { g_based = g_sentAny = false; }

void Clear() {
    g_incoming.clear();
    g_based = g_sentAny = false;
}

void Rebase() { g_based = false; }

}  // namespace coop::exports
