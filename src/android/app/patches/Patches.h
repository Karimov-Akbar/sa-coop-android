#pragma once
// Guards against the game's own crashes the PC's mod met (src/client/app/patches/Patches.cpp there), on this build's code:
// a ped's last step into a car deleted meanwhile, all of a ped's animations ending in one update, a script brain started
// when the script pool is nearly full, a save with our player in an own skin, a model with no model info, CJ's clothes
// built into a skin's model, our commands clearing the spots of copies, the col model pool, procedural objects deleted
// by others, a destroyed object left in the object pool, and a loaded save's mission flag left up. Game thread.

namespace coop::patches {

void Install();
void Update();  // once a frame, in and out of a session

}  // namespace coop::patches
