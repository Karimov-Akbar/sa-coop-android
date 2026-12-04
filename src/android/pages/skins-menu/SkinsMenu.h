#pragma once
// The phone's F4: the window of skins to wear (the PC's pages/skins-menu), opened from the SA:COOP window. The PC's six
// tabs: the game's people in four groups (men, women, gangs, the service) by the names of peds.ide, the mod's packs (one
// pack at a time, chosen with the arrows) and the player's own skins; a page at a time. A tap puts the skin on at once,
// "CJ" takes it off. Drawn by the game, worked by touches; the game goes on behind it.

namespace coop::skinsmenu {

void Open();
void Draw();  // in CHud::Draw while it is open

}  // namespace coop::skinsmenu
