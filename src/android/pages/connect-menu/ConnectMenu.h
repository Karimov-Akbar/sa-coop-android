#pragma once
// The phone's F9: the SA:COOP button at the top of the screen opens the window of the PC's F9 (src/client/pages/
// connect-menu there): joining by an invite code or an address, hosting a game for 2-4 players with the host's choices,
// and in a game the invite code, the players with going over to them, the chat. Drawn by the game, worked by touches;
// the game goes on behind it.

#include <functional>

namespace coop::connect {

// the skins', the animations' and the cheats' windows (the PC's F4 and U; the PC has no window of cheats: its players
// type them), set by the app: the window closes and that one opens
extern std::function<void()> onSkins, onAnims, onCheats, onScripts;

// in CHud::Draw: the button, and the window when it is open; inMenu: over the game's main menu with no game running
// (MobileMenu::Render), as the PC's F9 opens in its menu: the button and the window alone, no skins or animations there
void Draw(bool inMenu = false);
void Open();  // the window opens on its next frame (the chat's /coop, as the PC's)
bool Close();  // false: it was not open
void Install();  // the tiles of the game's own menus: SA:COOP in the title's, which opens the window, and «Quit game»
bool Touch(int type, int id, int x, int y);  // Android's UI thread: true when the touch is ours

}  // namespace coop::connect
