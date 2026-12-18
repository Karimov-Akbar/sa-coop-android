#pragma once
// Vehicles over the network in the PC's messages (src/client/entities/vehicle/Vehicles.cpp there). A vehicle has one
// owner, the game that drives its physics and sends its state; the others keep a copy (a mirror) moved by those
// states. The phone networks the vehicles its player sits in (the PC also its traffic near the others), and copies the
// vehicles the others announce near its player or with a player inside. Its player at the wheel of a copy takes the
// vehicle over (G_VEH_OWNER): a copy of the traffic becomes this game's traffic, a copy of a script's car stays a
// mission's car until the script of the game that gave it lets go (G_VEH_SCRIPT_FREE, both ways). Game thread.
#include <cstdint>
#include <vector>

#include "common/api/protocol/VehicleWire.h"
#include "shared/game/Game.h"

namespace coop::vehicles {

void Install();
void Update();  // once a frame: copies moved to their owners' states, ours told
void Clear();   // the session ended: copies deleted, records forgotten
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnReady();  // our game became playable online: the others announce theirs again (G_RESYNC)
void OnPeerLeave(uint8_t id);
// A person of a leaving player sat in that vehicle: whether it stays (with the vehicle, kept by our game or by the staying
// player's who sits in it); `heir`: ours keeps the leaver's things. Asked by peds::OnPeerLeave right after ours.
bool OccupantKept(void* vehicle, uint8_t leaver, bool heir);
// a person its owner deleted in that vehicle stays in it as ours: the vehicle is no other game's copy here (ours, or
// kept already), or it is one we keep as its owner deletes it (the PC's KeepsWhenDeleted)
bool KeptWhenDeleted(void* vehicle);
extern bool (*hostOnMission)();  // the host's story mission runs (hostmission::Running): no car its owner deleted is kept
extern void (*onResync)(uint8_t from);  // another game started over (G_RESYNC), after its cars and people: the rest of it

// Our player's car: networked (announced) on the first ask; 0 when it cannot be (no session)
uint16_t NetIdOf(void* vehicle);
uint16_t KnownId(void* vehicle);  // its net id when it is networked already (NetIdOf networks it), else 0
// Our traffic car our game would drop while that player is nearer (features/population): its people and itself to its
// game next frame (G_PED_OWNER, G_VEH_HANDOVER, the PC's QueueGiveAway). False: not ours to give.
bool QueueGiveAway(void* vehicle, uint8_t to);
uint8_t OwnerOf(uint16_t netId);  // the game that runs it, 0xFF for none
// The player whose hit (G_DAMAGE) last reached our car, 0xFF none (features/host-rules: HAS_CAR_BEEN_DAMAGED_BY_CHAR)
uint8_t LastHitBy(void* vehicle);
void ForgetHit(void* vehicle);  // CLEAR_CAR_LAST_DAMAGE_ENTITY
void* VehicleOf(uint16_t netId);  // ours or a copy, nullptr when it is not here (yet)
int HandleOf(uint16_t netId);     // its script handle, -1 when it is not here
bool OwnedByUs(uint16_t netId);
std::vector<int> MirrorHandles();  // the script handles of the copies here of other games' vehicles (app/patches: saves)
bool ScriptCar(uint16_t netId);  // a script's car of its game (a mission's): its copy here is no car of anyone's to keep
bool Apart(void* vehicle);  // a copy that is not here for our player's school or mod shop (its driver is hidden too)
void TakeOwnership(uint16_t netId);  // our player took its wheel
void Capture(void* vehicle, proto::WireVehicleState& st);
// A player's state at the wheel of its car (G_PLAYER_DRIVER): the copy follows it
void ApplyDriverState(uint8_t from, uint16_t netId, const proto::WireVehicleState& st);
void Ridden(uint16_t netId);  // another player's state says it rides in it: its copy is made wherever it is
// our story mission's CLEAR_AREA: the other players' empty cars there (60 m at most, out of safe houses' garages) go from
// here, their net ids for their owners (G_VEH_CLEAR)
std::vector<uint16_t> ClearMirrors(const game::CVector& at, float radius);
// Another player's hit on a car of ours, seen by its game (G_DAMAGE TARGET_VEHICLE): applied as this game's damage
void ApplyHit(uint8_t from, uint16_t netId, int weapon, float damage, float x, float y, float z, int piece);

}  // namespace coop::vehicles
