#pragma once
// The pause menu's map (Menu_MapRender) with a target of ours on it (its blip in gMobileMenu + 0x68): a button at its top
// right moves our player there (17.12.2026, the phone alone), on foot or as a vehicle's driver with the vehicle. A cheat:
// the host's ban on cheat codes takes it away (Blocked), it counts as one and it works with no session too. Not from a
// building, a passenger's seat, a train, aboard another vehicle or while a script holds our player. The ground there is
// loaded first; over water the player comes to its surface. The game then goes on from the menu.
#include <cstdint>
#include <string>

namespace coop::cheats {

void InstallMapTeleport();
// over the menu, after MobileMenu::Render (the game's thread): true when it drew text (CFont's buffer wants a flush)
bool DrawMapButton();
bool MapTouch(int type, int id, int x, int y);  // Android's UI thread, before the menu's own: true when it is the button's
void UpdateMapTeleport();                        // the game's thread between frames: the move asked for
extern bool (*riding)();  // our player rides aboard another's vehicle (features/aboard)

}  // namespace coop::cheats
