#pragma once
// The road route on the radar while driving (the PC's features/waypoint/Gps.cpp): red to our own map target, or to the
// other players' waypoint set last when we have none (in the colour its player chose for its mark), else yellow to the
// mission's destination. The game's car path finder (CPathFind::DoPathSearch) finds it about once a second; the route
// goes onto the HUD radar right after its map (CRadar::DrawMap), under the blips. [game] gps = 0 in coop.ini turns it off.
// Game thread.

namespace coop::gps {

void Install();
void Update();  // once a frame

void OnWorldGone();  // the world goes: the route with it

}  // namespace coop::gps
