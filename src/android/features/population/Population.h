#pragma once
// Population between the games (the PC's Population.cpp):
//  * near the host (60 m, 90 m to stop) only the host's game makes people, traffic and parked cars: ours shows the host's
//    copies (entities/ped, entities/vehicle), unless our player is wanted (the chase is our traffic's and police's; the
//    parked cars stay the host's);
//  * indoors during the host's story mission its interiors hold who its script put there;
//  * our people and cars another player is near (50 m, a car 140 m) are not removed while ours are within 100 m of them
//    (CPopulation::ManagePed, CCarCtrl::PossiblyRemoveVehicle): they vanished in front of the other player.
// Farther, one the other player is clearly nearer to goes to its game (the PC's QueueGiveAway: people 30 m nearer to
// it and 60 m from ours, cars 40 m nearer and past our 100 m). An interior's people come in the game of the player there
// first (G_INTERIOR_POP when both came in at once: the host's stay).
// Game thread.
#include <cstdint>
#include <functional>

namespace coop::population {

void Install();
void Update();  // once a frame
void Clear();
extern std::function<bool()> hostOnMission;  // the host's story mission runs (host-mission)
// whose people and cars cover the players of a joint side activity: ours when we lead one with others in it, the
// leader's when we joined one (side-jobs), 0xFF for none (the host's then)
extern std::function<uint8_t()> sideSource;
extern void* (*toyOf)(uint8_t player);  // that player's RC toy, its copy here (rc-toys): the people are made around it

}  // namespace coop::population
