#pragma once
// The phone's cheat codes: the window of the game's cheats by kind, opened from the SA:COOP window. The phone's game takes
// no code from a keyboard (features/cheats/Cheats.h): a tap here applies the cheat as a typed code does on the PC, and a
// switch that is on is green. Drawn by the game, worked by touches; the game goes on behind it.

namespace coop::cheatsmenu {

void Open();
void Draw();  // in CHud::Draw while it is open

}  // namespace coop::cheatsmenu
