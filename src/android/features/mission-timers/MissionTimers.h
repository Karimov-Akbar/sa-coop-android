#pragma once
#include <functional>
// The host's story mission's clock and counters on the phone (G_ONSCREEN of the PC's Missions.cpp). The PC sends its
// whole COnscreenTimer with the values of the script variables it shows, and its partner puts them into its own. Those
// are variables of the PC's main.scm, which the phone's mainv1.scm lays out otherwise: the phone draws the clock and
// the counters itself from the values sent, the labels from its own texts by their keys. "Home Invasion"'s noise meter
// (GUNS1_5) is each player's own, as the PC's partner keeps it: the sound level where our player stands inside the
// house heaps it up, and a full one wakes the colonel in the host's game too (G_NOISE). Game thread.

namespace coop::missiontimers {

void Install();
void Update();  // once a frame: our own noise meter in "Home Invasion"
void Draw();    // with the HUD
void Clear();   // the session ended
// a joint burglary we joined: our noise meter (0..100) in place of the owner's, -1 none (joint-jobs)
extern std::function<int()> burglaryNoise;
// our own dance beside the host's (minigames): it shows its own score, the host's counters wait meanwhile
extern std::function<bool()> ownDance;

}  // namespace coop::missiontimers
