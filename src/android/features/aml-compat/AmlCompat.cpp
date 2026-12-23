#include "features/aml-compat/AmlCompat.h"

#include <dlfcn.h>
#include <link.h>
#include <mod/amlmod.h>
#include <mod/icfg.h>
#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "features/aml-compat/Lookup210.h"
#include "features/aml-compat/Map210.h"
#include "features/aml-compat/Middle210.h"
#include "features/aml-compat/JPatch.h"
#include "features/aml-compat/ModGuard.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/platform/apk/Apk.h"
#include "shared/platform/elf/Elf.h"

namespace coop::amlcompat {

namespace {

using namespace map210;

// AML's methods by their place in its table (third_party/aml/mod/iaml.h, the order of its virtual methods as an arm64
// build has them: the 32-bit RedirectReg(...) is not there, the ones after it stand one place earlier than the file's)
enum : int {
    M_GETLIB = 4, M_GETSYM = 5, M_HOOK = 6, M_HOOKPLT = 7, M_UNPROT = 8, M_WRITE = 9, M_READ = 10, M_NOP = 11, M_JMP = 12,
    M_RET = 13, M_GETSYM_AT = 16, M_LIBLEN = 17, M_REDIRECT = 18, M_BL = 19, M_BLX = 20, M_SCAN_LIB = 21, M_SCAN = 22,
    M_VTABLE = 25, M_HANDLE = 28, M_HANDLE_AT = 29, M_VTABLE_N = 43, M_NOP4 = 44, M_HOOKB = 46, M_HOOKBL = 47,
    M_HOOKBLX = 48, M_BRANCH = 61, M_REDIRECT_REG = 64, M_INLINE = 68,
    kMethods = 164,  // our libAML.so's (AML 1.5.0: _ZTV3AML is 0x530 bytes, two words before the methods)
};
constexpr int CFG_VALUE = 3, CFG_VALUE_INTO = 5, kCfgMethods = 10;  // AML's settings of the mods (third_party/aml/mod/icfg.h)
constexpr const char* kOld = "libGTASA.so";
constexpr const char* kGame = "libGame.so";

void** g_real = nullptr;   // AML's table
void* g_table[kMethods];    // AML's with ours in it: the AML object every mod shares points at it
uintptr_t g_game = 0, g_gameLen = 0;
void* g_gameHandle = nullptr;
uint8_t* g_copy = nullptr;  // 2.10's places as the mods see them: zeros but its GOT, whose slots hold this build's pointers
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
bool g_reported = false;

// a mod that asked for libGTASA.so, and what came of its places
enum Op : uint8_t { OP_HOOK, OP_SLOT, OP_CALL, OP_WRITE, OP_READ, OP_UNPROT, OP_NOP, OP_JUMP, OP_RET, OP_VTABLE };
const char* const kOpName[] = {"hook", "slot hook", "call hook", "write", "read", "unprotect", "nop", "jump", "ret", "vtable hook"};
struct Mod {
    uintptr_t base;
    char name[48];
    bool old, lacks;  // lacks: its own files are not there, it got no game (Lacks)
    uint32_t done, left;
    uint32_t leftAt[8];
    uint8_t leftOp[8];
};
Mod g_mods[32];
int g_modCount = 0;

struct Lock {
    Lock() {
        while (g_lock.test_and_set(std::memory_order_acquire)) {
        }
    }
    ~Lock() { g_lock.clear(std::memory_order_release); }
};

// dladdr before the lock: it takes the linker's, which a mod's static constructor calling us holds already
struct Caller {
    Dl_info di = {};
    explicit Caller(const void* code) {
        if (!dladdr(code, &di)) di = {};
    }
};

Mod* ModOf(const Caller& from) {  // under the lock
    const Dl_info& di = from.di;
    if (!di.dli_fbase) return nullptr;
    uintptr_t base = (uintptr_t)di.dli_fbase;
    for (int i = 0; i < g_modCount; ++i)
        if (g_mods[i].base == base) return &g_mods[i];
    if (g_modCount == (int)(sizeof g_mods / sizeof g_mods[0])) return nullptr;
    Mod& m = g_mods[g_modCount++];
    memset(&m, 0, sizeof m);
    m.base = base;
    const char* file = di.dli_fname ? strrchr(di.dli_fname, '/') : nullptr;
    snprintf(m.name, sizeof m.name, "%s", file ? file + 1 : (di.dli_fname ? di.dli_fname : "?"));
    return &m;
}

// ---- a feature of a mod goes in whole or not at all
//
// Changes that belong together used to go in by half: a mod made a call a NOP and put its own code elsewhere, the first
// was carried over, the second not, and the game had neither (20.12, 31 of 221 features of JPatch 1.11). So every change is
// kept with what was there before, and one that misses a part is taken back (Settle). Which belong together: those a mod
// makes between two readings of its settings ("if FixX is on: ..."), when it has two such groups or more; otherwise only
// those inside one function of 2.10, so that a mod without settings keeps what works.

// a piece of code behind the copy that goes on elsewhere: ldr x16, [target]; br x16, or through a way of kMiddle, the
// target in x17 (ldr x16, [way]; ldr x17, [target]; br x16). A hook of a mod is put in through one: to take the hook back
// the target becomes what was hooked, whoever hooked the same place since
struct Stub {
    uint32_t code[4];
    uint64_t way, target;
};
constexpr size_t kStubs = 2048;
Stub* g_stubs = nullptr;
size_t g_stubCount = 0;

Stub* NewStub(const void* target, void (*way)() = nullptr) {  // under the lock
    if (!g_stubs || g_stubCount == kStubs) return nullptr;
    Stub* s = &g_stubs[g_stubCount++];
    const uint32_t plain[4] = {0x580000D0, 0xD61F0200, 0xD503201F, 0xD503201F}, through[4] = {0x58000090, 0x580000B1, 0xD61F0200, 0xD503201F};
    memcpy(s->code, way ? through : plain, sizeof s->code);
    s->way = (uint64_t)way, s->target = (uint64_t)target;
    __builtin___clear_cache((char*)s->code, (char*)(s->code + 4));
    return s;
}

struct Change {
    int mod;            // of g_mods
    uint16_t feature;   // of g_features, 0: made before the mod read a setting
    Op op;
    bool ok, back;      // back: taken back
    uint32_t at, fn;    // the place in 2.10 (0: the mod found it by a name), the function of 2.10 it lies inside of
    uintptr_t where;    // in this build
    std::vector<uint8_t> was, is;
    Stub* stub;         // a hook instead
    uint64_t original;
};
// constinit: mods change the game while AML loads them, this library's own constructors may come later
constinit std::vector<Change> g_changes;
struct Feature {
    std::string name;  // the setting read before its changes
    bool told;
};
constinit std::vector<Feature> g_features;
struct {
    char key[48];       // the setting read last, "" once a change was made after it
    uint16_t feature;
} g_reading[sizeof g_mods / sizeof g_mods[0]];
bool g_settled = false;  // the game runs: no change is kept any more
int g_absent = -1;       // the mod whose last name was of a library 2.10 has beside it and this build has not (libSCAnd.so)

int KnownMod(const Caller& from) {  // under the lock; -1: none that asked for 2.10's game
    for (int i = 0; i < g_modCount; ++i)
        if (g_mods[i].old && g_mods[i].base == (uintptr_t)from.di.dli_fbase) return i;
    return -1;
}

// the function of 2.10 around a place in its middle; 0 for a function's start, a variable, a constant
uint32_t FunctionAround(uint32_t at) {
    if (at >= kCode210End) return 0;
    auto f = std::upper_bound(kFuncs, kFuncs + kFuncCount, at, [](uint32_t a, const uint32_t (&row)[2]) { return a < row[0]; });
    auto l = std::upper_bound(kLost, kLost + kLostCount, at);
    uint32_t start = std::max(f != kFuncs ? f[-1][0] : 0, l != kLost ? l[-1] : 0);
    return start == at ? 0 : start;
}

void Keep(const Caller& from, Change c) {
    Lock lock;
    int mod = g_settled ? -1 : KnownMod(from);
    if (mod < 0) return;
    auto& r = g_reading[mod];
    if (r.key[0]) {
        g_features.push_back({r.key, false});
        r.feature = (uint16_t)g_features.size(), r.key[0] = 0;
    }
    c.mod = mod, c.feature = r.feature, c.fn = c.at ? FunctionAround(c.at) : 0;
    g_changes.push_back(std::move(c));
}

bool InGame(uintptr_t a) { return a >= g_game && a < g_game + g_gameLen; }

// makes a change of `size` bytes at `to` of this build, with what was there kept
template <typename F>
auto Changed(const void* caller, Op op, uint32_t at, uintptr_t to, size_t size, F&& make) {
    if (g_settled || !g_copy || !InGame(to) || !InGame(to + size)) return make();
    std::vector<uint8_t> was((const uint8_t*)to, (const uint8_t*)to + size);
    struct After {  // `make` may return nothing
        const void* caller;
        Op op;
        uint32_t at;
        uintptr_t to;
        std::vector<uint8_t>& was;
        ~After() {
            std::vector<uint8_t> is((const uint8_t*)to, (const uint8_t*)to + was.size());
            Keep(Caller(caller), {0, 0, op, true, false, at, 0, to, std::move(was), std::move(is), nullptr, 0});
        }
    } after{caller, op, at, to, was};
    return make();
}

void Note(const void* caller, Op op, uint32_t at, bool ok) {
    Caller from(caller);
    if (!ok && op != OP_READ) Keep(from, {0, 0, op, false, false, at, 0, 0, {}, {}, nullptr, 0});
    Lock lock;
    Mod* m = ModOf(from);
    if (!m) return;
    if (ok) {
        ++m->done;
        return;
    }
    if (m->left < sizeof m->leftAt / sizeof m->leftAt[0]) m->leftAt[m->left] = at, m->leftOp[m->left] = op;
    ++m->left;
    if (g_reported && m->left <= 8)  // after the start: said as it happens
        LOGW("AML mod %s (made for 2.10): its %s at 0x%X of 2.10 has no place here, left out", m->name, kOpName[op], at);
}
#define CALLER __builtin_return_address(0)

template <typename R, typename... A>
R Real(int i, void* self, A... a) {
    return ((R(*)(void*, A...))g_real[i])(self, a...);
}

// An address no mod means: null, or a small number added to a null (a library or a symbol that is not here). AML writes
// and hooks there as told and the game falls: JPatch 1.11.0 did at its start (memcpy to 0, 18.12). Nothing of an arm64
// process lies that low.
bool Nowhere(uintptr_t a) { return a < 0x1000000; }

bool InCopy(uintptr_t a) { return g_copy && a >= (uintptr_t)g_copy && a < (uintptr_t)g_copy + kSpan; }

enum Want : unsigned { START = 1, CALL = 2, SLOT = 4, DATA = 8, ANY = 15 };

// A function of 2.10 called by its number (pGTASA + 0x...): the call lands in our copy, where a branch at the
// function's start goes on to this build's function, or to a "return 0" where there is none. Behind the copy: that
// answer, then a jump of 16 bytes for each function.
constexpr size_t kAnswer = 16, kJump = 16;
size_t StubsAt() { return kSpan + ((kAnswer + kFuncCount * kJump + 0xFFFF) & ~(size_t)0xFFFF); }
size_t CopySize() { return StubsAt() + kStubs * sizeof(Stub); }

void MakeCallable(uint8_t* copy) {
    const uint32_t answer[4] = {0xAA1F03E0, 0x9E6703E0, 0xD65F03C0, 0xD503201F};  // mov x0, xzr; fmov d0, xzr; ret; nop
    uint8_t* at = copy + kSpan;
    memcpy(at, answer, sizeof answer);
    auto branch = [copy](uint32_t from, const uint8_t* to) {
        uint32_t w = 0x14000000;
        if (AimBranch(w, (uintptr_t)copy + from, (uintptr_t)to)) memcpy(copy + from, &w, sizeof w);
    };
    for (size_t i = 0; i < kLostCount; ++i) branch(kLost[i], at);
    uint8_t* jump = at + kAnswer;
    for (size_t i = 0; i < kFuncCount; ++i, jump += kJump) {
        const uint32_t go[2] = {0x58000050, 0xD61F0200};  // ldr x16, #8; br x16
        uint64_t to = g_game + kFuncs[i][1];
        memcpy(jump, go, sizeof go);
        memcpy(jump + sizeof go, &to, sizeof to);
        branch(kFuncs[i][0], jump);
    }
    // where a mod's code in the middle of a function comes back to by its number (kMiddle)
    g_stubs = (Stub*)(copy + StubsAt());
    for (size_t i = 0; i < kMiddleCount; ++i)
        if (Stub* s = kMiddle[i].takes ? nullptr : NewStub((const void*)(g_game + kMiddle[i].to), kMiddle[i].way))
            branch(kMiddle[i].from, (const uint8_t*)s);
    __builtin___clear_cache((char*)copy, (char*)copy + CopySize());
    if (mprotect(copy, CopySize(), PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        LOGW("AML mods of 2.10: no calls by a number of 2.10 (%d)", errno);
}

// A place of 2.10 (an address in our copy) in this build; 0: none of the wanted kinds carries over
uintptr_t Place(uintptr_t addr, unsigned want) {
    uint32_t off = (uint32_t)(addr - (uintptr_t)g_copy);
    if (want & SLOT)
        if (const uint32_t* s = Exact(kSlots, kSlotCount, off); s && s[2] == 0) return g_game + s[1];
    if (want & START)
        if (const uint32_t* f = Exact(kFuncs, kFuncCount, off)) return g_game + f[1];
    if (want & CALL)
        if (const uint32_t* c = Exact(kCalls, kCallCount, off)) return g_game + c[1];
    if (want & DATA)
        if (const uint32_t* o = ObjectAt(off)) return g_game + o[2] + (off - o[0]);
    return 0;
}

// a pointer a mod writes or jumps to: a function or a variable of 2.10 by this build's, anything else as it is
uintptr_t Value(uintptr_t v) { return InCopy(v) ? Place(v, START | DATA) : v; }

// our copy of 2.10's space, made the first time a mod asks for libGTASA.so
uintptr_t Copy() {
    if (g_copy) return (uintptr_t)g_copy;
    if (!g_game) return 0;
    void* m = mmap(nullptr, CopySize(), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) return 0;
    auto* copy = (uint8_t*)m;
    // aml-psdk reads every variable through its GOT slot (DECL_*_PLT): those slots hold this build's pointers
    for (size_t i = 0; i < kSlotCount; ++i) {
        uintptr_t v = kSlots[i][2] == 0 ? *(const uintptr_t*)(g_game + kSlots[i][1]) : g_game + kSlots[i][1];
        memcpy(copy + kSlots[i][0], &v, sizeof v);
    }
    for (size_t i = 0; i < kNamedSlotCount; ++i) {  // libc's and the like; AML's handle is xDL's, not dlopen's
        uintptr_t v = (uintptr_t)dlsym(RTLD_DEFAULT, kNamedSlots[i].name);
        if (!v && g_gameHandle) v = Real<uintptr_t>(M_GETSYM, (void*)aml, g_gameHandle, kNamedSlots[i].name);
        memcpy(copy + kNamedSlots[i].at, &v, sizeof v);
    }
    // StorageRootBuffer, char[512]: a std::string of another name here. JPatch looks for the player's own radio tracks by it
    if (const char* files = aml->GetAndroidDataPath()) {
        size_t n = strlen(files);
        snprintf((char*)copy + 0x8B46A8, 512, "%.*s", (int)(n && files[n - 1] == '/' ? n - 1 : n), files);
    }
    MakeCallable(copy);
    g_copy = copy;
    return (uintptr_t)g_copy;
}

// A B or BL a mod wrote for 2.10's place `from` (in our copy): the same target from `to`, this build's place
bool Retarget(uint32_t& w, uintptr_t from, uintptr_t to) {
    uintptr_t target = Value(BranchTarget(w, from));
    return target && AimBranch(w, to, target);
}

// Code a mod writes at 2.10's place: at a function's start any instructions (branches aimed again); at a call one
// instruction (a NOP, another call, or a value instead of the call's); nothing inside the code (another compiler built
// 2.11.311: other registers, other order)
bool CodeFor(uintptr_t addr, uintptr_t to, const uint8_t* src, size_t size, bool start, uint8_t* out) {
    if (size % 4 || (!start && size != 4)) return false;
    for (size_t i = 0; i < size; i += 4) {
        uint32_t w;
        memcpy(&w, src + i, 4);
        if (IsBranch(w)) {
            if (!Retarget(w, addr + i, to + i)) return false;
        } else if (PcRelative(w)) {
            return false;
        }
        memcpy(out + i, &w, 4);
    }
    return true;
}

// The Russian of SanLTD (libSanLTDActivator64.so) destroys the game's font before it looks for its own, which is in files
// of its archive: with the library alone in mods/ the game fell at its start (18.12)
bool Lacks(const char* mod) {
    return strcasestr(mod, "sanltd") && !apk::PlayerHas("texdb/sanltd_fonts/sanltd_fonts.txt");
}

// a mod asks for the game of 2.10; false: it gets none, and every place it names is then nowhere
bool GameFor(const void* caller) {
    Caller from(caller);
    const char* file = from.di.dli_fname ? strrchr(from.di.dli_fname, '/') : nullptr;
    bool lacks = file && Lacks(file + 1);  // before the lock: it opens the loader
    Lock lock;
    if (Mod* m = ModOf(from)) m->old = true, m->lacks = lacks;
    return !lacks;
}

// ---- AML's methods

uintptr_t H_getLib(void* self, const char* lib) {
    if (!lib || strcmp(lib, kOld) != 0) return Real<uintptr_t>(M_GETLIB, self, lib);
    if (uintptr_t real = Real<uintptr_t>(M_GETLIB, self, lib)) return real;  // a 2.10 game after all
    return GameFor(CALLER) ? Copy() : 0;
}
void* H_handle(void* self, const char* lib) {
    if (lib && !strcmp(lib, kOld)) {
        if (void* real = Real<void*>(M_HANDLE, self, lib)) return real;
        return GameFor(CALLER) ? g_gameHandle : nullptr;
    }
    return Real<void*>(M_HANDLE, self, lib);
}
void* H_handleAt(void* self, uintptr_t addr) { return InCopy(addr) ? g_gameHandle : Real<void*>(M_HANDLE_AT, self, addr); }
uintptr_t H_libLen(void* self, const char* lib) {
    if (lib && !strcmp(lib, kOld) && !Real<uintptr_t>(M_GETLIB, self, lib)) return Copy() ? kSpan : 0;
    return Real<uintptr_t>(M_LIBLEN, self, lib);
}
// OpenAL is inside of 2.10, beside this build
uintptr_t OpenAl(const char* name) {
    if (strncmp(name, "al", 2) != 0) return 0;
    static void* lib = dlopen("libopenal.so", RTLD_NOW | RTLD_NOLOAD);
    return lib ? (uintptr_t)dlsym(lib, name) : 0;
}
// what 2.10 has and this build has not: its place in our copy (a variable reads zeros, a function answers 0), for a mod
// made for 2.10 alone: this mod asks to learn whether the game has it
uintptr_t GoneFor(const char* sym, const void* caller) {
    uint32_t at = sym ? Gone(sym) : 0;
    if (!at) return 0;
    Caller from(caller);
    {
        Lock lock;
        Mod* m = ModOf(from);
        if (!m || !m->old) return 0;
    }
    if (uintptr_t a = OpenAl(sym)) return a;
    return Copy() ? (uintptr_t)g_copy + at : 0;
}
uintptr_t H_getSym(void* self, void* handle, const char* sym) {
    uintptr_t a = Real<uintptr_t>(M_GETSYM, self, handle, sym);
    g_absent = -1;
    if (!handle) {
        Caller from(CALLER);
        Lock lock;
        g_absent = KnownMod(from);
    }
    if (a || !handle || handle != g_gameHandle) return a;
    std::string buf;
    if (CanonName(sym, buf)) a = Real<uintptr_t>(M_GETSYM, self, handle, buf.c_str());
    return a ? a : GoneFor(sym, CALLER);
}
uintptr_t H_getSymAt(void* self, uintptr_t lib, const char* sym) {
    if (InCopy(lib)) lib = g_game;
    uintptr_t a = Real<uintptr_t>(M_GETSYM_AT, self, lib, sym);
    if (a || lib != g_game) return a;
    std::string buf;
    if (CanonName(sym, buf)) a = Real<uintptr_t>(M_GETSYM_AT, self, lib, buf.c_str());
    return a ? a : GoneFor(sym, CALLER);
}
// a place that is nowhere: left out and said, true; and one of kNothing or of a library that is not here: done as it is
bool Skip(uintptr_t a, Op op, const void* caller) {
    uint32_t at = (uint32_t)(InCopy(a) ? a - (uintptr_t)g_copy : a);
    bool done = InCopy(a) && op != OP_READ && NothingAt(at);
    if (!done && !Nowhere(a)) return false;
    if (!a && g_absent >= 0) {
        Caller from(caller);
        Lock lock;
        done = KnownMod(from) == g_absent;
    }
    Note(caller, op, at, done);
    return true;
}

// An argument the function does not use is left out of its calls by 2.11.311's compiler: a mod's hook of that function
// gets what the register last held, and one that reads it falls (19.12: a ragdoll mod at every punch, FightHitPed's
// fourth argument was 255). 15 functions of the game lost one this way (2.10's calls set it, this build's do not); a mod
// reads memory by three of them, and gets there a value of its own kind instead.
using game::CVector;
using game::Field;
CVector PlaceOf(const void* entity) {  // CPlaceable: its matrix's place, or its simple one
    auto* m = Field<const uint8_t*>(entity, 0x18);
    return m ? Field<CVector>(m, 0x30) : Field<CVector>(entity, 0x08);
}
// a reference of a caller's that passes one: to a local of its, above this frame
bool OnStack(const void* p) {
    uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    return (uintptr_t)p > here && (uintptr_t)p - here < 0x20000;
}
// CTaskSimpleFight::FightHitPed(CPed* ped, CPed* hit, CVector& at, CVector& delta, short piece): delta goes from the
// blow to the middle of the part of the body it met, here to the body's, 0.3 m at most
template <int F, int N>
struct Hit {
    static inline void* (*mod)(void*, void*, void*, CVector*, CVector*, int16_t) = nullptr;
    static void* Call(void* task, void* ped, void* hit, CVector* at, CVector* delta, int16_t piece) {
        CVector d{0.0f, 0.0f, 0.0f};
        if (!OnStack(delta)) {
            if (hit && at) {
                CVector p = PlaceOf(hit);
                d = {p.x - at->x, p.y - at->y, p.z - at->z};
                float n = __builtin_sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
                if (n > 0.3f) d = {d.x * 0.3f / n, d.y * 0.3f / n, d.z * 0.3f / n};
            }
            delta = &d;
        }
        return mod(task, ped, hit, at, delta, piece);
    }
};
// CCam::Process_1stPerson and Process_1rstPersonPedOnPC(CVector const& target, float, float, float): the player's place
template <int F, int N>
struct FirstPerson {
    static inline void (*mod)(void*, const CVector*, float, float, float) = nullptr;
    static void Call(void* cam, const CVector* target, float a, float b, float c) {
        static auto findPlayer = (void* (*)(int))Real<uintptr_t>(M_GETSYM, (void*)aml, g_gameHandle, "_Z13FindPlayerPedi");
        CVector at{0.0f, 0.0f, 0.0f};
        if (!OnStack(target)) {
            if (void* me = findPlayer ? findPlayer(-1) : nullptr) at = PlaceOf(me);
            target = &at;
        }
        mod(cam, target, a, b, c);
    }
};
struct Dropped {
    const char* name;
    uint32_t start, slot, call;  // in this build: the function, the one slot and the one call it is reached by
    struct {
        void* fn;
        void** mod;
    } wraps[4];  // one for each mod that hooks it
    int used;
};
#define WRAPS(T, F) {{(void*)&T<F, 0>::Call, (void**)&T<F, 0>::mod}, {(void*)&T<F, 1>::Call, (void**)&T<F, 1>::mod}, \
                     {(void*)&T<F, 2>::Call, (void**)&T<F, 2>::mod}, {(void*)&T<F, 3>::Call, (void**)&T<F, 3>::mod}}
Dropped g_dropped[] = {
    {"_ZN16CTaskSimpleFight11FightHitPedEP4CPedS1_R7CVectorS3_s", 0x612AC4, 0x84B728, 0x6124E4, WRAPS(Hit, 0), 0},
    {"_ZN4CCam17Process_1stPersonERK7CVectorfff", 0x45CE80, 0x845490, 0x453AD4, WRAPS(FirstPerson, 1), 0},
    {"_ZN4CCam25Process_1rstPersonPedOnPCERK7CVectorfff", 0x45F8B4, 0x845440, 0x453A10, WRAPS(FirstPerson, 2), 0},
};
#undef WRAPS
// the mod's function for a hook at `to` of this build: behind one of the above when it hooks such a function
void* Given(uintptr_t to, void* fn) {
    uintptr_t at = to - g_game;
    for (Dropped& d : g_dropped) {
        if (at != d.start && at != d.slot && at != d.call) continue;
        if (!fn || Real<uintptr_t>(M_GETSYM, (void*)aml, g_gameHandle, d.name) != g_game + d.start) return fn;
        Lock lock;
        if (d.used == (int)(sizeof d.wraps / sizeof d.wraps[0])) return fn;
        auto& w = d.wraps[d.used++];
        *w.mod = fn;
        return w.fn;
    }
    return fn;
}

// every row of kWords for the word a mod writes at `at`; false: there is none
bool WordsHere(Op op, uint32_t at, uint32_t word, const void* caller) {
    if (!WordAt(at, word)) return false;
    Note(caller, op, at, true);
    for (size_t i = 0; i < kWordCount; ++i) {
        const Word& w = kWords[i];
        if (w.from != at || w.word != word || !w.to) continue;
        uintptr_t to = g_game + w.to;
        Changed(caller, op, at, to, sizeof w.here, [&] { Real<void>(M_WRITE, (void*)aml, to, (uintptr_t)&w.here, sizeof w.here); });
    }
    return true;
}

bool HookAt(int method, Op op, unsigned want, void* self, void* where, void* fn, void** orig, const void* caller) {
    if (Skip((uintptr_t)where, op, caller)) return false;
    bool old = InCopy((uintptr_t)where);
    uint32_t at = old ? (uint32_t)((uintptr_t)where - (uintptr_t)g_copy) : 0;
    uintptr_t to = old ? Place((uintptr_t)where, want) : (uintptr_t)where;
    if (old && !to && WordsHere(op, at, kJumped, caller)) return true;  // the mod's function has nothing to do then
    if (old) Note(caller, op, at, to != 0);
    if (!to) return false;
    fn = Given(to, fn);
    Stub* stub = nullptr;
    void* own = nullptr;
    if (Caller from(caller); fn && g_copy && InGame(to)) {
        Lock lock;
        if (!g_settled && KnownMod(from) >= 0) stub = NewStub(fn);
    }
    if (stub) fn = stub;
    if (!orig) orig = &own;
    bool ok = Real<bool>(method, self, (void*)to, fn, orig);
    if (ok && old && op == OP_SLOT) memcpy(where, &fn, sizeof fn);  // our copy as the slot is now
    if (ok && stub && *orig) Keep(Caller(caller), {0, 0, op, true, false, at, 0, to, {}, {}, stub, (uint64_t)*orig});
    return ok;
}
bool H_hook(void* s, void* w, void* f, void** o) { return HookAt(M_HOOK, OP_HOOK, START, s, w, f, o, CALLER); }
bool H_hookPlt(void* s, void* w, void* f, void** o) { return HookAt(M_HOOKPLT, OP_SLOT, SLOT, s, w, f, o, CALLER); }
bool H_hookB(void* s, void* w, void* f, void** o) { return HookAt(M_HOOKB, OP_CALL, CALL, s, w, f, o, CALLER); }
bool H_hookBl(void* s, void* w, void* f, void** o) { return HookAt(M_HOOKBL, OP_CALL, CALL, s, w, f, o, CALLER); }
bool H_hookBlx(void* s, void* w, void* f, void** o) { return HookAt(M_HOOKBLX, OP_CALL, CALL, s, w, f, o, CALLER); }
void* H_inline(void* self, void* fn, void* newFn, bool shortHook) {
    if (Skip((uintptr_t)fn, OP_HOOK, CALLER)) return nullptr;
    if (!InCopy((uintptr_t)fn)) return Real<void*>(M_INLINE, self, fn, newFn, shortHook);
    uintptr_t to = Place((uintptr_t)fn, START);
    Note(CALLER, OP_HOOK, (uint32_t)((uintptr_t)fn - (uintptr_t)g_copy), to != 0);
    return to ? Real<void*>(M_INLINE, self, (void*)to, newFn, shortHook) : nullptr;
}

// a vtable of 2.10's in our copy: this build's, when its slot `num` is the same method's there
uintptr_t Vtable(uintptr_t ptr, unsigned num, unsigned count) {
    uintptr_t to = Place(ptr, DATA);
    for (unsigned i = 0; to && i < count; ++i)
        if (Place(ptr + (uintptr_t)(num + i) * sizeof(void*), SLOT) != to + (uintptr_t)(num + i) * sizeof(void*)) to = 0;
    return to;
}
void H_vtable(void* self, void* ptr, unsigned num, void* fn, void** orig, bool inst) {
    if (Skip((uintptr_t)ptr, OP_VTABLE, CALLER)) return;
    if (!InCopy((uintptr_t)ptr)) return Real<void>(M_VTABLE, self, ptr, num, fn, orig, inst);
    uintptr_t to = Vtable((uintptr_t)ptr, num, 1);
    uint32_t at = (uint32_t)((uintptr_t)ptr - (uintptr_t)g_copy);
    Note(CALLER, OP_VTABLE, at, to != 0);
    if (to) Changed(CALLER, OP_VTABLE, at, to + num * sizeof(void*), sizeof(void*), [&] { Real<void>(M_VTABLE, self, (void*)to, num, fn, orig, inst); });
}
void H_vtableN(void* self, void* ptr, unsigned num, unsigned count, void* fn, void** orig, bool inst) {
    if (Skip((uintptr_t)ptr, OP_VTABLE, CALLER)) return;
    if (!InCopy((uintptr_t)ptr)) return Real<void>(M_VTABLE_N, self, ptr, num, count, fn, orig, inst);
    uintptr_t to = Vtable((uintptr_t)ptr, num, count ? count : 1);
    uint32_t at = (uint32_t)((uintptr_t)ptr - (uintptr_t)g_copy);
    Note(CALLER, OP_VTABLE, at, to != 0);
    if (to)
        Changed(CALLER, OP_VTABLE, at, to + num * sizeof(void*), (count ? count : 1) * sizeof(void*),
                [&] { Real<void>(M_VTABLE_N, self, (void*)to, num, count, fn, orig, inst); });
}

int H_unprot(void* self, uintptr_t addr, size_t len) {
    if (Skip(addr, OP_UNPROT, CALLER)) return 0;
    if (!InCopy(addr)) return Real<int>(M_UNPROT, self, addr, len);
    uint32_t at = (uint32_t)(addr - (uintptr_t)g_copy);
    if (WordsHere(OP_UNPROT, at, kOpened, CALLER)) return 0;
    uintptr_t to = Place(addr, ANY);
    if (!to && (TextAt(at, 1) || MiddleAt(at) || std::any_of(kWords, kWords + kWordCount, [at](const Word& w) { return w.from == at; })))
        return 0;  // the write or the jump itself opens the place here
    Note(CALLER, OP_UNPROT, at, to != 0);
    return to ? Real<int>(M_UNPROT, self, to, len) : 0;  // our copy is writable as it is
}

void H_write(void* self, uintptr_t dest, uintptr_t src, size_t size) {
    if (Skip(dest, OP_WRITE, CALLER) || Skip(src, OP_WRITE, CALLER)) return;
    uintptr_t value;
    // a pointer of 2.10 into this build's memory (a slot or a vtable it found by a name): this build's
    if (!InCopy(dest)) {
        if (size == sizeof value && src) {
            memcpy(&value, (const void*)src, sizeof value);
            if (InCopy(value)) {
                uintptr_t to = Value(value);
                Note(CALLER, OP_WRITE, (uint32_t)(value - (uintptr_t)g_copy), to != 0);
                if (!to) return;
                return Changed(CALLER, OP_WRITE, 0, dest, size, [&] { Real<void>(M_WRITE, self, dest, (uintptr_t)&to, size); });
            }
        }
        return Changed(CALLER, OP_WRITE, 0, dest, size, [&] { Real<void>(M_WRITE, self, dest, src, size); });
    }
    uint32_t at = (uint32_t)(dest - (uintptr_t)g_copy);
    if (uintptr_t to = Place(dest, SLOT | DATA)) {
        const uint8_t* bytes = (const uint8_t*)src;
        if (size == sizeof value && dest % sizeof value == 0) {
            memcpy(&value, bytes, sizeof value);
            if (InCopy(value) && !(value = Value(value))) {  // a pointer to 2.10's place with none here: not a null
                Note(CALLER, OP_WRITE, at, false);
                return;
            }
            bytes = (const uint8_t*)&value;
        }
        Note(CALLER, OP_WRITE, at, true);
        Changed(CALLER, OP_WRITE, at, to, size, [&] { Real<void>(M_WRITE, self, to, (uintptr_t)bytes, size); });
        memcpy((void*)dest, bytes, size);  // our copy as the place is now, for a mod that reads it itself
        return;
    }
    if (uint32_t text = TextAt(at, size)) {  // another text over one of the game's
        Note(CALLER, OP_WRITE, at, true);
        Changed(CALLER, OP_WRITE, at, g_game + text, size, [&] { Real<void>(M_WRITE, self, g_game + text, src, size); });
        memcpy((void*)dest, (const void*)src, size);
        return;
    }
    if (uint32_t word = 0; size >= sizeof word) {  // a longer piece is known by its first word
        memcpy(&word, (const void*)src, sizeof word);
        if (WordsHere(OP_WRITE, at, word, CALLER)) return;
    }
    uint8_t code[64];
    uintptr_t start = Place(dest, START), call = start ? 0 : Place(dest, CALL);
    uintptr_t to = start ? start : call;
    bool ok = to && size <= sizeof code && CodeFor(dest, to, (const uint8_t*)src, size, start != 0, code);
    Note(CALLER, OP_WRITE, at, ok);
    if (ok) Changed(CALLER, OP_WRITE, at, to, size, [&] { Real<void>(M_WRITE, self, to, (uintptr_t)code, size); });
    else memcpy((void*)dest, (const void*)src, size);  // into our copy alone: the mod that reads it back finds it
}

void H_read(void* self, uintptr_t src, uintptr_t dest, size_t size) {
    if (Skip(src, OP_READ, CALLER) || Skip(dest, OP_READ, CALLER)) return;
    if (!InCopy(src)) return Real<void>(M_READ, self, src, dest, size);
    uintptr_t from = Place(src, ANY);
    if (uint32_t text = from ? 0 : TextAt((uint32_t)(src - (uintptr_t)g_copy), size)) from = g_game + text;
    Note(CALLER, OP_READ, (uint32_t)(src - (uintptr_t)g_copy), from != 0);
    Real<void>(M_READ, self, from ? from : src, dest, size);
}

template <int M>
int NopAt(void* self, uintptr_t addr, size_t count, const void* caller) {
    if (Skip(addr, OP_NOP, caller)) return 0;
    if (!InCopy(addr)) return Changed(caller, OP_NOP, 0, addr, count * 4, [&] { return Real<int>(M, self, addr, count); });
    for (size_t i = 0; i < count; ++i, addr += 4) {
        uint32_t at = (uint32_t)(addr - (uintptr_t)g_copy);
        if (WordsHere(OP_NOP, at, kNop, caller)) continue;
        uintptr_t to = Place(addr, CALL);  // a call made a NOP
        Note(caller, OP_NOP, at, to != 0);
        if (to) Changed(caller, OP_NOP, at, to, 4, [&] { return Real<int>(M, self, to, 1); });
    }
    return (int)(count * 4);
}
int H_nop(void* self, uintptr_t addr, size_t count) { return NopAt<M_NOP>(self, addr, count, CALLER); }
int H_nop4(void* self, uintptr_t addr, size_t count) { return NopAt<M_NOP4>(self, addr, count, CALLER); }
int H_ret(void* self, uintptr_t addr) {
    if (Skip(addr, OP_RET, CALLER)) return 0;
    uint32_t at = InCopy(addr) ? (uint32_t)(addr - (uintptr_t)g_copy) : 0;
    uintptr_t to = at ? Place(addr, START) : addr;
    if (at) Note(CALLER, OP_RET, at, to != 0);
    return to ? Changed(CALLER, OP_RET, at, to, 4, [&] { return Real<int>(M_RET, self, to); }) : 0;
}
// a jump from a function's start (to a function of 2.10: this build's), or from a place of kMiddle; `size`: what it takes
template <typename F>
void JumpFrom(uintptr_t addr, uintptr_t dest, size_t size, const void* caller, F&& make) {
    if (Skip(addr, OP_JUMP, caller) || Skip(dest, OP_JUMP, caller)) return;
    uint32_t at = InCopy(addr) ? (uint32_t)(addr - (uintptr_t)g_copy) : 0;
    if (at && WordsHere(OP_JUMP, at, kJumped, caller)) return;
    uintptr_t to = at ? Place(addr, START) : addr, where = Value(dest);
    const Middle *from = at && !to ? MiddleAt(at) : nullptr, *on = where ? nullptr : MiddleAt((uint32_t)(dest - (uintptr_t)g_copy));
    if (from && size <= from->takes && !(from->way && InCopy(dest))) to = g_game + from->to;
    if (on && !on->takes && !on->way) where = g_game + on->to;  // over a piece of the game's code
    if (to && where && from && from->way) {
        Lock lock;
        where = (uintptr_t)NewStub((const void*)where, from->way);
    }
    if (at || InCopy(dest)) Note(caller, OP_JUMP, at ? at : (uint32_t)(dest - (uintptr_t)g_copy), to && where);
    if (to && where) Changed(caller, OP_JUMP, at, to, size, [&] { make(to, where); });
}
template <int M, size_t N>
int JumpOf(void* self, uintptr_t addr, uintptr_t dest, const void* caller) {
    int out = 0;
    JumpFrom(addr, dest, N, caller, [&](uintptr_t to, uintptr_t where) { out = Real<int>(M, self, to, where); });
    return out;
}
int H_jmp(void* self, uintptr_t addr, uintptr_t dest) { return JumpOf<M_JMP, 4>(self, addr, dest, CALLER); }
int H_redirect(void* self, uintptr_t addr, uintptr_t dest) { return JumpOf<M_REDIRECT, 16>(self, addr, dest, CALLER); }
void H_redirectReg(void* self, uintptr_t addr, uintptr_t dest, bool shortHook, int reg) {
    JumpFrom(addr, dest, 16, CALLER, [&](uintptr_t to, uintptr_t where) { Real<void>(M_REDIRECT_REG, self, to, where, shortHook, reg); });
}
// a call put at 2.10's call
template <int M>
void CallAt(void* self, uintptr_t addr, uintptr_t dest, const void* caller) {
    if (Skip(addr, OP_CALL, caller) || Skip(dest, OP_CALL, caller)) return;
    uint32_t at = InCopy(addr) ? (uint32_t)(addr - (uintptr_t)g_copy) : 0;
    uintptr_t to = at ? Place(addr, CALL) : addr, where = Value(dest);
    if (at || InCopy(dest)) Note(caller, OP_CALL, at ? at : (uint32_t)(dest - (uintptr_t)g_copy), to && where);
    if (to && where) Changed(caller, OP_CALL, at, to, 4, [&] { Real<void>(M, self, to, where); });
}
void H_bl(void* self, uintptr_t addr, uintptr_t dest) { CallAt<M_BL>(self, addr, dest, CALLER); }
void H_blx(void* self, uintptr_t addr, uintptr_t dest) { CallAt<M_BLX>(self, addr, dest, CALLER); }
uintptr_t H_branch(void* self, uintptr_t addr) {
    if (Nowhere(addr)) return 0;
    if (!InCopy(addr)) return Real<uintptr_t>(M_BRANCH, self, addr);
    uintptr_t to = Place(addr, CALL);
    return to ? Real<uintptr_t>(M_BRANCH, self, to) : 0;
}

uintptr_t H_scanLib(void* self, const char* pattern, const char* lib) {
    return Real<uintptr_t>(M_SCAN_LIB, self, pattern, lib && !strcmp(lib, kOld) ? kGame : lib);
}
uintptr_t H_scan(void* self, const char* pattern, uintptr_t start, uintptr_t len) {
    // the whole of 2.10 in our copy: this build's code (a pattern of 2.10's instructions rarely is there)
    if (InCopy(start)) start = g_game, len = g_gameLen;
    return Real<uintptr_t>(M_SCAN, self, pattern, start, len);
}

// ---- the features

void** g_realCfg = nullptr;
void* g_cfgTable[kCfgMethods];

// A mod reads a setting: what it changes next belongs to it. The author's name and links (the section "About" of RusJJ's
// mods) turn nothing on: what comes after them is the mod's own groundwork and stays. JPatch's hook of CTimer::Update went
// back with one hook of NvAPKInit, which this build has not, and its fixes for a high frame rate did nothing (21.12).
void Reading(const char* section, const char* key, const void* caller) {
    Caller from(caller);
    Lock lock;
    int mod = g_settled || !key ? -1 : KnownMod(from);
    if (mod < 0) return;
    if (section && !strcmp(section, "About")) g_reading[mod] = {};
    else snprintf(g_reading[mod].key, sizeof g_reading[mod].key, "%s", key);
}
const char* H_value(void* self, void* ini, const char* section, const char* key) {
    Reading(section, key, CALLER);
    return ((const char* (*)(void*, void*, const char*, const char*))g_realCfg[CFG_VALUE])(self, ini, section, key);
}
bool H_valueInto(void* self, void* ini, const char* section, const char* key, char* out, int size) {
    Reading(section, key, CALLER);
    return ((bool (*)(void*, void*, const char*, const char*, char*, int))g_realCfg[CFG_VALUE_INTO])(self, ini, section, key, out, size);
}

// puts a change back; false: another mod changed the place since
bool Undo(const Change& c) {
    if (c.stub) {
        __atomic_store_n(&c.stub->target, c.original, __ATOMIC_RELEASE);
        return true;
    }
    if (memcmp((const void*)c.where, c.is.data(), c.is.size()) != 0) return false;
    Real<void>(M_WRITE, (void*)aml, c.where, (uintptr_t)c.was.data(), c.was.size());
    return true;
}

// the changes `of` picks out of a mod's: when one of them is missing the others go back, the last first
template <typename F>
void WholeOrNone(int mod, F&& of) {
    auto mine = [&](const Change& c) { return c.mod == mod && of(c); };
    if (std::none_of(g_changes.begin(), g_changes.end(), [&](const Change& c) { return mine(c) && !c.ok; })) return;
    for (auto c = g_changes.rbegin(); c != g_changes.rend(); ++c)
        if (mine(*c) && c->ok && !c->back) {
            c->back = true;
            if (!Undo(*c)) LOGW("AML mod %s: its %s at 0x%X of 2.10 could not be taken back", g_mods[mod].name, kOpName[c->op], c->at);
        }
}

// ---- the numbers of 2.10 a mod keeps for itself
//
// Most variables a mod reads through 2.10's GOT, whose slots hold this build's pointers. The others it takes by a number:
// pGTASA + 0x... in a pointer of its own leads into our copy, where the variable is zeros for ever (22.12: a setting of
// JPatch 1.11 set the text of the skip button anew every frame, another did not find the shake of a drunk player's camera).
// A hook that asks who called it keeps the return address the same way. Such pointers in the data of a mod are led on here.
uintptr_t LedOn(uintptr_t v) {
    const Middle* m = MiddleAt((uint32_t)(v - (uintptr_t)g_copy));
    if (m && m->takes == kKept) return g_game + m->to;
    uintptr_t to = Place(v, DATA);
    return to ? to : v;
}

// and an instruction of a mod's own with a number of 2.10 in it
const struct {
    const char* mod;
    uint32_t at, was, is;
} kOwn[] = {
    // CWidget has a virtual method more here, IsJustPressed: IsTouched is one slot later (ldr x8, [x8, #0xa0]: #0xa8)
    {"libJPatch64.so", 0x3A1F4, 0xF9405108, 0xF9405508},  // FixColorPicker
    {"libJPatch64.so", 0x3F4EC, 0xF9405108, 0xF9405508},  // PCCamera
};

int LeadOnIn(dl_phdr_info* info, size_t, void* data) {
    const Mod& m = *(const Mod*)data;
    if (info->dlpi_addr != m.base) return 0;
    int led = 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr)& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_LOAD) continue;
        if (ph.p_flags & PF_X)
            for (const auto& o : kOwn)
                if (!strcmp(m.name, o.mod) && o.at >= ph.p_vaddr && o.at + 4 <= ph.p_vaddr + ph.p_filesz &&
                    *(const uint32_t*)(m.base + o.at) == o.was)
                    Real<void>(M_WRITE, (void*)aml, m.base + o.at, (uintptr_t)&o.is, sizeof o.is);
        if (!(ph.p_flags & PF_W)) continue;
        auto *p = (uintptr_t*)((m.base + ph.p_vaddr + 7) & ~(uintptr_t)7), *end = (uintptr_t*)(m.base + ph.p_vaddr + ph.p_memsz);
        for (; p + 1 <= end; ++p)
            if (InCopy(*p))
                if (uintptr_t to = LedOn(*p); to != *p) *p = to, ++led;
    }
    if (led) LOGI("AML mod %s: %d of the addresses of 2.10 it keeps lead to this build's variables now", m.name, led);
    return 1;
}

