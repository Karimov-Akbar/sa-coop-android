#pragma once
// The host's story mission as its partner on the phone takes part in it (the PC's Missions.cpp):
//  * its start and end (G_MISSION_START, G_MISSION_END): a line in the chat; at the end what the mission showed here
//    goes (onEnd: the app clears the blips, markers, clocks and the scene);
//  * its reward (G_MISSION_REWARD): the money the host got, ours too;
//  * the weapons it gives the host's CJ and takes back (G_MISSION_WEAPON), all of them taken by it too;
//  * its police and street rules (G_MISSION_POLICY: the maximum wanted level, the police and everybody ignoring the
//    player, the wanted multiplier, the densities of people and cars, a wipe or a level of stars) while our player is
//    near the host; far from it our own stand (the PC's KeepOwnRulesFar).
// Game thread.
#include <functional>
#include <string>

namespace coop::hostmission {

void Install();
void Update();  // once a frame: a weapon given once its model is in memory, the rules near the host or our own
void Clear();   // the session ended: our own rules back
extern std::function<void()> onEnd;
extern std::function<void()> onStart;  // the host's story mission started (G_MISSION_START)
bool Running();  // the host's story mission runs
// A weapon the host's mission gave is not our own: in its place the one it pushed out of that slot, or none (the PC's
// MissionWeaponUnder): what is kept of our weapons at the host's save (host-world)
void MissionWeaponUnder(int& type, int& ammo);
extern bool (*sceneHere)();  // the host's cutscene is loaded or plays here (hostscenes::HostSceneHere)
extern bool (*sideJoined)();  // we take part in another player's side activity (sidejobs::Joined)
bool SideThread(const char* name);  // a side activity's script (a gym, a school, a date): no story trigger
std::string Name();  // its script's name (CPRACE: a race of the host's), empty for none
// the host's move took us out of our own car by its full vehicle (host-scenes): FollowHost gives us a new one there, as
// the PC's ForgetOwnRide
void ForgetOwnRide();

}  // namespace coop::hostmission
