#include "app/patches/ScriptGuard.h"

#include <cstdint>
#include <cstring>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"

namespace coop::patches {

namespace {

using game::Field;

// A script indexes its arrays by a variable's value and never compares the index with anything. The host's story comes
// into our variables (host-world: a PC host's save, a phone host's G_HOST_VARS), and a crafted value used as an index in
// our own scripts wrote wherever it pointed: into mainv1.scm's code or the game's memory (the PC's security check of
// 09.12). This build has no CRunningScript::ReadArrayInformation in use (nothing calls it): GetPointerToScriptVariable,
// StoreParameters and CollectParameters each work an array's element out themselves (REA 0x410C5C, 0x4108C8, 0x410560),
// a global array's index unbounded, a local one's to 16 bits. Before each of them runs for a thread of the game's own
// (CTheScripts::ScriptsArray: CLEO's are not there and keep the game's way), every array among its parameters whose
// element would leave the array's memory has its index variable read as 0 for the call, its value back after it:
// global arrays the variables of mainv1.scm (its first GOTO's target, 49212 bytes), local ones the thread's 40 locals and
// 2 timers or a mission's 1024 (CTheScripts::LocalVariablesForCurrentMission). Every array of mainv1.scm (13811 uses)
// and of scriptv1.img (1896) fits its memory (scm_arrays.py in E:\GTA COOP Tests; two hits in a mission's data read as
// code aside): no use of the game's own changes.
constexpr int kThreadSize = 0x130, kThreads = 96, kIp = 0x20, kLocals = 0x6C, kIsMission = 0x12C;
constexpr int64_t kThreadLocals = 42, kMissionLocals = 1024;

uint8_t* g_space = nullptr;           // CTheScripts::ScriptSpace
uint8_t* g_threads = nullptr;         // CTheScripts::ScriptsArray
int32_t* g_missionLocals = nullptr;   // CTheScripts::LocalVariablesForCurrentMission

uint32_t Variables() {  // the loaded mainv1.scm's first GOTO's target, kept (one script a run)
    static uint32_t vars = 0;
    if (!vars && g_space && g_space[0] == 0x02 && g_space[1] == 0x00 && g_space[2] == 0x01) {
        int32_t v;
        memcpy(&v, g_space + 3, 4);
        if (v >= 8 && v < 339000) vars = (uint32_t)v;
    }
    return vars;
}

bool GameThread(void* s) { return g_threads && (uint8_t*)s >= g_threads && (uint8_t*)s < g_threads + kThreads * kThreadSize; }

// The array parameter at p (its type, base 2 bytes, index variable 2 bytes, size, flags: bit 7 a global index): its index
// variable when the element it names leaves the array's memory, null otherwise
int32_t* OutOfRoom(void* s, const uint8_t* p) {
    int64_t element;
    bool local;
    switch (p[0]) {
        case 0x07: element = 4, local = false; break;   // ints, in bytes
        case 0x0C: element = 8, local = false; break;   // 8-letter strings
        case 0x12: element = 16, local = false; break;  // 16-letter strings
        case 0x08: element = 1, local = true; break;    // in locals
        case 0x0D: element = 2, local = true; break;
        case 0x13: element = 4, local = true; break;
        default: return nullptr;
    }
    uint16_t base, var;
    memcpy(&base, p + 1, 2);
    memcpy(&var, p + 3, 2);
    bool mission = Field<uint8_t>(s, kIsMission) != 0;
    int32_t* locals = mission ? g_missionLocals : (int32_t*)((uint8_t*)s + kLocals);
    if (!locals) return nullptr;
    int32_t* index = (p[6] & 0x80) ? (int32_t*)(g_space + var) : locals + var;
    int64_t i = *index;
    if (local) return base + (i & 0xFFFF) * element + element <= (mission ? kMissionLocals : kThreadLocals) ? nullptr : index;
    uint32_t vars = Variables();
    return !vars || (i >= 0 && base + (i + 1) * element <= vars) ? nullptr : index;
}

struct Zeroed {
    int32_t* var;
    int32_t was;
};
constexpr int kMaxZeroed = 8;

// the command's next count parameters from its place: each array of them past its memory gets its index variable 0
int ZeroOutOfRoom(void* s, int count, Zeroed (&out)[kMaxZeroed]) {
    const uint8_t* p = Field<const uint8_t*>(s, kIp);
    int n = 0;
    for (int k = 0; k < count && p; ++k) {
        if (p[0] == 0 || p[0] > 0x13) break;  // a list's end, or what none of these reads
        if (int32_t* index = OutOfRoom(s, p)) {
            bool seen = false;
            for (int j = 0; j < n; ++j) seen |= out[j].var == index;
            if (!seen && n < kMaxZeroed) {
                static int told = 0;
                if (told++ < 10)
                    LOGW("Script %.8s at %ld: array index %d past its memory, read as 0", (const char*)s + 0x10,
                         (long)(p - g_space), *index);
                out[n++] = {index, *index};
                *index = 0;
            }
        }
        p = game::NextArg(p);
    }
    return n;
}

void Restore(Zeroed (&z)[kMaxZeroed], int n) {
    for (int i = n - 1; i >= 0; --i)
        if (*z[i].var == 0) *z[i].var = z[i].was;  // the command may have stored into it itself: that stays
}

void* (*o_pointerTo)(void*, uint8_t) = nullptr;
void* H_pointerTo(void* s, uint8_t kind) {
    if (!GameThread(s)) return o_pointerTo(s, kind);
    Zeroed z[kMaxZeroed];
    int n = ZeroOutOfRoom(s, 1, z);
    void* at = o_pointerTo(s, kind);
    Restore(z, n);
    return at;
}

void (*o_store)(void*, int16_t) = nullptr;
void H_store(void* s, int16_t count) {
    if (!GameThread(s)) return o_store(s, count);
    Zeroed z[kMaxZeroed];
    int n = ZeroOutOfRoom(s, count, z);
    o_store(s, count);
    Restore(z, n);
}

void (*o_collect)(void*, int16_t) = nullptr;
void H_collect(void* s, int16_t count) {
    if (!GameThread(s)) return o_collect(s, count);
    Zeroed z[kMaxZeroed];
    int n = ZeroOutOfRoom(s, count, z);
    o_collect(s, count);
    Restore(z, n);
}

// CPools::GetPed, GetVehicle and GetObject take a script's handle with no bound but its sign (REA 0x4B1FCC): its index
// (handle >> 8) read the pool's byte map past its end and gave an object anywhere when the byte there matched. Handles
// come with the host's story as the variables do: one past the pool is none. A pool's size at +0x10.
void** g_pedPool = nullptr;
void** g_vehiclePool = nullptr;
void** g_objectPool = nullptr;
bool InPool(void** pool, int32_t handle) { return handle >= 0 && pool && *pool && (handle >> 8) < Field<int32_t>(*pool, 0x10); }

void* (*o_getPed)(int32_t) = nullptr;
void* (*o_getVehicle)(int32_t) = nullptr;
void* (*o_getObject)(int32_t) = nullptr;
void* H_getPed(int32_t h) { return InPool(g_pedPool, h) ? o_getPed(h) : nullptr; }
void* H_getVehicle(int32_t h) { return InPool(g_vehiclePool, h) ? o_getVehicle(h) : nullptr; }
void* H_getObject(int32_t h) { return InPool(g_objectPool, h) ? o_getObject(h) : nullptr; }

}  // namespace

void InstallScriptGuards() {
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_threads = (uint8_t*)game::Addr("_ZN11CTheScripts12ScriptsArrayE");
    g_missionLocals = (int32_t*)game::Addr("_ZN11CTheScripts31LocalVariablesForCurrentMissionE");
    if (g_space && g_threads && g_missionLocals) {
        game::Hook("_ZN14CRunningScript26GetPointerToScriptVariableEh", (void*)H_pointerTo, (void**)&o_pointerTo);
        game::Hook("_ZN14CRunningScript15StoreParametersEs", (void*)H_store, (void**)&o_store);
        game::Hook("_ZN14CRunningScript17CollectParametersEs", (void*)H_collect, (void**)&o_collect);
    } else {
        LOGE("The scripts' arrays are not guarded: the script space is not found");
    }
    g_pedPool = (void**)game::Addr("_ZN6CPools11ms_pPedPoolE");
    g_vehiclePool = (void**)game::Addr("_ZN6CPools15ms_pVehiclePoolE");
    g_objectPool = (void**)game::Addr("_ZN6CPools14ms_pObjectPoolE");
    if (g_pedPool) game::Hook("_ZN6CPools6GetPedEi", (void*)H_getPed, (void**)&o_getPed);
    if (g_vehiclePool) game::Hook("_ZN6CPools10GetVehicleEi", (void*)H_getVehicle, (void**)&o_getVehicle);
    if (g_objectPool) game::Hook("_ZN6CPools9GetObjectEi", (void*)H_getObject, (void**)&o_getObject);
}

}  // namespace coop::patches