// Every mod's `aml` is the one AML object: from here (our constructor, while AML loads the mods, before any mod's
// OnModPreLoad) its table is ours. The mods loaded before this one are loaded again (guard::Start).
__attribute__((constructor(102))) void Install() {  // after `aml` (MYMOD's init_priority 101)
    elf::Library game;
    if (!aml || !elf::Find(kGame, game)) return;  // before any of AML's methods: another game's AML may be an older one
    void** vt = *(void***)aml;
    Dl_info self, method;
    if (!dladdr((void*)aml, &self) || !dladdr(vt[M_INLINE], &method) || self.dli_fbase != method.dli_fbase) {
        LOGW("AML's table is not where it should be: mods made for 2.10 left alone");
        return;
    }
    g_real = vt;
    g_game = game.bias;  // its link address is 0
    g_gameLen = Real<uintptr_t>(M_LIBLEN, (void*)aml, kGame);
    g_gameHandle = Real<void*>(M_HANDLE, (void*)aml, kGame);
    memcpy(g_table, vt, sizeof g_table);
    struct {
        int index;
        void* fn;
    } const ours[] = {
        {M_GETLIB, (void*)&H_getLib},     {M_GETSYM, (void*)&H_getSym},     {M_HOOK, (void*)&H_hook},
        {M_HOOKPLT, (void*)&H_hookPlt},   {M_UNPROT, (void*)&H_unprot},     {M_WRITE, (void*)&H_write},
        {M_READ, (void*)&H_read},         {M_NOP, (void*)&H_nop},           {M_JMP, (void*)&H_jmp},
        {M_RET, (void*)&H_ret},           {M_GETSYM_AT, (void*)&H_getSymAt}, {M_LIBLEN, (void*)&H_libLen},
        {M_REDIRECT, (void*)&H_redirect}, {M_BL, (void*)&H_bl},             {M_BLX, (void*)&H_blx},
        {M_SCAN_LIB, (void*)&H_scanLib},  {M_SCAN, (void*)&H_scan},         {M_VTABLE, (void*)&H_vtable},
        {M_HANDLE, (void*)&H_handle},     {M_HANDLE_AT, (void*)&H_handleAt}, {M_VTABLE_N, (void*)&H_vtableN},
        {M_NOP4, (void*)&H_nop4},         {M_HOOKB, (void*)&H_hookB},       {M_HOOKBL, (void*)&H_hookBl},
        {M_HOOKBLX, (void*)&H_hookBlx},   {M_BRANCH, (void*)&H_branch},     {M_REDIRECT_REG, (void*)&H_redirectReg},
        {M_INLINE, (void*)&H_inline},
    };
    for (const auto& o : ours) g_table[o.index] = o.fn;
    *(void***)aml = g_table;
    void** cfg = (void**)GetInterface("AMLConfig");
    if (cfg && cfg != (void**)aml && dladdr(*(void***)cfg, &method) && self.dli_fbase == method.dli_fbase) {
        g_realCfg = *(void***)cfg;
        memcpy(g_cfgTable, g_realCfg, sizeof g_cfgTable);
        g_cfgTable[CFG_VALUE] = (void*)&H_value, g_cfgTable[CFG_VALUE_INTO] = (void*)&H_valueInto;
        *(void***)cfg = g_cfgTable;
    }
    guard::Start();
}

}  // namespace

