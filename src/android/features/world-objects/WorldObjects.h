#pragma once
// Objects of the map in both games (G_WORLD_OBJ, the PC's WorldObjects.cpp, the same message): lamp posts, signs, fences,
// bins, hydrants, trees, boxes, windows. Each game makes them from the same map data, so an object is known by its model
// and the place its map entry (CDummyObject) holds. What a player does to one, the other game repeats: it breaks
// (CObject::ObjectDamage: smashed, in pieces, its damaged model), its window cracks or shatters, or it is knocked loose
// and moves. The game where it moves sends its pose until it lies still, and the other game's copy follows. A game that
// meets such an object later (streamed in again) gets it as it was left, for 5 minutes; then the map puts it back.
// Game thread.
#include <cstdint>

namespace coop::worldobjects {

void Install();
void Update();                // once a frame: our objects looked at every 100 ms
void OnPeerResync(uint8_t id);  // its world is new (G_RESYNC): what both games know goes again
void Clear();
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched

}  // namespace coop::worldobjects
