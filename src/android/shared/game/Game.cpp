#include "shared/game/Game.h"

#include <cstdio>
#include <cstring>

#include "common/lib/log/Log.h"

namespace coop::game {

namespace {

struct Build {
    const char* file;
    const char* version;
    uint8_t id[20];  // GNU build id of the library
    uintptr_t playerClothes;  // Unexported::PLAYER_CLOTHES (2.11.311: adrp/add in CClothes::RebuildPlayer, 0x53E7C4)
    // the GOT slot that holds the address of CEntryExitManager::mp_poolEntryExits (2.11.311: CEntryExitManager::
    // EnableBurglaryHouses and GetEntryExitIndex load it, 0x3E7FF4)
    uintptr_t enexPoolGot;
    // the GOT slot that holds the address of AERadioTrackManager (2.11.311: CAudioEngine::RetuneRadio, 0x3A98F0)
    uintptr_t radioGot;
    // the GOT slots of gFireManager (2.11.311: its GLOB_DAT relocation, 0x8387A8) and gaProjectileInfo
    // (CProjectileInfo::GetProjectileInfo and RemoveDetonatorProjectiles load it, 0x83DC58)
    uintptr_t fireManagerGot, projectileInfoGot;
    // RpAnimBlendClumpUpdateAnimations' frame callbacks (2.11.311: its adr instructions before each ForAllFrames, 0x37026C
    // to 0x3702E4)
    uintptr_t frameUpdates[5];
    uintptr_t cheatWarned;  // Unexported::CHEAT_WARNED (2.11.311: adrp/ldrb and its strb in CCheat::AddToCheatString, 0x3E1424)
    // Unexported::MENU_CONTROLS, a u16: CPad::DisablePlayerControls as it was when the pause menu opened (2.11.311: adrp/strh in
    // Menu_SwitchOnFromGame 0x71B24C and CachePlayerControls 0x71B1D0, read back by Menu_SwitchOffToGame 0x71B644)
    uintptr_t menuControls;
};

// Only these builds: the mod writes into the game by offsets read off them.
constexpr Build kBuilds[] = {
    {"libGame.so", "2.11.311", {0x84, 0xa3, 0xaf, 0x6e, 0x60, 0x20, 0x3e, 0xfe, 0x45, 0xdc,
                                0x9f, 0x06, 0xb7, 0x7c, 0xe5, 0xca, 0x9e, 0x9d, 0xac, 0xc9}, 0xC0C0C8, 0x838A68, 0x8380D0, 0x8387A8, 0x83DC58,
     {0x37043C, 0x3708B8, 0x371B64, 0x370E08, 0x3712D0}, 0x968AC0, 0xD0DE8C},
};

elf::Library g_lib;
const Build* g_build = nullptr;

}  // namespace

bool Bind() {
    const char* file = nullptr;
    if (elf::Find("libGame.so", g_lib)) file = "libGame.so";
    if (!file) {
        LOGE("the game's library (libGame.so) is not loaded");
        return false;
    }
    for (const Build& b : kBuilds)
        if (strcmp(b.file, file) == 0 && g_lib.buildIdSize == sizeof b.id && memcmp(g_lib.buildId, b.id, sizeof b.id) == 0) {
            LOGI("%s of GTA SA %s at %p", file, b.version, (void*)g_lib.bias);
            g_build = &b;
            return true;
        }
    char id[65] = {};
    for (size_t i = 0; i < g_lib.buildIdSize && i < 32; ++i) snprintf(id + i * 2, 3, "%02x", g_lib.buildId[i]);
    LOGE("%s is a build the mod does not know (build id %s): it stays off", file, id);
    return false;
}

const elf::Library& Lib() { return g_lib; }

uintptr_t Address(Unexported what) {
    if (!g_build) return 0;
    switch (what) {
    case Unexported::PLAYER_CLOTHES: return g_build->playerClothes ? g_lib.bias + g_build->playerClothes : 0;
    case Unexported::ENEX_POOL: return g_build->enexPoolGot ? *(uintptr_t*)(g_lib.bias + g_build->enexPoolGot) : 0;
    case Unexported::RADIO: return g_build->radioGot ? *(uintptr_t*)(g_lib.bias + g_build->radioGot) : 0;
    case Unexported::FIRE_MANAGER: return g_build->fireManagerGot ? *(uintptr_t*)(g_lib.bias + g_build->fireManagerGot) : 0;
    case Unexported::PROJECTILE_INFO: return g_build->projectileInfoGot ? *(uintptr_t*)(g_lib.bias + g_build->projectileInfoGot) : 0;
    case Unexported::CHEAT_WARNED: return g_build->cheatWarned ? g_lib.bias + g_build->cheatWarned : 0;
    case Unexported::MENU_CONTROLS: return g_build->menuControls ? g_lib.bias + g_build->menuControls : 0;
    }
    return 0;
}

bool IsFrameUpdate(const void* fn) {
    if (!g_build || !fn) return false;
    for (uintptr_t f : g_build->frameUpdates)
        if (f && g_lib.bias + f == (uintptr_t)fn) return true;
    return false;
}

uintptr_t Addr(const char* symbol) {
    uintptr_t a = elf::Symbol(g_lib, symbol);
    if (!a) LOGE("the game has no %s", symbol);
    return a;
}

std::vector<int> PoolHandles(const char* poolSymbol) {
    std::vector<int> out;
    static_assert(sizeof(void*) == 8, "the pool's fields are those of the arm64 build");
    auto* slot = reinterpret_cast<uint8_t**>(elf::Symbol(g_lib, poolSymbol));
    uint8_t* pool = slot ? *slot : nullptr;
    if (!pool) return out;
    auto* bytes = Field<int8_t*>(pool, 0x08);
    int size = Field<int32_t>(pool, 0x10);
    for (int i = 0; bytes && i < size; ++i)
        if (bytes[i] >= 0) out.push_back((i << 8) | (uint8_t)bytes[i]);
    return out;
}

bool PoolRoom(const char* poolSymbol, int keep) {
    auto* slot = reinterpret_cast<uint8_t**>(elf::Symbol(g_lib, poolSymbol));
    uint8_t* pool = slot ? *slot : nullptr;
    if (!pool) return false;
    return Field<int32_t>(pool, 0x10) - (int)PoolHandles(poolSymbol).size() > keep;
}

int8_t TrueArea(const void* e) {
    if (!e) return 0;
    static auto* list = (void* const*)Addr("_ZN17CEntryExitManager20ms_visibleEntityListE");
    static auto* count = (const int32_t*)Addr("_ZN17CEntryExitManager21ms_numVisibleEntitiesE");  // -1 after the reset
    static auto* old = (const int32_t*)Addr("_ZN17CEntryExitManager14ms_oldAreaCodeE");
    for (int i = 0, n = list && count && old ? (*count < 32 ? *count : 32) : 0; i < n; ++i)
        if (list[i] == e) return (int8_t)*old;
    return Field<int8_t>(e, 0x4B);  // CEntity::m_nAreaCode
}

int8_t PlayerArea(const void* me) {
    static auto* shown = (const int32_t*)Addr("_ZN5CGame8currAreaE");
    static auto* cutscene = (const bool*)Addr("_ZN12CCutsceneMgr10ms_runningE");
    int8_t own = me ? Field<int8_t>(me, 0x4B) : 0;  // CEntity::m_nAreaCode
    if (own != 0 || !shown || *shown <= 0 || *shown > 127 || (cutscene && *cutscene)) return own;
    return (int8_t)*shown;
}

bool Hook(const char* symbol, void* hook, void** original) {
    int n = elf::Interpose(g_lib, symbol, hook, original);
    if (!n) LOGE("could not hook %s: nothing in the game calls it through a slot", symbol);
    return n > 0;
}

KeepWanted::KeepWanted() {
    static auto findWanted = Fn<uint8_t* (*)(int)>("_Z16FindPlayerWantedi");
    m_wanted = findWanted ? findWanted(-1) : nullptr;
    if (m_wanted) memcpy(m_saved, m_wanted, sizeof m_saved);
}
KeepWanted::~KeepWanted() {
    if (m_wanted) memcpy(m_wanted, m_saved, sizeof m_saved);
}

}  // namespace coop::game