static void Settle(bool last) {
    if (g_settled) return;
    static Mod mods[sizeof g_mods / sizeof g_mods[0]];
    {
        Lock lock;
        memcpy(mods, g_mods, sizeof mods);
    }
    for (const Mod& m : mods)  // not under our lock: the linker has its own
        if (m.old && g_copy) dl_iterate_phdr(&LeadOnIn, (void*)&m);
    std::vector<std::string> off[sizeof g_mods / sizeof g_mods[0]];
    {
        Lock lock;
        g_settled = last;
        for (int mod = 0; mod < g_modCount; ++mod) {
            std::vector<uint16_t> features;
            std::vector<uint32_t> functions;
            for (const Change& c : g_changes) {
                if (c.mod != mod) continue;
                if (c.feature && std::find(features.begin(), features.end(), c.feature) == features.end()) features.push_back(c.feature);
                if (c.fn && std::find(functions.begin(), functions.end(), c.fn) == functions.end()) functions.push_back(c.fn);
            }
            bool apart = features.size() >= 2;  // one alone: the mod read its settings first and then made all of its changes
            if (apart)
                for (uint16_t f : features) {
                    WholeOrNone(mod, [f](const Change& c) { return c.feature == f; });
                    if (!g_features[f - 1].told &&
                        std::any_of(g_changes.begin(), g_changes.end(), [=](const Change& c) { return c.mod == mod && c.feature == f && !c.ok; }))
                        off[mod].push_back(g_features[f - 1].name), g_features[f - 1].told = true;
                }
            for (uint32_t fn : functions)
                WholeOrNone(mod, [=](const Change& c) {
                    return c.fn == fn && !(apart && c.feature) && c.op != OP_CALL && !c.stub && c.op != OP_HOOK && c.op != OP_SLOT;
                });
        }
    }
    for (int mod = 0; mod < g_modCount; ++mod) {
        std::string names;
        for (const std::string& n : off[mod]) names += (names.empty() ? "" : ", ") + n;
        if (!names.empty()) LOGI("AML mod %s: %zu of its settings do nothing here: %s", g_mods[mod].name, off[mod].size(), names.c_str());
    }
    if (last) g_changes = {}, g_features = {};
}

