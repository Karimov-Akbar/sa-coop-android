#include "features/aml-compat/AmlCompat.h"

#include <dlfcn.h>
#include <mod/amlmod.h>
#include <sys/mman.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#include "common/lib/log/Log.h"
#include "features/aml-compat/Lookup210.h"
#include "features/aml-compat/Map210.h"
#include "shared/lang/Lang.h"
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
    bool old;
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

Mod* ModOf(const void* code) {
    Dl_info di;
    if (!dladdr(code, &di) || !di.dli_fbase) return nullptr;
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

void Note(const void* caller, Op op, uint32_t at, bool ok) {
    Lock lock;
    Mod* m = ModOf(caller);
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

const char* Canon(const char* sym, std::string& buf) {
    // 2.11.311's GxtChar is short where 2.10's was unsigned short: CFont::PrintString(float, float, unsigned short*) is
    // ...EffPt there and ...EffPs here (tools/gen_map210.py, canon)
    if (!sym || strncmp(sym, "_Z", 2) != 0 || !strchr(sym, 't')) return nullptr;
    buf = sym;
    bool changed = false;
    for (size_t i = 0; i + 1 < buf.size(); ++i) {
        if (buf[i] == 'P' && buf[i + 1] == 't') buf[i + 1] = 's', changed = true;
        else if (buf[i] == 'P' && buf[i + 1] == 'K' && i + 2 < buf.size() && buf[i + 2] == 't') buf[i + 2] = 's', changed = true;
    }
    return changed ? buf.c_str() : nullptr;
}

bool InCopy(uintptr_t a) { return g_copy && a >= (uintptr_t)g_copy && a < (uintptr_t)g_copy + kSpan; }

enum Want : unsigned { START = 1, CALL = 2, SLOT = 4, DATA = 8, ANY = 15 };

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
    void* m = mmap(nullptr, kSpan, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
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

// ---- AML's methods

uintptr_t H_getLib(void* self, const char* lib) {
    if (!lib || strcmp(lib, kOld) != 0) return Real<uintptr_t>(M_GETLIB, self, lib);
    if (uintptr_t real = Real<uintptr_t>(M_GETLIB, self, lib)) return real;  // a 2.10 game after all
    {
        Lock lock;
        if (Mod* m = ModOf(CALLER)) m->old = true;
    }
    return Copy();
}
void* H_handle(void* self, const char* lib) {
    if (lib && !strcmp(lib, kOld)) {
        if (void* real = Real<void*>(M_HANDLE, self, lib)) return real;
        Lock lock;
        if (Mod* m = ModOf(CALLER)) m->old = true;
        return g_gameHandle;
    }
    return Real<void*>(M_HANDLE, self, lib);
}
void* H_handleAt(void* self, uintptr_t addr) { return InCopy(addr) ? g_gameHandle : Real<void*>(M_HANDLE_AT, self, addr); }
uintptr_t H_libLen(void* self, const char* lib) {
    if (lib && !strcmp(lib, kOld) && !Real<uintptr_t>(M_GETLIB, self, lib)) return Copy() ? kSpan : 0;
    return Real<uintptr_t>(M_LIBLEN, self, lib);
}
uintptr_t H_getSym(void* self, void* handle, const char* sym) {
    uintptr_t a = Real<uintptr_t>(M_GETSYM, self, handle, sym);
    std::string buf;
    if (!a && handle && handle == g_gameHandle)
        if (const char* c = Canon(sym, buf)) a = Real<uintptr_t>(M_GETSYM, self, handle, c);
    return a;
}
uintptr_t H_getSymAt(void* self, uintptr_t lib, const char* sym) {
    if (InCopy(lib)) lib = g_game;
    uintptr_t a = Real<uintptr_t>(M_GETSYM_AT, self, lib, sym);
    std::string buf;
    if (!a && lib == g_game)
        if (const char* c = Canon(sym, buf)) a = Real<uintptr_t>(M_GETSYM_AT, self, lib, c);
    return a;
}

bool HookAt(int method, Op op, unsigned want, void* self, void* where, void* fn, void** orig, const void* caller) {
    if (!InCopy((uintptr_t)where)) return Real<bool>(method, self, where, fn, orig);
    uintptr_t to = Place((uintptr_t)where, want);
    Note(caller, op, (uint32_t)((uintptr_t)where - (uintptr_t)g_copy), to != 0);
    if (!to) return false;
    bool ok = Real<bool>(method, self, (void*)to, fn, orig);
    if (ok && op == OP_SLOT) memcpy(where, &fn, sizeof fn);  // our copy as the slot is now
    return ok;
}
bool H_hook(void* s, void* w, void* f, void** o) { return HookAt(M_HOOK, OP_HOOK, START, s, w, f, o, CALLER); }
bool H_hookPlt(void* s, void* w, void* f, void** o) { return HookAt(M_HOOKPLT, OP_SLOT, SLOT, s, w, f, o, CALLER); }
bool H_hookB(void* s, void* w, void* f, void** o) { return HookAt(M_HOOKB, OP_CALL, CALL, s, w, f, o, CALLER); }
bool H_hookBl(void* s, void* w, void* f, void** o) { return HookAt(M_HOOKBL, OP_CALL, CALL, s, w, f, o, CALLER); }
bool H_hookBlx(void* s, void* w, void* f, void** o) { return HookAt(M_HOOKBLX, OP_CALL, CALL, s, w, f, o, CALLER); }
void* H_inline(void* self, void* fn, void* newFn, bool shortHook) {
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
    if (!InCopy((uintptr_t)ptr)) return Real<void>(M_VTABLE, self, ptr, num, fn, orig, inst);
    uintptr_t to = Vtable((uintptr_t)ptr, num, 1);
    Note(CALLER, OP_VTABLE, (uint32_t)((uintptr_t)ptr - (uintptr_t)g_copy), to != 0);
    if (to) Real<void>(M_VTABLE, self, (void*)to, num, fn, orig, inst);
}
void H_vtableN(void* self, void* ptr, unsigned num, unsigned count, void* fn, void** orig, bool inst) {
    if (!InCopy((uintptr_t)ptr)) return Real<void>(M_VTABLE_N, self, ptr, num, count, fn, orig, inst);
    uintptr_t to = Vtable((uintptr_t)ptr, num, count ? count : 1);
    Note(CALLER, OP_VTABLE, (uint32_t)((uintptr_t)ptr - (uintptr_t)g_copy), to != 0);
    if (to) Real<void>(M_VTABLE_N, self, (void*)to, num, count, fn, orig, inst);
}

int H_unprot(void* self, uintptr_t addr, size_t len) {
    if (!InCopy(addr)) return Real<int>(M_UNPROT, self, addr, len);
    uintptr_t to = Place(addr, ANY);
    Note(CALLER, OP_UNPROT, (uint32_t)(addr - (uintptr_t)g_copy), to != 0);
    return to ? Real<int>(M_UNPROT, self, to, len) : 0;  // our copy is writable as it is
}

void H_write(void* self, uintptr_t dest, uintptr_t src, size_t size) {
    uintptr_t value;
    // a pointer of 2.10 into this build's memory (a slot or a vtable it found by a name): this build's
    if (!InCopy(dest)) {
        if (size == sizeof value && src) {
            memcpy(&value, (const void*)src, sizeof value);
            if (InCopy(value)) {
                uintptr_t to = Value(value);
                Note(CALLER, OP_WRITE, (uint32_t)(value - (uintptr_t)g_copy), to != 0);
                if (!to) return;
                return Real<void>(M_WRITE, self, dest, (uintptr_t)&to, size);
            }
        }
        return Real<void>(M_WRITE, self, dest, src, size);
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
        Real<void>(M_WRITE, self, to, (uintptr_t)bytes, size);
        memcpy((void*)dest, bytes, size);  // our copy as the place is now, for a mod that reads it itself
        return;
    }
    uint8_t code[64];
    uintptr_t start = Place(dest, START), call = start ? 0 : Place(dest, CALL);
    uintptr_t to = start ? start : call;
    bool ok = to && size <= sizeof code && CodeFor(dest, to, (const uint8_t*)src, size, start != 0, code);
    Note(CALLER, OP_WRITE, at, ok);
    if (ok) Real<void>(M_WRITE, self, to, (uintptr_t)code, size);
    else memcpy((void*)dest, (const void*)src, size);  // into our copy alone: the mod that reads it back finds it
}

void H_read(void* self, uintptr_t src, uintptr_t dest, size_t size) {
    if (!InCopy(src)) return Real<void>(M_READ, self, src, dest, size);
    uintptr_t from = Place(src, ANY);
    Note(CALLER, OP_READ, (uint32_t)(src - (uintptr_t)g_copy), from != 0);
    Real<void>(M_READ, self, from ? from : src, dest, size);
}

int H_nop(void* self, uintptr_t addr, size_t count) {
    if (!InCopy(addr)) return Real<int>(M_NOP, self, addr, count);
    uintptr_t to = count == 1 ? Place(addr, CALL) : 0;  // a call made a NOP
    Note(CALLER, OP_NOP, (uint32_t)(addr - (uintptr_t)g_copy), to != 0);
    return to ? Real<int>(M_NOP, self, to, count) : 0;
}
int H_nop4(void* self, uintptr_t addr, size_t count) {
    if (!InCopy(addr)) return Real<int>(M_NOP4, self, addr, count);
    uintptr_t to = count == 1 ? Place(addr, CALL) : 0;
    Note(CALLER, OP_NOP, (uint32_t)(addr - (uintptr_t)g_copy), to != 0);
    return to ? Real<int>(M_NOP4, self, to, count) : 0;
}
int H_ret(void* self, uintptr_t addr) {
    if (!InCopy(addr)) return Real<int>(M_RET, self, addr);
    uintptr_t to = Place(addr, START);
    Note(CALLER, OP_RET, (uint32_t)(addr - (uintptr_t)g_copy), to != 0);
    return to ? Real<int>(M_RET, self, to) : 0;
}
// a jump from a function's start (to a function of 2.10: this build's)
template <int M>
int JumpFrom(void* self, uintptr_t addr, uintptr_t dest, const void* caller) {
    if (!InCopy(addr) && !InCopy(dest)) return Real<int>(M, self, addr, dest);
    uintptr_t to = InCopy(addr) ? Place(addr, START) : addr, where = Value(dest);
    Note(caller, OP_JUMP, (uint32_t)((InCopy(addr) ? addr : dest) - (uintptr_t)g_copy), to && where);
    return to && where ? Real<int>(M, self, to, where) : 0;
}
int H_jmp(void* self, uintptr_t addr, uintptr_t dest) { return JumpFrom<M_JMP>(self, addr, dest, CALLER); }
int H_redirect(void* self, uintptr_t addr, uintptr_t dest) { return JumpFrom<M_REDIRECT>(self, addr, dest, CALLER); }
void H_redirectReg(void* self, uintptr_t addr, uintptr_t dest, bool shortHook, int reg) {
    if (!InCopy(addr) && !InCopy(dest)) return Real<void>(M_REDIRECT_REG, self, addr, dest, shortHook, reg);
    uintptr_t to = InCopy(addr) ? Place(addr, START) : addr, where = Value(dest);
    Note(CALLER, OP_JUMP, (uint32_t)((InCopy(addr) ? addr : dest) - (uintptr_t)g_copy), to && where);
    if (to && where) Real<void>(M_REDIRECT_REG, self, to, where, shortHook, reg);
}
// a call put at 2.10's call
template <int M>
void CallAt(void* self, uintptr_t addr, uintptr_t dest, const void* caller) {
    if (!InCopy(addr) && !InCopy(dest)) return Real<void>(M, self, addr, dest);
    uintptr_t to = InCopy(addr) ? Place(addr, CALL) : addr, where = Value(dest);
    Note(caller, OP_CALL, (uint32_t)((InCopy(addr) ? addr : dest) - (uintptr_t)g_copy), to && where);
    if (to && where) Real<void>(M, self, to, where);
}
void H_bl(void* self, uintptr_t addr, uintptr_t dest) { CallAt<M_BL>(self, addr, dest, CALLER); }
void H_blx(void* self, uintptr_t addr, uintptr_t dest) { CallAt<M_BLX>(self, addr, dest, CALLER); }
uintptr_t H_branch(void* self, uintptr_t addr) {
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

// Every mod's `aml` is the one AML object: from here (our constructor, while AML loads the mods, before any mod's
// OnModPreLoad) its table is ours. A mod's static constructor ran before for those loaded earlier: none of the AML mods
// of GTA:SA asks for the game there (they do in OnModPreLoad, OnModLoad, OnAllModsLoaded).
__attribute__((constructor(102))) void Install() {  // after `aml` (MYMOD's init_priority 101)
    if (!aml) return;
    void** vt = *(void***)aml;
    Dl_info self, method;
    if (!dladdr((void*)aml, &self) || !dladdr(vt[M_INLINE], &method) || self.dli_fbase != method.dli_fbase) {
        LOGW("AML's table is not where it should be: mods made for 2.10 left alone");
        return;
    }
    g_real = vt;
    elf::Library game;
    g_game = elf::Find(kGame, game) ? game.bias : 0;  // its link address is 0
    g_gameLen = Real<uintptr_t>(M_LIBLEN, (void*)aml, kGame);
    g_gameHandle = Real<void*>(M_HANDLE, (void*)aml, kGame);
    if (!g_game) return;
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
}

}  // namespace

void Report() {
    Lock lock;
    g_reported = true;
    std::string partly;
    for (int i = 0; i < g_modCount; ++i) {
        const Mod& m = g_mods[i];
        if (!m.old) continue;
        LOGI("AML mod %s (made for 2.10): %u of its places of 2.10 carried over, %u left out", m.name, m.done, m.left);
        for (uint32_t k = 0; k < m.left && k < sizeof m.leftAt / sizeof m.leftAt[0]; ++k)
            LOGI("  left out: its %s at 0x%X of 2.10", kOpName[m.leftOp[k]], m.leftAt[k]);
        if (m.left) partly += std::string(partly.empty() ? "" : ", ") + m.name;
    }
    // the APK's ports of these mods go in only in place of the player's own copy (the loader): 15.12 no log told
    // whether they ran at all
    if (aml)
        LOGI("AML mods ported to 2.11.311: SAUtils %s, GPS %s, MoreSettings %s",
             aml->HasMod("net.rusjj.gtasa.utils") ? "on" : "absent", aml->HasMod("net.dk22pac.rusjj.gps") ? "on" : "absent",
             aml->HasMod("net.rusjj.gtasa.moresettings") ? "on" : "absent");
    if (!partly.empty() && aml)
        aml->ShowToast(true, "%s", (std::string(TR("SA:COOP: моды для версии 2.10 работают не полностью: ",
                                                   "SA:COOP: mods made for version 2.10 work in part: ")) +
                                    partly + TR(". Подробности в coop.log.", ". The details are in coop.log."))
                                       .c_str());
}

}  // namespace coop::amlcompat
