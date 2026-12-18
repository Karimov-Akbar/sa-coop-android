#pragma once
// «Quit game» in the game's own menus. 2.11.311 has no way out but the phone's Back in the title's menu, and that one
// leaves the player on the home screen with the game's process alive: from a game they swiped it away in the recent apps
// (12.12.2026). A tile of the pause menu and of the title's menu (pages/connect-menu adds it beside SA:COOP) asks with
// the game's own question, and Back in the title's menu goes the same way: the network game ends, the game saves for
// «Resume» as on any pause, SA:COOP's launcher opens and ends this process (LauncherActivity).

namespace coop::quit {

extern void (*onLeave)();  // the first frame of it: the network game ended as by the SA:COOP window's button
extern bool (*onBack)();   // Back in the title's menu: true when it closed a window of ours instead

void Install();
void Ask(bool inGame);  // the tile: the question over the menu
void Update();          // each frame after the game's own update

}  // namespace coop::quit
