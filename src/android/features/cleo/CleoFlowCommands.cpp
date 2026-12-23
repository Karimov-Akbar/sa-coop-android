// The commands about the scripts themselves: their threads, functions, shared variables, the screen's points, what runs
// beside them.
#include <strings.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>

#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"

namespace coop::cleo {

namespace {

std::unordered_map<int32_t, int32_t> g_shared;  // SET_CLEO_SHARED_VAR of the phone's CLEO: any number
int32_t g_pcShared[0x400];                      // CLEO 4's, an array of its own in CLEOMod
std::map<std::string, int32_t> g_exports;
int g_lastStarted = -1;
const int32_t* g_missionFlagAt = nullptr;  // CTheScripts::OnAMissionFlag: its variable's place in the script space
int32_t* g_missionFlag = nullptr;
int32_t g_missionFlagWas = 0;  // that variable before the scripts' frame

uint32_t AddressOf(const Thread& t) { return memory::kThreads + (uint32_t)t.id * memory::kThreadSize; }
bool SameName(const Thread& t, const std::string& name) { return !strncasecmp(t.s.name, name.c_str(), 7); }

// A thread of the game's own lists, by its name
bool GameHas(const std::string& name) {
    static auto* first = (void**)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    int n = 0;
    for (const auto* s = first ? (const Script*)*first : nullptr; s && n < 200; s = (const Script*)s->next, ++n)
        if (!strncasecmp(s->name, name.c_str(), 7)) return true;
    return false;
}

// ---- functions of the script's own

void CallOne(Thread& t, uint16_t) {
    int at;
    if (!Label(t, In(t), at)) return;
    if (t.calls.size() >= (size_t)memory::kMaxCalls) return End(t, Why::MISTAKE, "too many functions in one another");
    int n = Left(t) ? In(t) : 0;
    if (n > Left(t)) return End(t, Why::MISTAKE, "a function called with less than it says");
    Call c = {};
    int32_t arguments[40] = {};
    for (int i = 0; i < n && !t.ended; ++i) {
        int32_t v;
        if (!TextNext(t)) {
            v = In(t);
        } else if (*t.s.ip == 9 || *t.s.ip == 14 || *t.s.ip == 15) {  // in the code, where it has no end of its own
            std::string text = InText(t);
            uint32_t copy = memory::Allocate((int)text.size() + 1);
            memory::PutText(copy, text);
            c.texts.push_back(copy);
            v = (int32_t)copy;
        } else {
            v = (int32_t)memory::OfVariable(Var(t));
        }
        if (i < 40) arguments[i] = v;
    }
    while (!t.ended && Left(t)) c.results.push_back(Var(t));
    SkipRest(t);
    if (t.ended) return;
    memcpy(c.locals, t.s.locals, sizeof c.locals);
    memcpy(c.stack, t.s.stack, sizeof c.stack);
    c.sp = t.s.sp, c.logicalOp = t.s.logicalOp, c.condition = t.s.condition, c.notFlag = t.s.notFlag;
    c.back = t.s.ip;
    c.arguments = n;
    t.calls.push_back(std::move(c));
    memcpy(t.s.locals, arguments, sizeof t.s.locals);
    memset(t.s.stack, 0, sizeof t.s.stack);
    t.s.sp = 0, t.s.logicalOp = 0, t.s.condition = 0, t.s.notFlag = 0;
    t.s.ip = t.s.base + at;
}

void Return(Thread& t, int values) {
    if (t.calls.empty()) return End(t, Why::MISTAKE, "a return without its call");
    std::vector<int32_t> given;
    for (int i = 0; i < values && !t.ended; ++i) given.push_back(In(t));
    if (t.ended) return;
    Call c = std::move(t.calls.back());
    t.calls.pop_back();
    bool yes = t.s.condition;
    memcpy(t.s.locals, c.locals, sizeof c.locals);
    memcpy(t.s.stack, c.stack, sizeof c.stack);
    t.s.sp = c.sp, t.s.logicalOp = c.logicalOp, t.s.condition = c.condition, t.s.notFlag = c.notFlag;
    t.s.ip = c.back;
    If(t, yes);  // its answer is one of the caller's conditions
    for (size_t i = 0; i < given.size() && i < c.results.size(); ++i) *c.results[i] = given[i];
    for (uint32_t text : c.texts) memory::Free(text);
}

void ReturnOne(Thread& t, uint16_t op) {
    if ((op == 0x0AF6 && t.s.condition) || (op == 0x0AF7 && !t.s.condition)) return SkipRest(t);
    int n = Left(t) ? In(t) : 0;
    Return(t, std::min(n, Left(t)));
}

// ---- threads

void Start(Thread& t, uint16_t op) {  // START_NEW_SCRIPT: the game's would take one of its threads, whose place a save keeps
    int at;
    Thread* child = nullptr;
    if (op == 0x0A92) {
        std::string file = InText(t);
        if (file.find('/') == std::string::npos && file.find('\\') == std::string::npos) child = StartFile(file);
    } else if (Label(t, In(t), at)) {
        child = StartThread(t.file, t.code, at);
    }
    if (child) g_lastStarted = child->id;
    if (op == 0x00D7) return;
    for (int n = 0; !t.ended && Left(t); ++n) {
        int32_t v = In(t);
        if (child && n < 40) child->s.locals[n] = v;
    }
    SkipRest(t);
}

void Pressed(Thread& t, uint16_t) {  // IS_BUTTON_PRESSED: the phone's CLEO took pad 3 for the screen's points
    if (t.s.ip[0] != 4 || t.s.ip[1] != 3) return Game(t);
    In(t);
    Fingers f;
    FingersNow(f);
    If(t, f.Pressed(In(t), RealMs()));
}

void Terminate(Thread& t, uint16_t op) {
    std::string name = InText(t);
    for (Thread* o : Threads())
        if (o != &t && SameName(*o, name)) Finish(*o);
    if (op == 0x0459) return Game(t);  // the game's own threads by the game
    if (SameName(t, name)) Finish(t);
}

void Mission(Thread& t, uint16_t) {  // LOAD_AND_LAUNCH_MISSION_INTERNAL: the script has said "a mission runs" itself before it
    if (!mayLaunch || mayLaunch()) return Game(t);
    In(t);
    if (g_missionFlag) *g_missionFlag = g_missionFlagWas;
}

// A mod of AML by its name: this core stands in for CLEO's own and its add-ons', which are 32-bit libraries
bool HasMod(const std::string& name, const std::string& version) {
    static const char* const ours[] = {"net.rusjj.cleolib", "net.juniordjjr.rusjj.cleoplus", "net.alexblade.rusjj.inifiles",
                                       "net.alexblade.rusjj.intops", "net.rusjj.mathops"};
    for (const char* o : ours)
        if (name == o) return true;
    return hasMod && hasMod(name.c_str(), version.c_str());
}

// Commands that need the 32-bit game's code or its structures nothing here stands for, or do what a phone has not. They
// read what they are given, answer 0 and "no", and the script goes on: most ask for a look or a sound more.
// in: what a command takes, -1 a list with its end; out: the variables after it
struct Skipped {
    uint16_t op;
    int8_t in, out;
    bool condition;
};
constexpr Skipped kSkipped[] = {
    // CLEO and CLEOMod: libraries, the game's code, a menu of CLEO's own, a debugger
    {0x0A94, -1, 0, false}, {0x0AA2, 1, 1, true}, {0x0AA3, 1, 0, false}, {0x0AA4, 2, 1, true}, {0x0AA5, -1, 0, false}, {0x0AA6, -1, 0, false},
    {0x0AA7, -1, 0, false}, {0x0AA8, -1, 0, false}, {0x0AE9, 0, 1, false}, {0x0DDE, 5, 0, false}, {0x0DF2, 2, 0, false}, {0x0DF3, 0, 0, false},
    {0x3A02, 4, 0, false}, {0x3A03, 4, 0, false}, {0x3A04, 2, 1, false}, {0x3A16, 4, 0, false}, {0x3A17, 4, 0, false}, {0x2100, -1, 0, false},
    {0x2101, -1, 0, false}, {0x2102, -1, 0, false}, {0x00C3, 0, 0, false}, {0x00C4, 0, 0, false}, {0x0E6A, 2, 0, false}, {0x0EFE, 1, 1, false},
    // AudioStreams
    {0x0AAC, 1, 1, true}, {0x0AAD, 2, 0, false}, {0x0AAE, 1, 0, false}, {0x0AAF, 1, 1, false}, {0x0AB9, 1, 1, false}, {0x0ABB, 1, 1, false},
    {0x0ABC, 2, 0, false}, {0x0AC0, 2, 0, false}, {0x0AC1, 1, 1, true}, {0x0AC2, 4, 0, false}, {0x0AC3, 2, 0, false}, {0x0AC4, 2, 0, false},
    {0x0AC5, 2, 0, false}, {0x0E3B, 1, 1, false}, {0x0B05, 2, 0, true},  {0x2500, 1, 0, true},  {0x2501, 1, 1, false}, {0x2502, 1, 1, false},
    {0x2503, 2, 0, false}, {0x2504, 3, 0, false}, {0x2505, 3, 0, false}, {0x2506, 2, 0, false}, {0x2507, 1, 1, false}, {0x2508, 2, 0, false},
    {0x2509, 1, 1, false}, {0x250A, 2, 0, false}, {0x250B, 1, 1, false}, {0x250C, 2, 0, false}, {0x2540, 1, 0, true},  {0x2541, 2, 0, false},
    {0x2542, 1, 0, true},  {0x2543, 1, 3, false}, {0x2544, 1, 0, true},  {0x2545, 1, 0, true},  {0x2546, 1, 0, true},  {0x2547, 2, 0, false},
    // CLEO+: a pad and a mouse the phone has not, the game's nodes, textures and particles by their pointers
    {0x0E10, 0, 0, true}, {0x0E11, 0, 0, true}, {0x0E23, 0, 1, false}, {0x0E3D, 1, 0, true}, {0x0E3E, 2, 0, true}, {0x0E6E, 0, 0, true},
    {0x0E20, 0, 0, true}, {0x0E24, 4, 0, false}, {0x0E6F, -1, 0, false}, {0x0E71, 1, 1, false}, {0x0E82, 2, 0, true},
    {0x0E95, 3, 0, false}, {0x0EBF, 1, 1, false}, {0x0EC0, 14, 0, false}, {0x0EC1, 1, 0, true}, {0x0ED9, 2, 0, false},
    {0x0EF8, 1, 1, false}, {0x0D0F, 2, 0, false}, {0x0D10, 2, 0, false}, {0x0D11, 2, 0, false}, {0x0D33, 3, 0, false}, {0x0D5C, 2, 1, false},
    {0x0D5D, 3, 0, false}, {0x0D0C, 2, 1, false}, {0x0D0D, 2, 1, false}, {0x0D0E, 3, 0, true}, {0x0D12, 3, 0, true}, {0x0D1F, 1, 1, false},
    {0x0D20, 1, 1, false}, {0x0D22, 1, 1, false}, {0x0D23, 1, 1, false}, {0x0D74, 1, 1, false}, {0x0D75, 1, 1, false}, {0x0D76, 2, 1, false},
    {0x0D77, 2, 0, false}, {0x0D78, 2, 1, false}, {0x0D79, 3, 0, false}, {0x0D7A, 1, 1, true}, {0x0D7B, 2, 1, false}, {0x0E62, 8, 0, false},
    {0x0E63, 27, 0, false}, {0x0E2A, 8, 1, false}, {0x0E2B, 1, 0, false}, {0x0E2E, 9, 1, false}, {0x0F02, 9, 1, false}, {0x0F03, 8, 1, false},
    {0x0F04, 8, 1, false}, {0x0E2F, 1, 0, false}, {0x0E30, 4, 0, false}, {0x0E31, 2, 0, false}, {0x0E35, 4, 0, false}, {0x0E36, 4, 0, false},
    {0x0E37, 4, 0, false}, {0x0E3A, 5, 0, false}, {0x0D50, 14, 0, false}, {0x0D51, 14, 0, false}, {0x0D5B, 12, 0, false}, {0x0F14, 0, 2, false},
    {0x0F15, 2, 0, false},
    {0x0D01, 6, 0, false}, {0x0D08, 4, 0, false}, {0x0D0B, 2, 1, true}, {0x0D13, 2, 0, false}, {0x0D14, 2, 0, false}, {0x0D15, 2, 0, false},
    {0x0D16, 2, 0, false}, {0x0D17, 2, 0, false}, {0x0D18, 6, 0, false}, {0x0D1D, 4, 0, false}, {0x0D1E, 4, 0, false}, {0x0D21, 1, 1, false},
    {0x0D30, 2, 1, true}, {0x0D31, 1, 1, false}, {0x0D32, 1, 1, false}, {0x0D3F, 6, 4, true}, {0x0EB3, 4, 0, false}, {0x0F0D, 7, 0, false},
    // shapes, lamps and flares of its own, the noise of a picture, special models, the pad's horn and sticks
    {0x0D40, 8, 0, true}, {0x0D41, 14, 0, false}, {0x0D45, 5, 0, false}, {0x0D52, 12, 0, false}, {0x0D53, 10, 0, false}, {0x0D54, 18, 0, false},
    {0x0D55, 0, 6, false}, {0x0D58, 0, 2, false}, {0x0D60, 10, 0, true}, {0x0E02, 1, 0, false}, {0x0E03, 1, 1, false}, {0x0E29, 6, 1, false},
    {0x0E2C, 0, 1, false}, {0x0EF1, 7, 1, false}, {0x0EF2, 8, 1, false}, {0x0E5F, 1, 0, false}, {0x0E60, 1, 0, false}, {0x0E68, 2, 0, false},
    {0x0E69, 2, 0, false}, {0x0E9A, 2, 0, false}, {0x0E9B, 1, 0, false}, {0x0E9F, 0, 0, false}, {0x0EA3, 1, 0, false}, {0x0F00, 2, 1, true},
    {0x0F01, 1, 0, false}, {0x0F05, 1, 3, false}, {0x0F13, 1, 1, false}, {0x0F17, 1, 1, false}, {0x2606, 1, 0, true}, {0x2607, 1, 0, true},
    // the game's clocks and counters on the screen for a local variable
    {0x0E4E, 2, 0, false}, {0x0E4F, 3, 0, false}, {0x0E50, 2, 0, false}, {0x0E51, 3, 0, false}, {0x0E52, 2, 0, false}, {0x0E53, 3, 0, false},
    {0x0E54, 1, 0, false}, {0x0E55, 1, 0, false}, {0x0E56, 2, 0, false}, {0x0E57, 2, 0, false}, {0x0E58, 2, 0, false},
    // events that never come here: a thing taken away, the save's menu, a building, a bullet's place
    {0x0ED1, 3, 0, false}, {0x0ED2, 3, 0, false}, {0x0ED4, 3, 0, false}, {0x0ED6, 3, 0, false}, {0x0ED8, 3, 0, false}, {0x0EDD, 3, 0, false},
    {0x0EE0, 6, 0, false},
};

void Skip(Thread& t, uint16_t op) {
    const Skipped& s = *std::find_if(std::begin(kSkipped), std::end(kSkipped), [&](const Skipped& x) { return x.op == op; });
    if (s.in < 0) SkipRest(t);
    for (int i = 0; i < s.in; ++i) SkipOne(t);
    for (int i = 0; i < s.out; ++i) Out(t, 0);
    if (s.condition) If(t, false);
    Miss(t, "wants the command", op);
}

}  // namespace

Thread* AtAddress(uint32_t address) {
    uint32_t o = address - memory::kThreads;
    return address >= memory::kThreads && o % memory::kThreadSize == 0 ? Find((int)(o / memory::kThreadSize)) : nullptr;
}

void ForgetFlow() {
    g_shared.clear();
    g_exports.clear();
    memset(g_pcShared, 0, sizeof g_pcShared);
    g_lastStarted = -1;
}

bool MenuFree() {
    auto it = g_shared.find(0);
    return it == g_shared.end() || !it->second;
}

void FlowFrame() {
    static auto* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_missionFlag = g_missionFlagAt && *g_missionFlagAt > 0 ? (int32_t*)(space + *g_missionFlagAt) : nullptr;
    if (g_missionFlag) g_missionFlagWas = *g_missionFlag;
}

void AddFlow() {
    g_missionFlagAt = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    for (const Skipped& s : kSkipped) Add(s.op, Skip);

    auto finish = [](Thread& t, uint16_t) { Finish(t); };  // the game's takes the thread out of its own lists, where ours is not
    Add(0x004E, finish);
    Add(0x0A93, finish);
    Add(0x004F, Start);
    Add(0x00D7, Start);
    Add(0x0A92, Start);
    // GOSUB and RETURN: the game does not look whether its 8 places are enough
    Add(0x0050, [](Thread& t, uint16_t) { t.s.sp < 8 ? Game(t) : End(t, Why::MISTAKE, "too many GOSUBs in one another"); });
    Add(0x0051, [](Thread& t, uint16_t) { t.s.sp > 0 ? Game(t) : End(t, Why::MISTAKE, "a RETURN without its GOSUB"); });
    Add(0x0AA0, [](Thread& t, uint16_t) {
        int32_t label = In(t);
        if (t.s.condition) return;
        if (t.s.sp >= 8) return End(t, Why::MISTAKE, "too many GOSUBs in one another");
        t.s.stack[t.s.sp++] = t.s.ip;
        Jump(t, label);
    });
    Add(0x0AA1, [](Thread& t, uint16_t) {
        if (t.s.condition) return;
        if (t.s.sp == 0) return End(t, Why::MISTAKE, "a RETURN without its GOSUB");
        t.s.ip = t.s.stack[--t.s.sp];
    });
    Add(0x0459, Terminate);
    Add(0x0ABA, Terminate);
    Add(0x0417, Mission);
    Add(0x00E1, Pressed);
    Add(0x0A95, [](Thread&, uint16_t) {});  // a thread kept in the saves: ours are in none
    Add(0x0AA9, [](Thread& t, uint16_t) { If(t, false); });
    Add(0x0AB0, [](Thread& t, uint16_t) {
        static const auto* keys = (const int32_t*)game::Addr("keys");
        int32_t key = In(t);
        If(t, keys && key >= 0 && key < 538 && keys[key] == 2);
    });
    Add(0x0AFF, [](Thread& t, uint16_t) { If(t, In(t) != 0); });

    Add(0x0AB1, CallOne);
    Add(0x0AB2, ReturnOne);
    Add(0x0AF6, ReturnOne);
    Add(0x0AF7, ReturnOne);
    Add(0x2000, [](Thread& t, uint16_t) { Out(t, t.calls.empty() ? 0 : t.calls.back().arguments); });
    Add(0x2002, [](Thread& t, uint16_t) {
        t.s.condition = Left(t) && In(t);
        Return(t, Left(t));
    });
    Add(0x2003, [](Thread& t, uint16_t) {
        t.s.condition = 0;
        Return(t, 0);
    });

    // the scripts that run
    Add(0x0A9F, [](Thread& t, uint16_t) { Out(t, (int32_t)AddressOf(t)); });
    Add(0x0AAA, [](Thread& t, uint16_t) {
        std::string name = InText(t);
        uint32_t found = 0;
        for (Thread* o : Threads())
            if (!found && SameName(*o, name)) found = AddressOf(*o);
        if (!found && GameHas(name)) found = memory::kSomething;
        OutIf(t, (int32_t)found, found);
    });
    Add(0x0AFE, [](Thread& t, uint16_t) {
        int32_t* to = Var(t);
        std::string name = InText(t);
        bool anyCase = In(t), partial = In(t), byFile = In(t);  // CLEOMod's own reading of its "case"
        if (t.ended) return;
        *to = 0;
        for (Thread* o : Threads()) {
            const char* has = byFile ? o->file.c_str() : o->s.name;
            bool same = partial ? (anyCase ? strcasestr(has, name.c_str()) : strstr(has, name.c_str())) != nullptr
                                : (anyCase ? strcasecmp(has, name.c_str()) : strcmp(has, name.c_str())) == 0;
            if (same && !*to) *to = (int32_t)AddressOf(*o);
        }
        If(t, *to);
    });
    auto last = [](Thread& t, uint16_t) {
        Thread* o = Find(g_lastStarted);
        Out(t, o ? (int32_t)AddressOf(*o) : 0);
    };
    Add(0x2404, last);
    Add(0x0E70, last);
    Add(0x2405, [](Thread& t, uint16_t) { If(t, AtAddress((uint32_t)In(t))); });
    Add(0x2406, [](Thread& t, uint16_t) {
        std::string file = InText(t);
        uint32_t found = 0;
        for (Thread* o : Threads())
            if (!found && !strcasecmp(o->file.c_str(), file.c_str())) found = AddressOf(*o);
        OutIf(t, (int32_t)found, found);
    });
    Add(0x2408, [](Thread& t, uint16_t) {
        if (Thread* o = AtAddress((uint32_t)In(t))) Finish(*o);
    });
    Add(0x0D2E, [](Thread& t, uint16_t) {
        Thread* o = AtAddress((uint32_t)In(t));
        int32_t n = In(t), v = In(t);
        if (o && n >= 0 && n < 42) o->s.locals[n] = v;
    });
    Add(0x0D2F, [](Thread& t, uint16_t) {
        Thread* o = AtAddress((uint32_t)In(t));
        int32_t n = In(t);
        Out(t, o && n >= 0 && n < 42 ? o->s.locals[n] : 0);
    });
    Add(0x0F0A, [](Thread& t, uint16_t) {  // RETURN_TIMES: out of that many GOSUBs at once
        int32_t n = In(t);
        if (t.ended || n <= 0) return;
        if (n > t.s.sp) return End(t, Why::MISTAKE, "a RETURN without its GOSUB");
        t.s.sp = (uint16_t)(t.s.sp - n);
        t.s.ip = t.s.stack[t.s.sp];
    });

    // variables of all the scripts together
    Add(0x0DDC, [](Thread& t, uint16_t) {
        int32_t n = In(t), v = In(t);
        if (!t.ended && (g_shared.size() < 10000 || g_shared.count(n))) g_shared[n] = v;
    });
    Add(0x0DDD, [](Thread& t, uint16_t) {
        int32_t* to = Var(t);
        auto it = g_shared.find(In(t));
        if (!t.ended) *to = it == g_shared.end() ? 0 : it->second;
    });
    Add(0x0AB3, [](Thread& t, uint16_t) {
        int32_t n = In(t), v = In(t);
        if (n >= 0 && n < 0x400) g_pcShared[n] = v;
    });
    Add(0x0AB4, [](Thread& t, uint16_t) {
        int32_t n = In(t);
        Out(t, n >= 0 && n < 0x400 ? g_pcShared[n] : 0);
    });
    Add(0x0CD4, [](Thread& t, uint16_t) {
        auto it = g_exports.find(InText(t));
        int32_t v = it == g_exports.end() ? 0 : it->second;
        OutIf(t, v, v);
    });
    Add(0x0CD5, [](Thread& t, uint16_t) {
        int at;
        if (Label(t, In(t), at)) g_exports.insert({InText(t), (int32_t)(t.code->window + at)});
    });
    Add(0x0CD6, [](Thread& t, uint16_t) {
        int32_t v = In(t);
        g_exports.insert({InText(t), v});
    });
    Add(0x0CD7, [](Thread& t, uint16_t) {
        auto v = (int32_t)memory::OfVariable(Var(t));
        g_exports.insert({InText(t), v});
    });
    Add(0x3A18, [](Thread& t, uint16_t) {
        int32_t v = In(t), n = In(t);
        if (n >= 0 && n < 32) t.own[n] = v;
    });
    Add(0x3A19, [](Thread& t, uint16_t) {
        int32_t n = In(t);
        Out(t, n >= 0 && n < 32 ? t.own[n] : 0);
    });

    // the screen's points; the phone's CLEO names the variable first
    Add(0x0DE0, [](Thread& t, uint16_t) {
        int32_t* to = Var(t);
        int32_t point = In(t), milliseconds = In(t);
        Fingers f;
        FingersNow(f);
        if (!t.ended) *to = f.Held(point, milliseconds, RealMs());
    });
    Add(0x0DE1, [](Thread& t, uint16_t) {
        int32_t* to = Var(t);
        int32_t a = In(t), b = In(t), least = In(t), most = In(t);
        Fingers f;
        FingersNow(f);
        if (!t.ended) *to = f.Slid(a, b, least, most, RealMs());
    });
    Add(0x0DE2, [](Thread& t, uint16_t) { Out(t, 0); });  // the phone's menu button: no phone of Android 9 and later has one
    Add(0x0DE3, [](Thread& t, uint16_t) {
        Out(t, 0);
        In(t);
    });
    Add(0x0DD5, [](Thread& t, uint16_t) { Out(t, 1); });   // the platform: Android
    Add(0x0DD6, [](Thread& t, uint16_t) { Out(t, 17); });  // the game: CLEO's VER_GTASA_2_00_OR_HIGHER
    Add(0x0DDB, [](Thread& t, uint16_t) {
        for (int i = 0; i < 3; ++i) Out(t, 0);
    });

    // the mods
    Add(0x3A00, [](Thread& t, uint16_t) {
        bool has = HasMod(InText(t), "");
        OutIf(t, has, has);
    });
    Add(0x3A01, [](Thread& t, uint16_t) {
        std::string name = InText(t);
        bool has = HasMod(name, InText(t));
        OutIf(t, has, has);
    });
    Add(0x3A0E, [](Thread& t, uint16_t) { If(t, Known((uint16_t)In(t))); });
}

}  // namespace coop::cleo
