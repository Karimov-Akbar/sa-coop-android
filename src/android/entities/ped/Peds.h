#pragma once
// People over the network in the PC's messages (src/client/entities/ped/Peds.cpp there): a person has one owner, the
// game that runs it; the others keep a copy that walks where its owner's is. The phone copies the people the others
// announce near its player (traffic, a mission's people) and runs those given to it (G_PED_OWNER). Our player's hits on
// a copy go to its owner (G_DAMAGE), who applies them; damage to our player told by another game is applied here.
#include <cstdint>
#include <vector>

namespace coop::peds {

void Install();
void Update();  // once a frame: copies moved, ours told
void Clear();
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerLeave(uint8_t id);
void OnResync(uint8_t from);  // its game started over: what it owned is gone there
int HandleOf(uint16_t netId);  // the script handle of that person here (ours or a copy), -1 when it is not here
uint16_t NetIdOf(void* ped);   // a person of the network (ours or a copy), 0 for one of this game alone
bool OwnedByUs(uint16_t netId);  // ours to tell the others about (a copy is another game's)
int OwnerOf(uint16_t netId);     // the game that runs that person, -1 for one not of the network
std::vector<int> MirrorHandles();  // the script handles of the copies here of other games' people (app/patches: saves)
std::vector<uint16_t> OwnedBy(uint8_t owner);  // the net ids of that game's people here
// Our passer-by our population would drop while that player is nearer (features/population): to its game next frame
// (G_PED_OWNER, the PC's QueueGiveAway). noGround: our ground under it is gone, it goes even in view. False: not ours to give.
bool QueueGiveAway(void* ped, uint8_t to, bool noGround);
// A person in our car that goes to that game with the car (entities/vehicle): ours, the game's, not a cop's kind
bool CanGiveWithCar(void* ped);
void GiveWithCar(void* ped, uint8_t to);  // at once: the car's message follows
// The player whose hit (G_DAMAGE) last reached our person, 0xFF none: applied with no hitter here (a copy as the hitter
// charged our player crimes), kept for the host's mission's HAS_CHAR_BEEN_DAMAGED_BY_CHAR (features/host-rules)
// another game's person in that seat of the car or on its way in by its states (the PC's SeatClaimed), not yet seated here
bool SeatClaimed(void* car, int seat);
// app: as the host our story mission goes to the others (story-sender); the host's story mission runs (ours as the host)
extern bool (*missionSending)();
extern bool (*hostStoryRuns)();
uint8_t LastHitBy(void* ped);
void ForgetHit(void* ped);  // CLEAR_CHAR_LAST_DAMAGE_ENTITY
// A seated one's drive-by as its owner's (a person's copy, a player's): the game's gang drive-by task leans it out, aims
// and fires (firing) at the target char (a handle) or the point x, y, z; its shots are real here. No aim, another
// target: seated again. lastTarget and taskMs are the caller's, kept from frame to frame.
void HoldDriveBy(void* ped, int handle, int weapon, bool aiming, bool firing, int target, float x, float y, float z,
                 int& lastTarget, uint64_t& taskMs);
// A script task given to the ped is still waiting for it to take it up (its record holds the event): a new one would only
// take another of the game's 128 task records (the PC's TaskPending)
bool TaskPending(void* ped);

}  // namespace coop::peds
