#pragma once
// Pickups the players see alike (G_PICKUP_EVENT, G_PICKUP_CREATE, the PC's Pickups.cpp, the same messages). The street's
// pickups lie at the same places in every game (the same script makes them; places in eighths of a metre), so they match
// by model and place:
//  * one that comes back (weapons, health, armour on the street) taken in another game is gone here for the same time;
//  * one that does not is removed here and recorded as collected, so a script waiting for it (the host's mission) goes
//    on; a one-off weapon of the host's mission (a parachute, an extinguisher) goes to every player who has none of it;
//  * a police bribe taken by another player in the car we ride in lowers our stars too;
//  * a tag sprayed in one game is sprayed in the others, and the host's mission's wipes of its area (SET_TAG_STATUS_IN_AREA)
//    leave a partner's tags of that mission painted (the PC's "Tagging Up Turf").
// Pickups that appear in one game only are announced: the loot of a person killed here, a dropped jetpack, a gang war's
// reward, the pickups of our story mission as the host; the host's courier's package taken away goes here too (EV_GONE).
// Not here: the world's collectibles (horseshoes, oysters,
// snapshots) and the takings of properties, the phone's world is its own save; a restarted partner's world state.
// Game thread.
#include <cstdint>

namespace coop::pickups {

void Install();
void Update();  // once a frame
void OnPeerResync(uint8_t id);  // its game started over: what we announced and still lies here goes again
void Clear();
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
// that pickup of ours (a script's handle) is as if taken until `ms` after the last such word, then back by itself
void KeepTaken(int handle, uint32_t ms);
extern void* (*runningScript)();     // the script whose command runs now (host-rules), null in the engine's code
extern bool (*hostStoryRuns)();      // the host's story mission runs (as the host: ours)
extern bool (*missionSending)();     // as the host: our story mission goes to the others (story-sender)

}  // namespace coop::pickups
