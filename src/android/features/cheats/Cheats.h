#pragma once
// Cheats that change the shared world (G_CHEAT, the PC's Cheats.cpp): weather, game speed, traffic, pedestrians, themes,
// car behaviour. One typed here (CCheat::AddToCheatString, which CCheat::DoCheats calls for each key of a keyboard) or
// chosen in the cheat menu (Apply) goes to the others; theirs is applied here as the game applies a typed one (its
// function in CCheat::m_aCheatFunctions, else its switch in m_aCheatsActive), a switch only when its state here differs,
// and a theme's clothes and katana stay our player's. Cheats for the player alone stay where they were applied. The
// host's ban on its partners' cheat codes (#118) holds here as on the PC: the keys a partner types are not taken, the
// menu applies none.
// This build has 111 cheats to the PC's 92 (its own switches after the time travel, the gambler after the muscle): the
// PC's number n is n here up to 2, n + 7 up to 37, n + 8 up to 91, read off the functions in the table (23.11.2026).
// A code typed on a keyboard does not reach its cheat in this build (read off its code, 25.11.2026): CCheat::DoCheats
// passes every letter twice (RsKeyToOSWKey gives 'H' and 'h' one key, LIB_KeyboardPressed is true for both), and the
// codes' table m_aCheatHashKeys is the PC's 92 in the PC's order while AddToCheatString runs the function of the same
// number here (the PC's HESOYAM would give the fourth weapon set). The phone's players take them from the menu.
// Game thread.
#include <cstdint>
#include <string>

namespace coop::cheats {

void Install();
void Update();  // the game's thread between frames: the cheat chosen in the menu applied

// The cheat menu's side (pages/cheats-menu), by this build's numbers (m_aCheatFunctions, CheatLabel)
bool On(int here);      // its switch is on (m_aCheatsActive)
std::string Blocked();  // why none can be applied now (the host's ban, a cutscene); empty: they can
// applied at the next Update as AddToCheatString applies a typed one (the game's line, the times cheated, its function
// or its switch); a world cheat goes to the others then
void Apply(int here);
bool Pending();  // one asked for is not applied yet
// Any vehicle of the game put down in front of our player as a vehicle cheat puts one (CCheat::VehicleCheat: not indoors,
// the model loaded first), at the next Update, counted as a cheat; the host's ban holds. In those colours of the game's
// palette (the showroom's choice: CVehicle +0x574-0x577 as CVehicle::SetupRender reads them), before the vehicles' sync
// tells the others of it. What came of the last one:
enum class Spawned { NONE, PUT, INDOORS, FAILED };
// a cheat of ours that is no code of the game's was used (MapTeleport): the times cheated and the game's mark, as a typed one
void CountCheat();
void SpawnVehicle(int model, const uint8_t colour[4]);
Spawned LastSpawn(int& model);  // NONE until the next one is done

}  // namespace coop::cheats
