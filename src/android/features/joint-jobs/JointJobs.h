#pragma once
// Joint side jobs the phone leads (the PC's features/story/jobs, the owner's side): the job runs in our game, a PC player
// who joined drives a vehicle of the job of its own (its copy here), and our game takes that copy for a second player of
// the job by the commands of the job's script (host-rules' watch: before and after a command of our side job with
// others in it):
//  * AMBULAN: a patient near its ambulance gets into it (the ambulance variable of the seat count and of the patient's
//    TASK_ENTER_CAR_AS_PASSENGER is its copy for that command) and counts as delivered when it stops at the hospital;
//  * COPCAR: a criminal's checks near the player take it too, and the criminal fights the nearer of the two; FIRETRU: a
//    burning car wakes as it comes near;
//  * STUNT's rings, KICKSTA's coronas (its Sanchez after the GO), BLOOD's checkpoints count when its vehicle goes through;
//  * QUARRY: "Rockfall" takes a rock into its pit within its reach too, "Sabotage" blows no bomb while it is that near;
//  * PIMP: a girl its car reaches first rides in its car, her run goes on with it;
//  * BURGJB's lockup opens for it and takes the van in at its wheel; a thing it put into our van counts (SIDE_LOOT), the
//    residents woken for it in our house wake here (SIDE_ALARM), and ours woken for us are told (SIDE_ALARM);
//  * SHRANGE: its hits on the copies of our targets break them as our shots (story-sender's G_OBJ_DAMAGE), and round 3
//    counts a part it broke as our player's (IS_CHAR_SHOOTING);
//  * the valet's shift (valet.scm, a streamed script): a guest's car it drives is parked for us.
// mainv1.scm's scripts keep these locals 8 further on than the PC's (PIMP's 7), lined up with main.scm's command by command
// (23.11.2026); the globals by VarMap's pairs.
// Joined to a PC's range (SHRANGE) our own range stays off (SHOOT starts none, its waiting one ends) and the owner's gun is
// ours meanwhile, our own of its slot back after.
// The burglary for two both ways: who joined is let into the houses (and those each game shut by chance are open),
// keeps its own noise meter in place of the owner's, puts a thing down at the van's back with the button "Put it in";
// a thing lifted in one house goes from the other's (g_interiorMan's stealable things here: 32 of 0x20 at +0x4F10).
// Game thread.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace coop::jointjobs {

void Install();
void Update();  // once a frame
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
// host-rules' watch of our side job's script with others in it (a mission's, or the valet's thread)
int32_t* Before(void* script, uint16_t op, const uint8_t* ip, int32_t& was);  // the variable set for this command, or null
int Answer(void* script, uint16_t op);  // the answer in place of the script's own, -1 none
void After(void* script, uint16_t op, const uint8_t* ip);
bool Watched(void* script);  // that script is our joint side job's (the valet's thread too)
// story-sender applied another player's hit on our mission's object (G_OBJ_DAMAGE): our range's parts
void PartnerHit(void* object, bool wasVisible);
// side-jobs: what another player did in our joint burglary
void Stashed(uint8_t from);
void Alarm(float x, float y, float z);
void Taken(int model, float x, float y, float z);  // the other player lifted that thing of a house: ours goes too
bool PutShown();  // who joined, a thing in hand at the van's back: the button "Put it in"
void Put();
int OwnNoise();   // who joined, in a house: our noise meter (0..100) in place of the owner's BURG25, -1 none
extern std::function<std::vector<uint8_t>()> helpers;      // who joined our job (side-jobs)
extern std::function<bool(uint8_t owner)> rangeJoinedTo;    // we joined that player's range
extern std::function<uint8_t()> jobOwner;                   // the owner of the job we joined, 0xFF none
extern std::function<void(float x, float y, float z)> sendAlarm;  // our residents woke: to who joined (side-jobs)
extern std::function<bool(const char* job)> joined;  // we take part in another's job of that name (side-jobs)
// a joint burglary's word (SIDE_LOOT, SIDE_TAKEN, SIDE_ALARM) to its owner, or as the owner to who joined (side-jobs)
extern std::function<void(uint8_t op, int32_t value, float x, float y, float z)> sendBurglary;
// our Blood Ring gave that player's car this health for a repair or a checkpoint it took (side-jobs)
extern std::function<void(uint8_t to, int32_t health)> sendRepair;

}  // namespace coop::jointjobs
