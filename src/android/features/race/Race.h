#pragma once
// A race for two on the phone (the PC's features/story/race, G_RACE): the owner's game (a PC's) takes the player who
// joined its race, or the partners near the host at its story race's countdown, for one more racer and sends each its
// place, the owner's place, its lap and its next checkpoint (OP_STATE): the phone shows that checkpoint and its blip of
// its own and the places on the right, and the result in the chat at the end (OP_DONE). Riding with a racer or near it
// (150 m) its place shows (OP_WATCH). At the host's story race (CPRACE) we get a car like the host's beside us while
// its car stands at the start (the PC's StoryCar). The phone's own race goes the same way to who joined it (a joint
// race, sideHelpers) or, as the host's story race (Cesar's), to the partners by it at its countdown: CPRACE's racers and
// route are read from its locals (their places in mainv1.scm lined up with main.scm's).
// Game thread.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace coop::race {

void Install();
void Update();  // once a frame
void Draw();    // the places, on the HUD
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
extern std::function<std::string()> hostMission;  // the name of the host's story mission running, empty for none
extern std::function<std::vector<uint8_t>()> sideHelpers;  // who joined our joint side job (side-jobs)
extern std::function<bool()> storyRace;                    // our CPRACE is the host's story race (ours as the host)

}  // namespace coop::race
