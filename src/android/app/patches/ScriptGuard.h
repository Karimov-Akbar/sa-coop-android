#pragma once
// The game's scripts and pools against values that came with another player's world (the PC's security check of 09.12):
// an array's index that leaves the array's own memory is read as 0 for the command, a handle past its pool is none.
// Game thread (ScriptGuard.cpp).

namespace coop::patches {

void InstallScriptGuards();

}  // namespace coop::patches
