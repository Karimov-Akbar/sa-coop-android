#pragma once
// The objects of the host's story mission on the phone (the PC's features/mission-objects, the partner's side): the
// bottles of "Nines and AKs", boxes, barriers. The host announces what its mission made (G_OBJ_CREATE), moves it
// (G_OBJ_SYNC) and ends or breaks it (G_OBJ_REMOVE); the phone keeps a frozen copy of each, or takes its own one there
// (one of main.scm's own within 15 m, the same one in the same place). Nothing here damages a copy: our player's hit goes
// to the host (G_OBJ_DAMAGE, as its CObject::ObjectDamage), and a copy breaks when the host's object did. A crate the
// host's mission lets its player carry can be taken up here with the game's own button (the copy liftable, not frozen):
// the host's copy of our player takes up its crate as ours does and its mission counts it (G_OBJ_HOLD hold, put down
// begun, released with where it was put; the host's deny drops ours). In "New Model Army" our RC Goblin over the war
// table carries the copies of barrels and planks on a magnet (the button "Magnet", MAGNET). A wreck on the road is knocked
// away by our own car, and the host's follows ours (OBJ_LOOSE, PUSH). As the host the phone gets
// the others' G_OBJ_HOLD here and passes it on (story-sender owns its objects), and the others' copies' hits on its own
// objects count only by G_OBJ_DAMAGE. Game thread.
#include <cstdint>

#include "common/lib/buffer/Buffer.h"

namespace coop::missionobjects {

// the phone as the host: a partner's G_OBJ_HOLD of our mission's object (story-sender's), the rest of it in the reader
extern void (*ownerHold)(uint8_t from, uint8_t op, uint16_t id, Reader& rest);
extern bool (*ownedHere)(void* object);  // one of our own mission's objects the others have copies of (story-sender)

void Install();
void Update();  // once a frame: a copy made once its model is in memory
void Clear();   // the session ended, or the host's mission did
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerResync(uint8_t id);  // the host's game started over: its old world's objects are gone
int HandleOf(uint16_t id);  // the copy's script handle, -1 when it is not here (yet)
bool IsCopy(void* object);  // one of our copies of the host's mission objects
bool MagnetShown();         // our RC Goblin over the host's war table: the button "Magnet"
void Magnet();              // its press: the nearest barrel or plank taken up, or the one on it dropped

}  // namespace coop::missionobjects
