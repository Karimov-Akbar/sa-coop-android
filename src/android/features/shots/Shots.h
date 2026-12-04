#pragma once
// The bullets a player fires from a vehicle (G_BULLET, the PC's Shots.cpp): a drive-by out of the window, a boat's guns
// (CVehicle::FireFixedMachineGuns), an aircraft's (CVehicle::FirePlaneGuns: the aircraft is the shooter). The copy of
// that player in the other games fires none of them: a vehicle's guns run for a player's own vehicle only, and a copy in
// a car is seated by its states. Each game tells the bullets its player fires from a vehicle, the others draw them on its
// copy: the trace, the muzzle flash, the shot's sound. The hits count as before: the shooter's game reports them.
// A copy's own shots on foot get their whole trace here too: the game draws a short faint piece at random, often none.
// Game thread.
#include <cstdint>

namespace coop::shots {

void Install();
void Update();  // once a frame: ours out, theirs drawn 200 ms late (a copy's own shot comes meanwhile)
void OnPeerLeave(uint8_t id);
void Clear();
// A round of FireOneInstantHitRound (fire's hook calls it after the game's): our boat's guns when we drive one
void OnRound(const float* start, const float* end);

}  // namespace coop::shots
