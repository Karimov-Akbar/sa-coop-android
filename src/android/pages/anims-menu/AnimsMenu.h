#pragma once
// The phone's U: the window of the animations our CJ plays (the PC's pages/anims-menu), opened from the SA:COOP window.
// The PC's kinds (emotions, poses, actions, dances) and names; a tap starts one at once, "Стоп" or a move of the stick
// ends it. Drawn by the game, worked by touches; the game goes on behind it.

namespace coop::animsmenu {

void Open();
void Draw();  // in CHud::Draw while it is open

}  // namespace coop::animsmenu
