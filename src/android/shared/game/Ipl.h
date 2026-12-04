#pragma once
// The parts of the map of this build (CIplStore, read off CIplStore::Save, Load, GetIplName, FindIplSlot and the
// request/remove calls of 2.11.311): CIplStore::ms_pPool keeps its objects at 0, the byte map at 8 (negative: a free slot)
// and the size at 0x10; an IplDef is 0x34 bytes, the PC's: the name +0x10 (18 bytes), loaded +0x2D, held by a script
// +0x2F (RequestIplAndIgnore and RemoveIplAndIgnore set it), taken out when far +0x30 (RemoveIplWhenFarAway). The save
// writes "loaded and held" for each slot. CIplStore::GetIplName gives 0x10 for a free slot: the name goes through Def.
#include <cstdint>
#include <string>

namespace coop::game::ipl {

constexpr int kFlags = 0x2D;  // the four bytes the save and the session's end look at
uint8_t* Def(int slot);       // null for a free or a wrong slot
int Count();                  // the pool's size, 0 without it
std::string Name(int slot);   // "" for a free or a wrong slot
inline bool Held(const uint8_t* def) { return def[0x2D] && def[0x2F]; }

}  // namespace coop::game::ipl
