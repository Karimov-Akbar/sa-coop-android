#pragma once
// The host's story mission's radar blips on the phone (G_BLIP of the PC's Missions.cpp): on the copies of its people,
// cars, objects and players, or at a place, with the host's look written into the trace as the PC does (game::radar has
// the mobile layout), drawn at the street door of an interior's entrance. And the host's story start points (G_CONTACTS):
// our own story's are hidden for the session and come back after it. What is made here goes into no save of the phone's
// own game. Game thread.
#include <cstdint>

namespace coop::missionblips {

void Install();
void Update();  // once a frame: a blip on a person or car not here yet moves onto its copy once it is made
void Clear();   // the session ended, or the host's mission did
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void ClearContacts();  // the session ended: the host's start points go from our radar, our own come back
extern int (*objectHandle)(uint16_t netId);  // the host's mission object's copy here, -1: none (yet)
extern bool (*hostMissionRunning)();         // the host's story mission runs: its start points are not shown meanwhile

}  // namespace coop::missionblips
