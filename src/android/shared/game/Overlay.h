#pragma once
// Our own world under the host's for the session. The phone plays its own save beside a host, and what the host's world
// shows over it (the territories, the entrances, the gang wars' word, the parts of the map and the swapped buildings of
// its missions) must not stay in this player's own game: the mobile game saves at every pause of the app, into the slot
// it resumes from. A place of ours is kept as it was at its first change; CGenericGameStorage::GenericSave (C_PcSave::
// SaveSlot calls it through the PLT, and every block of the save from it) writes the kept values, and the session's end
// puts them back. A restart (CGame::ShutDownForRestart, InitialiseWhenRestarting: a save loaded, a new game) makes what
// is there our own again: the kept values are forgotten, and Restarts() tells the features to show the host's over it
// again. Game thread.
#include <cstddef>
#include <cstdint>

namespace coop::game::overlay {

bool Install();
void Keep(void* at, size_t n);                      // before another game's value goes there; once per place
void KeepAs(void* at, const void* own, size_t n);   // ours is not what is there now (it was before a command changed it)
bool Kept(const void* at);
const uint8_t* Own(const void* at);                 // the kept value, null when not kept
void PutBack(void* at);                             // one place ours again
void Drop(const void* at);                          // forgotten as it is (its owner put ours back its own way)
void PutBackAll();                                  // the session's end
uint32_t Restarts();
// The world goes (CGame::ShutDownForRestart, before the game takes its things away): the app's parts forget what they kept
// of it (their pointers and handles are the next world's things'), as the PC's OnGameShutdown
extern void (*onWorldGone)();
// A co-op save (the user's choice of 25.11, "as on the PC": the PC's partner saves the host's world it plays): a partner's
// save while the host's story lies on ours holds the host's world, not ours: the kept places are written as they are now,
// and the save is named by the host's last mission (CStats::LastMissionPassedName for the save alone: the game names a slot
// by it). The app: features/host-world.
extern bool (*coopSave)();
extern const char* (*coopName)();  // the host's mission's GXT key, null or empty: our own

}  // namespace coop::game::overlay
