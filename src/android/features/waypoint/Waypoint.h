#pragma once
// The players' map waypoints (the PC's features/waypoint, G_WAYPOINT): the others' on the phone's radar and map, drawn
// with the waypoint's sprite after the game's blips (CRadar::DrawBlips), never added as script blips, so no save keeps
// them; ours to the others twice a second when it changes. Game thread.
#include <cstdint>

namespace coop::waypoint {

void Install();
void Update();  // once a frame
void Clear();   // the session ended
void OnPeerJoin();
void OnPeerLeave(uint8_t id);
// the other players' waypoint set last and whose it is (the GPS route goes to it when we have none); false: none
bool Latest(float& x, float& y, uint8_t& who);

}  // namespace coop::waypoint
