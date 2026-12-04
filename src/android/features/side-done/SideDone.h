#pragma once
// Side jobs and challenges done in either game (the PC's Progress.cpp, G_SIDE_DONE): a job's completion flag (main.scm's
// global of the PC, numbered as the PC's; the phone's own by VarMap) newly up in one game goes up in the other with its
// reward: the paramedic's health, the vigilante's armour, the firefighter's fire proofing, the burglar's stamina, the taxi's
// nitro and the pimp's cheat, the gym's stamina; the host's world counts it as progress. The passes of trucking and the
// quarry count for both. Not here: the property's asset rewards (the PC's AssetPickups) and Blood Bowl's car (the host's
// car generator). Game thread.

namespace coop::sidedone {

void Install();
void Update();  // once a frame: ours newly done go out once a second
void Clear();   // the session ended: the next one starts from what is there then

}  // namespace coop::sidedone
