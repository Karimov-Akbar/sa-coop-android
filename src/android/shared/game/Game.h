#pragma once
// The game's library: libGame.so of GTA SA 2.11.311 (arm64), the build of the mod's own APK. Functions and variables by
// their exported C++ names.
//
// Classes are views over game memory, as on the PC (src/client/shared/game/Game.h), but with the mobile layout: 64-bit
// pointers and the port's own fields move almost every field (CPed::m_nMoveState is 0x534 on the PC, 0x550 here). The
// layout of 2.11.311 is that of 2.10: AML's plugin SDK (aml-psdk, 2.10) compiled for arm64 gives the same offsets as
// the code of 2.11.311 uses (CPed 0x988 bytes, m_ePedState 0x54C, m_pVehicle 0x708, weapons at 0x730 by 0x20, slot
// 0x8DC, CPlayerInfo 0x1D8; 22.11.2026). Each offset below was read off this build's code.
#include <cstdint>
#include <vector>

#include "shared/platform/elf/Elf.h"

namespace coop::game {

// Finds the game's library and checks its build. False: an unknown build, the mod must not touch it.
bool Bind();
const elf::Library& Lib();

// Address of an exported symbol; 0 (and a log line) when there is none.
uintptr_t Addr(const char* symbol);
template <typename F>
inline F Fn(const char* symbol) {
    return reinterpret_cast<F>(Addr(symbol));
}
template <typename T>
inline T& Var(const char* symbol) {
    return *reinterpret_cast<T*>(Addr(symbol));
}
template <typename T>
inline T& Field(const void* base, int off) {
    return *reinterpret_cast<T*>((uint8_t*)base + off);
}

// A variable the library does not export, by its place in this build; 0 in another build (what needs it stays off).
// PLAYER_CLOTHES: CClothes' PlayerClothes, what model 0 was built with last (CClothes::RebuildPlayer passes it on to
// ConstructPedModel as the old description and copies the new one into it)
// ENEX_POOL: CEntryExitManager::mp_poolEntryExits, the CPool* of the entrances (CEntryExit 0x40 bytes here: the PC's
// 0x3C with a 64-bit m_pLink)
// RADIO: AERadioTrackManager (CAERadioTrackManager: the station playing at 0xE9, 0xFF off; RetuneRadio's request 0x7C)
// FIRE_MANAGER: gFireManager (CFireManager: 60 CFire of 0x38 bytes from its start)
// PROJECTILE_INFO: gaProjectileInfo (32 CProjectileInfo of 0x38 bytes)
// CHEAT_WARNED: CCheat::AddToCheatString's own bool: its warning YOUCHTD was shown after a cheat turned on, once a run
enum class Unexported { PLAYER_CLOTHES, ENEX_POOL, RADIO, FIRE_MANAGER, PROJECTILE_INFO, CHEAT_WARNED, MENU_CONTROLS };
uintptr_t Address(Unexported what);
// One of RpAnimBlendClumpUpdateAnimations' five frame callbacks (skinned, not skinned, their compressed kinds, off screen):
// local functions of the library, by their places in this build (app/patches)
bool IsFrameUpdate(const void* fn);

// Redirects the game's calls of `symbol` to `hook` (elf::Interpose); logs and returns false when nothing calls it so.
bool Hook(const char* symbol, void* hook, void** original);

struct CVector {
    float x, y, z;
};
struct CRGBA {
    uint8_t r, g, b, a;
};

// The handles of a pool's live slots (CPools::ms_pPedPool, ms_pVehiclePool): CPool here keeps its objects at 0, the byte
// map at 8 (bit 7: a free slot, the rest the slot's id) and the size at 0x10 (CPools::GetPed, SavePedPool), and a handle
// is the index << 8 | that byte, which CPools::GetPed and GetVehicle take
std::vector<int> PoolHandles(const char* poolSymbol);
// Whether a pool has more than `keep` free slots: the game's own (traffic, a mission's) keep theirs. CPool::New of a full
// pool gives null, which the constructors of CVehicle and CObject do not check (the PC's HasRoom, kKeepVehicles 10).
bool PoolRoom(const char* poolSymbol, int keep);
constexpr int kKeepVehicles = 10;
constexpr int kKeepObjects = 20;  // as the PC's: the game's own objects keep these

// An entity's area, with a door's fade seen through: for the fade of a player going through a door the game parks up to
// 32 things in its view in area 13 (CEntryExitManager::SetAreaCodeForVisibleObjects) and puts them back after it
// (ResetAreaCodeForVisibleObjects). Area 13 is a real interior too: read plainly, an empty car by the door stood where no
// player is, left the network, another game took its copy over, and after the fade both had two (the PC's TrueArea).
int8_t TrueArea(const void* e);
// Our player's area as the other games are told it and as theirs is compared with it: CJ's own, or outside a cutscene
// the interior a script shows while CJ's own stays 0 (HEIST2's dam hall: SET_AREA_VISIBLE alone, the PC's 06.12)
int8_t PlayerArea(const void* me);

// CPlayerInfo is 0x1D8 bytes (FindPlayerCoors: index * 472); its first field is the player's CPed*.
constexpr int kPlayerInfoSize = 0x1D8;

// The engine charges a crime to the player in focus (FindPlayerWanted(-1)): another player's hit applied here, its car's
// blow, a cop diving from its car raised our wanted level. Our CWanted is put back as it was after (the PC's KeepWanted):
// this build's is 0x3A0 bytes, its police scanner's audio entity from 0x308 (CPlayerPedData::AllocateData), left alone.
class KeepWanted {
public:
    KeepWanted();
    ~KeepWanted();
    KeepWanted(const KeepWanted&) = delete;
    KeepWanted& operator=(const KeepWanted&) = delete;

private:
    uint8_t* m_wanted = nullptr;
    uint8_t m_saved[0x308];
};

}  // namespace coop::game
