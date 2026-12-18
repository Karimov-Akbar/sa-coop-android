#pragma once
// The radar's traces of this build and the entrances they are drawn at, read off its code (22.11.2026, llvm-objdump of
// libGame.so 2.11.311: CRadar::SetCoordBlip, ClearActualBlip, the setters, DrawCoordBlip, Draw3dMarkers, CRadar::Save,
// CEntryExit::GetPositionRelativeToOutsideWorld, PlaceRedMarker).
//
// CRadar::ms_RadarTrace: 250 traces of 0x30 bytes (the PC: 175 of 0x28). colour 0x00, entity handle 0x04, position
// 0x08, counter 0x14 (a blip's handle is index | counter << 16), sphere radius 0x18, scale 0x1C, CEntryExit* 0x20,
// sprite 0x28, the PC's byte 0x25 at 0x29 (bit 0 bright, 1 in use, 2 short range, 3 friendly, 4 remain, 5 fade, 6-7 a
// coordinate blip's appearance), the PC's byte 0x26 at 0x2A (bits 0-1 the display: bit 0 the 3D marker, a contact point's
// yellow cylinder in Draw3dMarkers, bit 1 the radar's blip in DrawCoordBlip; bits 2-5 the type).
//
// CRadar::Save writes every coordinate and contact blip in use into a save (and the entity blips as not in use): a blip
// the mod makes on another game's word must not stay in this player's own game, and an own one changed for the session
// goes in as it was. Game thread.
#include <cstdint>

namespace coop::game::radar {

constexpr int kTraces = 250, kTraceSize = 0x30;
constexpr int COLOUR = 0x00, ENTITY = 0x04, POS = 0x08, COUNTER = 0x14, SCALE = 0x1C, ENEX = 0x20, SPRITE = 0x28,
              FLAGS = 0x29, KIND = 0x2A;
enum : uint8_t { F_BRIGHT = 1, F_IN_USE = 2, F_SHORT_RANGE = 4, F_FRIENDLY = 8 };
enum : uint8_t { TYPE_CAR = 1, TYPE_CHAR = 2, TYPE_OBJECT = 3, TYPE_COORD = 4, TYPE_CONTACT = 5, TYPE_SPOTLIGHT = 6 };

bool Install();  // false: no traces in this build (nothing here works then)
uint8_t* At(int index);   // a trace, null out of range
uint8_t* Of(int handle);  // the blip's trace while it lives (in use, the handle's counter), else null
inline bool InUse(const uint8_t* t) { return t && (t[FLAGS] & F_IN_USE); }
inline int Type(const uint8_t* t) { return (t[KIND] >> 2) & 0xF; }

// A blip the mod made on another game's word: not written into a save of ours. Forget it when it is removed.
void Mine(int handle);
void Forget(int handle);
bool IsMine(int index);

// An own trace the mod changes for the session (hidden, or dressed as another game's): its own look is kept, goes into a
// save as it was and comes back with PutBack (one trace) or PutBackAll (the session's end).
void KeepLook(int index);
// ...one of them hidden because the host's world has no such point (or shown again): a co-op save (overlay::coopSave)
// leaves such a one out
void HiddenUnderHost(int index, bool hidden);
// A co-op save holds the host's start points the mod made here as contact points of this colour: once it is loaded,
// features/host-world gives them to our script (StoryThreads: their blips into its variables). One of kCoopContact is of
// a save made before 13.12.2026, whose story's threads were not the host's yet. A point no row of the script's fits stays
// so: features/mission-blips takes it away once ours stands there or a mission starts by it
constexpr uint32_t kCoopContact = 0x5AC00901, kCoopStory = 0x5AC00902;
bool IsCoopContact(const uint8_t* trace);
void PutBack(int index);
void PutBackAll();
bool Kept(int index);

// The map's own target (gMobileMenu + 0x68: PlaceRedMarker keeps its blip there, SettingsBeforeStartingGame clears it),
// 0 when there is none
int MapTarget();

// The entrances of this build (CEntryExitManager::mp_poolEntryExits, game::Unexported::ENEX_POOL): CEntryExit 0x40 bytes,
// the door's rectangle 0x08, its z 0x18, the exit 0x20 (x, y, z), the flags 0x30, the area 0x32, m_pLink 0x38.
void* EnexAt(int index);
int EnexIndex(const void* enex);
// Another game's entrance index for a blip at x, y, z (inside the interior it leads to): ours of that index when it leads
// there (the radar's exit within 200 m), else ours whose exit is nearest within 200 m. The PC's map files (and its mods)
// number the entrances, so the index alone may name another door here. Null: none.
void* EnexFor(int index, float x, float y, float z);
// The street's door into `area` for one inside at x, y (that door's other side within 150 m: another building of the area
// is farther), the one nearest to hx, hy (where it was last seen in the street): the PC's StreetDoorOf. Null: none.
void* StreetDoorOf(int area, float x, float y, float hx, float hy);
// Our player moved into `area` (or out to the street, 0) by the mod, not through a door (the PC's LightArea): the
// interior's own light, the sky colour of its nearest door within 150 m (CEntryExit::m_nSkyColor 0x33, as
// CEntryExit::TransitionFinished gives it: CTimeCycle::StartExtraColour), none in the street
void LightArea(int area, float x, float y);
// ... and the street's door of that interior nearest to hx, hy (where he was outside) taken as his way in (the PC's
// UseStreetDoor; SET_CHAR_HAS_USED_ENTRY_EXIT: his blip at that door, its exit to that street), the area his and shown
void UseStreetDoor(int area, float x, float y, float hx, float hy);

}  // namespace coop::game::radar
