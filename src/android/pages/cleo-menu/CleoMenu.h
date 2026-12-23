#pragma once
// The phone's CLEO scripts that start by hand (.csi). The list opens by the "CLEO" button of the SA:COOP window and, as
// CLEO's own did, by a swipe down the middle of the screen: a tap starts a script and closes the window, as the script's
// own menu is worked by touches on the screen; a green one runs and a tap ends it.
#include <string>

#include "features/cleo/Cleo.h"

namespace coop::cleomenu {

void Open();
void Draw();  // every frame in CHud::Draw: opens by the swipe, draws while it is open
void Ended(const std::string& script, cleo::Why why, int command);  // tells the player of a script the core ended

}  // namespace coop::cleomenu
