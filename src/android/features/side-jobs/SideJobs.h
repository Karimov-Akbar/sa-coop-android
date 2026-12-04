#pragma once
// Another player's side job we join (the PC's shared side activities, G_SIDE in Missions.cpp there): its taxi,
// paramedic, firefighter or vigilante job, a race, the courier, a burglary, the quarry... A PC player calls us in while
// its job starts; the phone answers in a dialog within 20 s (with no dialogs, AML 1.4.0, the answer is no). Saying yes:
//  * the job's texts, marks, markers and clocks show here (net::Session::FromStory takes its owner as the host's
//    mission), and they go with its end;
//  * we are brought next to its owner: in a seat of its vehicle, or at the wheel of one like it beside us where each
//    works with its own (the owner's game takes our car's copy for a second player of the job: patients get in, the
//    criminals and fires wake up for it, its rings and coronas count), in the owner's booth at the range;
//  * we are paid as it pays (SIDE_PAY each fare, SIDE_END the rest);
//  * a taxi job of our own in the owner's: each drives its own fares, ours paid to the owner too (the PC's parallel).
// The host's job leads its marks (SIDE_LEADS): who did not join leaves them out. A job of our own, a story mission of
// the host's or the owner gone ends ours (SIDE_LEAVE). Ours is offered to the others from the SA:COOP menu in its
// first 20 s (the PC's owner side): who joins sees what it shows (story-sender) and is paid as it pays.
// The courier for two both ways (the PC's #28): who joined throws its own packages (the button "Throw"), one in the leader's
// ring goes to the leader (SIDE_DROP), whose script counts its own package put there. Not on the phone: the burglary's
// loot of who joined and the PC's Jobs.cpp for our own jobs (patients in its ambulance, its fires, the range's lanes).
// Game thread.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace coop::sidejobs {

void Install();
void Update();  // once a frame
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerLeave(uint8_t id);
void OnHostMission();  // the host's story mission started: another player's job is left for it
bool Joined();         // we take part in another player's side job now
// our own side job with others in it (story-sender sends its texts, marks, markers and clocks meanwhile)
bool Owning();
std::vector<uint8_t> Helpers();  // who joined ours
bool JoinedTo(uint8_t owner, const char* job);  // we take part in that player's job of that name
// the courier's job of a PC we joined, in a vehicle: the button "Throw" (a package of ours toward the nearest ring)
bool CourierThrowShown();
void CourierThrow();
extern std::function<std::vector<float>()> ringsShown;  // the checkpoints shown now, x y z each (mission-markers)
uint8_t JobOwner();  // the owner of the job we joined, 0xFF for none
bool JoinedValet();  // we joined another's valet shift
void SendAlarm(float x, float y, float z);  // our burglary's residents woke for us there: to who joined
extern std::function<void(uint8_t from)> onLoot;  // who joined our burglary put a thing into our van (joint-jobs)
extern std::function<void(float x, float y, float z)> onAlarm;  // its residents woke for it there (joint-jobs)
extern std::function<void(int model, float x, float y, float z)> onTaken;  // a thing of a house lifted there (joint-jobs)
// a joint burglary's word to its owner (we joined) or to who joined ours: SIDE_LOOT, SIDE_TAKEN (model, its place),
// SIDE_ALARM (where)
void SendBurglary(uint8_t op, int32_t value, float x, float y, float z);
void SendRepair(uint8_t to, int32_t health);  // our Blood Ring's health for the car of who joined (joint-jobs)
bool CanCall();         // ours may be offered now: the SA:COOP menu's button
std::string CallText();
void Call();
extern std::function<void()> onOwnerResync;  // who joined ours gets all it shows again (story-sender)
// what a joined job showed here goes (the app clears the marks, the markers and the clocks)
extern std::function<void()> onDrop;
// the host's story mission runs: no call is taken meanwhile (the PC's HostMissionRecent)
extern std::function<bool()> hostOnMission;
// a side activity's launcher thread (hostmission::SideThread): what it launches while we take part in another's ends
extern bool (*sideThread)(const char* name);
// someone joined our Kickstart or Blood Ring: one score for both now, its contest is off (contest::Drop)
extern std::function<void()> onStadiumJoin;
extern std::function<void()> onCalled;  // ours was offered as a joint one: no contest of it (contest::JointCalled)

}  // namespace coop::sidejobs
