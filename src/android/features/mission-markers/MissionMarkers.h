#pragma once
// The host's story mission's markers on the phone (the PC's Missions.cpp): the places its script highlights (LOCATE_*
// with the marker on, DRAW_SPHERE, DRAW_CORONA: G_MARKER, drawn again every frame while their list is fresh) and its
// race checkpoints and script spheres (G_CHECKPOINTS, placed once). Game thread.

#include <vector>

namespace coop::missionmarkers {

void Install();
void Update();  // once a frame, after the game's frame: placed for the next one (before its C3dMarkers::Update)
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
// the places of the checkpoints placed now (the rings of a joined courier's job): x y z each
std::vector<float> Checkpoints();

}  // namespace coop::missionmarkers