void Update() {
    static int frames = 0;
    if (frames < 60 && ++frames == 60) Settle(true);  // the changes of the mods' OnAllModsLoaded after ours are in too
    // FixWaterPhysics sets it only for those on foot: a boat far out at sea would be lifted by the time step of the last one
    if (!g_copy) return;
    static auto* timeStep = (const float*)Real<uintptr_t>(M_GETSYM, (void*)aml, g_gameHandle, "_ZN6CTimer12ms_fTimeStepE");
    if (timeStep) *(float*)(g_game + kWaterStep) = *timeStep;
}

void Report() {
    std::string told = guard::Tell();  // a mod turned off, one this game cannot load
    PlaceOwnJPatch();
    std::string partly, lacks;
    Settle(false);
    Lock lock;
    for (auto& r : g_reading) r.feature = 0;  // what a running mod writes from now on is of no setting it read long ago
    g_reported = true;
    for (int i = 0; i < g_modCount; ++i) {
        const Mod& m = g_mods[i];
        if (!m.old) continue;
        if (m.lacks) {
            LOGW("AML mod %s: its files are not in Android/data/<package>/files (data, Text, texdb of its archive): left out", m.name);
            lacks = m.name;
            continue;
        }
        auto back = std::count_if(g_changes.begin(), g_changes.end(), [i](const Change& c) { return c.mod == i && c.back; });
        LOGI("AML mod %s (made for 2.10): %u of its places of 2.10 carried over, %u left out, %d taken back with them", m.name, m.done, m.left,
             (int)back);
        for (uint32_t k = 0; k < m.left && k < sizeof m.leftAt / sizeof m.leftAt[0]; ++k)
            LOGI("  left out: its %s at 0x%X of 2.10", kOpName[m.leftOp[k]], m.leftAt[k]);
        // the APK's own: what of it works here is known
        if (m.left && !guard::OfApk(m.name)) partly += std::string(partly.empty() ? "" : ", ") + m.name;
    }
    // the APK's ports of these mods go in only in place of the player's own copy (the loader): 15.12 no log told
    // whether they ran at all
    if (aml)
        LOGI("AML mods ported to 2.11.311: SAUtils %s, GPS %s, MoreSettings %s; JPatch %s",
             aml->HasMod("net.rusjj.gtasa.utils") ? "on" : "absent", aml->HasMod("net.dk22pac.rusjj.gps") ? "on" : "absent",
             aml->HasMod("net.rusjj.gtasa.moresettings") ? "on" : "absent",
             !aml->HasMod("net.rusjj.jpatch") ? "absent" : guard::OfApk(guard::kJPatch) ? "on, the APK's" : "on, the player's own");
    // one message a start, the most needed
    if (told.empty() && !lacks.empty())
        told = Format(TR("SA:COOP: моду %s не хватает его файлов. Положите папки data, Text и texdb из архива мода в папку files.",
                         "SA:COOP: the mod %s is missing its files. Put the data, Text and texdb folders from its archive into the "
                         "files folder."),
                      lacks.c_str());
    if (told.empty() && !partly.empty())
        told = Format(TR("SA:COOP: моды для версии 2.10 работают не полностью: %s. Подробности в coop.log.",
                         "SA:COOP: mods made for version 2.10 only work in part: %s. See coop.log for details."),
                      partly.c_str());
    if (!told.empty() && aml) aml->ShowToast(true, "%s", told.c_str());
}

}  // namespace coop::amlcompat
