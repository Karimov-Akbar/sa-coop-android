#include "features/cleo/Cleo.h"

#include <dirent.h>
#include <strings.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <tuple>
#include <utility>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "features/cleo/CleoGuard.h"
#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"

namespace coop::cleo {

namespace {

constexpr int kMaxThreads = 128;
// in one frame: some scripts decrypt their own code at their start, a byte at a time, 410 000 commands (22.12: eight of 28
// were ended at 98% of it by a limit of 400 000)
constexpr int kMaxCommands = 4000000;
constexpr size_t kMaxFile = 0x100000;  // one script's window of CleoMemory.h; the largest known has 240 KB
constexpr size_t kTail = 512;  // more than any one parameter has: a text of 255 letters
constexpr uint16_t kFirstOurs = 0x0A8C;  // the game's own commands end before it (five of its own after it: CleoFlowCommands)

std::string g_dir;
std::vector<std::unique_ptr<Thread>> g_threads;
Thread* g_byId[memory::kMaxIds] = {};
int g_nextId = 0;
Command g_commands[0x8000] = {};
std::set<std::string> g_broke;  // the files ended by us
std::set<std::string> g_told;   // of them those the player was told of in this world
bool g_startDue = false;

const uint8_t* g_space = nullptr;  // CTheScripts::ScriptSpace
const uint32_t* g_time = nullptr;
const float* g_step = nullptr;
void (*ScriptInit)(void*) = nullptr;
int8_t (*ProcessOneCommand)(void*) = nullptr;

// ---- files

bool Ends(const std::string& name, const char* with) {
    size_t n = strlen(with);
    return name.size() > n && !strcasecmp(name.c_str() + name.size() - n, with);
}

std::vector<std::string> Files(const char* ext) {
    std::vector<std::string> out;
    if (DIR* d = opendir(g_dir.c_str())) {
        while (dirent* e = readdir(d))
            if (Ends(e->d_name, ext)) out.push_back(e->d_name);
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

size_t Read(const std::string& name, std::vector<uint8_t>& out) {  // its size, 0 for none or one too large
    static std::vector<uint8_t> buffer(kMaxFile + 1);
    size_t n = 0;
    if (FILE* f = fopen((g_dir + name).c_str(), "rb")) {
        n = fread(buffer.data(), 1, buffer.size(), f);
        fclose(f);
    }
    if (n > kMaxFile) n = 0;
    out.assign(buffer.begin(), buffer.begin() + (ptrdiff_t)n);
    out.resize(n + kTail);
    return n;
}

// ---- texts: a line of an .fxt is a key, a space and the text

int16_t* (*o_textGet)(void*, const char*) = nullptr;
int16_t* H_textGet(void* text, const char* key) {
    const int16_t* ours = key ? LabelText(key) : nullptr;
    return ours ? const_cast<int16_t*>(ours) : o_textGet(text, key);
}

void ReadTexts() {
    for (const std::string& name : Files(".fxt")) {
        std::vector<uint8_t> d;
        for (size_t at = 0, size = Read(name, d); at < size;) {
            size_t end = at;
            while (end < size && d[end] != '\n') ++end;
            std::string line((const char*)&d[at], end - at);
            at = end + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            size_t space = line.find_first_of(" \t");
            if (line.empty() || line[0] == '#' || space == std::string::npos || space == 0 || space > 31) continue;
            size_t from = line.find_first_not_of(" \t", space);
            std::string key = line.substr(0, space);
            if (from != std::string::npos && !LabelText(key.c_str())) SetLabel(key, line.substr(from));
        }
    }
}

// ---- what the scripts asked the game to load. CScriptResourceManager lists that under the address of the script, a save
// keeps the list with that address as the number of one of the game's own threads, and the phone saves at every pause. An
// address of ours would be a wrong number there: the save after that one's load fell on it (seen in the code, 22.12.2026).

constexpr int kResources = 75, kResourceSize = 0x18;  // its number 0, its script 8, its kind 0x10 (2: a model)
std::set<std::tuple<int, uint32_t, const void*>> g_loaded;

void (*o_keepLoaded)(void*, int, uint32_t, void*) = nullptr;
void H_keepLoaded(void* list, int id, uint32_t kind, void* script) {
    if (game::IsOutside(script)) g_loaded.insert({id, kind, script});
    else o_keepLoaded(list, id, kind, script);
}

bool (*o_letGo)(void*, int, uint32_t, void*) = nullptr;
bool H_letGo(void* list, int id, uint32_t kind, void* script) {  // true: no other script wants it, and the game unloads it
    g_loaded.erase({id, kind, script});
    bool last = o_letGo(list, id, kind, script);
    auto it = g_loaded.lower_bound({id, kind, nullptr});
    return last && (it == g_loaded.end() || std::get<0>(*it) != id || std::get<1>(*it) != kind);
}

void MendLoaded() {  // of a save made before that
    static auto* list = (uint8_t*)game::Addr("_ZN11CTheScripts21ScriptResourceManagerE");
    static const auto* threads = (const uint8_t*)game::Addr("_ZN11CTheScripts12ScriptsArrayE");
    static auto held = game::Fn<bool (*)(void*, int, uint32_t)>("_ZN22CScriptResourceManager24HasResourceBeenRequestedEij");
    static auto unload = game::Fn<void (*)(int)>("_ZN10CStreaming28SetMissionDoesntRequireModelEi");
    for (int i = 0; list && threads && held && unload && i < kResources; ++i) {
        uint8_t* r = list + i * kResourceSize;
        uint16_t kind = game::Field<uint16_t>(r, 0x10);
        ptrdiff_t at = game::Field<uint8_t*>(r, 8) - threads;
        if (!kind || (at >= 0 && at < 96 * (ptrdiff_t)sizeof(Script) && at % sizeof(Script) == 0)) continue;
        int id = game::Field<int>(r, 0);
        game::Field<int>(r, 0) = -1;
        game::Field<void*>(r, 8) = nullptr;
        game::Field<uint16_t>(r, 0x10) = 0;
        LOGI("CLEO: the save held %d of kind %d for a script that is none of the game's: let go", id, kind);
        if (kind == 2 && !held(list, id, kind)) unload(id);
    }
}

// ---- the world

void (*o_init)() = nullptr;
void H_init() {  // a new world, or a loaded one: the variables and the things the scripts had are gone
    o_init();
    g_threads.clear();
    std::fill(std::begin(g_byId), std::end(g_byId), nullptr);
    g_told.clear();
    g_loaded.clear();
    ForgetFlow();
    ForgetTexts();
    ForgetFiles();
    ForgetLists();
    ForgetWorld();
    ForgetThings();
    ForgetEvents();
    memory::Forget();
    g_startDue = true;
}

void (*o_process)() = nullptr;
double g_spent = 0;
void H_process() {  // not called while the game is paused
    o_process();
    struct Spent {
        double from = NowSeconds();
        ~Spent() { g_spent += (NowSeconds() - from) * 1000; }
    } spent;
    if (g_startDue) {
        g_startDue = false;
        MendLoaded();
        ReadTexts();
        std::vector<std::string> own = Files(".csa");
        if (!own.empty()) guard::Begun();
        for (const std::string& f : own) StartFile(f);
    }
    guard::Frame();
    if (g_threads.empty()) return;
    FlowFrame();
    ThingsFrame();
    EventsFrame();
    // CTheScripts::Process gives its threads' timers the frame's length so
    int32_t ms = (int32_t)(*g_step / 50.0f * 1000.0f);
    for (size_t i = 0, n = g_threads.size(); i < n; ++i) {  // one started by another goes from the next frame on
        Thread& t = *g_threads[i];
        if (t.ended) continue;
        t.s.timers[0] += ms;
        t.s.timers[1] += ms;
        if (*g_time >= t.s.wake) RunThread(t);
    }
    for (const auto& t : g_threads)
        if (t->ended) memory::Free(t->stack), g_byId[t->id] = nullptr;
    std::erase_if(g_threads, [](const auto& t) { return t->ended; });
}

// ---- touches

std::mutex g_touchLock;  // Android's UI thread tells, the game's asks
Fingers g_fingers;
std::atomic<bool> g_swiped{false};
constexpr int kSwipeMs = 1500;

}  // namespace

bool (*mayLaunch)() = nullptr;
bool (*hasMod)(const char*, const char*) = nullptr;
void (*onEnded)(const std::string&, Why, int) = nullptr;

// ---- threads

uint32_t Now() { return *g_time; }
uint64_t RealMs() { return NowMs(); }
const std::string& Folder() { return g_dir; }
Thread* Find(int id) { return id >= 0 && id < memory::kMaxIds && g_byId[id] && !g_byId[id]->ended ? g_byId[id] : nullptr; }

std::vector<Thread*> Threads() {
    std::vector<Thread*> out;
    for (const auto& t : g_threads)
        if (!t->ended) out.push_back(t.get());
    return out;
}

void Finish(Thread& t) { t.ended = true; }

void End(Thread& t, Why why, const char* detail) {
    if (t.ended) return;
    t.ended = true;
    uint16_t op = 0;
    if (Inside(t, t.at, 2)) memcpy(&op, t.at, 2);
    g_broke.insert(t.file);
    LOGW("CLEO: %s is ended at %d: %s", t.file.c_str(), (int)(t.at - t.s.base), detail);
    if (onEnded && g_told.insert(t.file).second) onEnded(t.file, why, op & 0x7FFF);
}

Thread* StartThread(const std::string& file, std::shared_ptr<Code> code, int at) {
    if ((int)g_threads.size() >= kMaxThreads) return nullptr;
    while (g_byId[g_nextId]) g_nextId = (g_nextId + 1) % memory::kMaxIds;
    auto t = std::make_unique<Thread>();  // all of it zeros
    ScriptInit(&t->s);
    snprintf(t->s.name, sizeof t->s.name, "%s", file.c_str());
    t->s.base = code->bytes.data();
    t->s.ip = t->at = t->s.base + at;
    t->s.active = 1;
    t->file = file;
    t->code = std::move(code);
    t->id = g_nextId;
    g_byId[g_nextId] = t.get();
    g_nextId = (g_nextId + 1) % memory::kMaxIds;
    g_threads.push_back(std::move(t));
    return g_threads.back().get();
}

Thread* StartFile(const std::string& file) {
    auto code = std::make_shared<Code>();
    code->size = Read(file, code->bytes);
    bool fits = code->size >= 2;
    Thread* t = fits && GiveWindow(code) ? StartThread(file, code, 0) : nullptr;
    if (t) {
        g_broke.erase(file);
        LOGI("CLEO: %s starts, %d bytes", file.c_str(), (int)code->size);
    } else {
        g_broke.insert(file);
        LOGW("CLEO: %s does not start: %s", file.c_str(), fits ? "too many scripts run" : "the file cannot be read");
    }
    return t;
}

// ---- the loop

void Add(uint16_t op, Command run) { g_commands[op & 0x7FFF] = run; }
bool Known(uint16_t op) { return (op & 0x7FFF) < kFirstOurs || g_commands[op & 0x7FFF]; }

void Game(Thread& t) {
    t.s.ip = t.at;
    int8_t end = ProcessOneCommand(&t.s);
    if (end == -1) return End(t, Why::COMMAND, "a command the game has not");
    if (end) t.frameOver = true;
}

// The loop of a script that never waits, for the log: its last commands, their code and the script's variables. The file is
// the player's, not ours to look into
constexpr int kLast = 16;
static_assert(kMaxCommands % kLast == 0);  // then the first of them is the oldest
void TellLoop(const Thread& t, uint8_t* const (&last)[kLast]) {
    std::string commands, code, values;
    const uint8_t *from = last[0], *to = last[0];
    for (const uint8_t* p : last) {
        uint16_t op;
        memcpy(&op, p, sizeof op);
        commands += coop::Format(" %04X at %d", op, (int)(p - t.s.base));
        from = std::min(from, p), to = std::max(to, p);
    }
    LOGW("CLEO: %s goes round here:%s", t.file.c_str(), commands.c_str());
    for (const uint8_t* p = from; p < to + 32 && p < from + 256 && Inside(t, p, 1); ++p) code += coop::Format("%02X", *p);
    for (int i = 0; i < 40; ++i)
        if (t.s.locals[i]) values += coop::Format(" %d=%X", i, (unsigned)t.s.locals[i]);
    LOGW("CLEO:   its code from %d: %s, its variables:%s", (int)(from - t.s.base), code.c_str(), values.c_str());
}

void RunThread(Thread& t) {
    game::OutsideScript scope(&t.s);
    guard::Running(t.file.c_str());
    t.frameOver = false;
    uint8_t* last[kLast];
    for (int n = 0; !t.ended && !t.frameOver; ++n) {
        t.at = t.s.ip;
        if (n == kMaxCommands) {
            End(t, Why::HANGS, "it never waits");
            TellLoop(t, last);
            break;
        }
        if (!Inside(t, t.s.ip, 2)) {
            End(t, Why::MISTAKE, "its code breaks off");
            break;
        }
        last[n % kLast] = t.at;
        uint16_t op;
        memcpy(&op, t.s.ip, 2);
        t.s.ip += 2;
        t.s.notFlag = op >> 15;
        op &= 0x7FFF;
        if (g_commands[op]) {
            g_commands[op](t, op);
        } else if (op < kFirstOurs) {
            Game(t);
        } else {
            char why[64];
            snprintf(why, sizeof why, "the command %04X is not known here", op);
            End(t, Why::COMMAND, why);
        }
        // a label at a file's first byte is 0, which the game takes for main.scm's first
        if (t.s.ip == g_space) t.s.ip = t.s.base;
    }
    guard::Running(nullptr);
}

// ---- the start

bool Any(const std::string& dir) {
    g_dir = dir;
    return !Files(".csa").empty() || !Files(".csi").empty();
}

bool Init(const std::string& dir, const std::string& broke) {
    g_dir = dir;
    if (!broke.empty()) g_broke.insert(broke);
    g_space = (const uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_time = (const uint32_t*)game::Addr("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_step = (const float*)game::Addr("_ZN6CTimer22ms_fTimeStepNonClippedE");
    ScriptInit = game::Fn<decltype(ScriptInit)>("_ZN14CRunningScript4InitEv");
    ProcessOneCommand = game::Fn<decltype(ProcessOneCommand)>("_ZN14CRunningScript17ProcessOneCommandEv");
    if (!g_space || !g_time || !g_step || !ScriptInit || !ProcessOneCommand || !game::Addr("_ZN14CRunningScript17UpdateCompareFlagEh")) return false;
    memory::Init();
    AddFlow();
    AddMemory();
    AddTexts();
    AddFiles();
    AddMath();
    AddLists();
    AddWorld();
    AddThings();
    AddDrawing();
    AddEvents();
    return game::Hook("_ZN22CScriptResourceManager20AddToResourceManagerEijP14CRunningScript", (void*)H_keepLoaded, (void**)&o_keepLoaded) &&
           game::Hook("_ZN22CScriptResourceManager25RemoveFromResourceManagerEijP14CRunningScript", (void*)H_letGo, (void**)&o_letGo) &&
           game::Hook("_ZN5CText3GetEPKc", (void*)H_textGet, (void**)&o_textGet) &&
           game::Hook("_ZN11CTheScripts4InitEv", (void*)H_init, (void**)&o_init) &&
           game::Hook("_ZN11CTheScripts7ProcessEv", (void*)H_process, (void**)&o_process);
}

double TakeSpentMs() { return std::exchange(g_spent, 0.0); }

std::vector<Item> Menu() {
    std::vector<Item> out;
    for (const std::string& f : Files(".csi")) {
        bool running = std::any_of(g_threads.begin(), g_threads.end(), [&](const auto& t) { return !t->ended && t->file == f; });
        out.push_back({f.substr(0, f.size() - 4), running, g_broke.count(f) != 0});
    }
    return out;
}

void Toggle(const std::string& name) {
    bool ran = false;
    for (auto& t : g_threads)
        if (!t->ended && Ends(t->file, ".csi") && t->file.compare(0, t->file.size() - 4, name) == 0) ran = t->ended = true;
    if (ran) return;
    for (const std::string& f : Files(".csi"))
        if (f.compare(0, f.size() - 4, name) == 0) {
            StartFile(f);
            return;
        }
}

void Touch(int type, int id, int x, int y, int width, int height, bool put) {
    if (width <= 0 || height <= 0) return;
    float px = (float)x / width, py = (float)y / height;
    uint64_t now = RealMs();
    std::lock_guard<std::mutex> lock(g_touchLock);
    if (type == 1) {
        bool held = id >= 0 && id < Fingers::kMax && g_fingers[id].held;
        g_fingers.Up(id, px, py, now);
        if (held && g_fingers.Slid(Fingers::PointOf(0.5f, 0), Fingers::PointOf(0.5f, 1), 0, kSwipeMs, now, id)) g_swiped = true;
    } else if (put) {
        g_fingers.Down(id, px, py, now);
    } else {
        g_fingers.Move(id, px, py, now);
    }
}

bool Swiped() { return g_swiped.exchange(false) && MenuFree(); }

const Fingers::Finger* FingersNow(Fingers& out) {
    std::lock_guard<std::mutex> lock(g_touchLock);
    out = g_fingers;
    return &out[0];
}

}  // namespace coop::cleo
