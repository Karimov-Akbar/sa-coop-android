#pragma once
// The host's story mission's commands that reach the phone's own things (the PC's Missions.cpp and Vehicles.cpp, the
// partner's side):
//  * G_VEH_SCRIPT: it moves, turns, freezes or hitches a car our player drives (SET_CAR_COORDINATES, SET_CAR_HEADING,
//    FREEZE_CAR_POSITION, ATTACH_CAR_TO_CAR): here the car is ours, and the host's copy of it is moved by our state;
//  * G_VEH_CLEAR: its CLEAR_AREA took our empty cars there (a car left at the pizza place of "Ryder" wrecked the one the
//    mission puts there);
//  * G_CAR_DOOR: its door commands on a car of its mission (the van's back doors of "Home Invasion"), on the copy here,
//    and again on a copy made in the next 10 s;
//  * G_PED_NO_COLLIDE: a person it lets through the closest object of a model (the colonel lies in his bed);
//  * G_MISSION_IFP: the animation files it keeps, kept here too (its scenes' gestures play on the copies);
//  * G_MISSION_HINT: a help meant for our own doing (the crate's load at the van, the charge of "Dam and Blast"): while it
//    is up (20 s) the button "Action" by the SA:COOP button sends the host our enter key (G_PLAYER_AIM AIM_ENTER), which
//    the host's line of that place waits for: the phone's touch controls have no key of their own for it. It shows too
//    at a place of the host's mission whose line waits for that key with no help ("Amphibious Assault"'s bug);
//  * G_MISSION_ENV, G_MISSION_FX: the SAM sites, the darkness, the fire's harm and the siren it changed, its effects;
//    put back and killed at its end;
//  * G_MISSION_ENV ENV_ROPE, on a mission or not: the host's ropes (a crane's, a helicopter's winch) and their length:
//    its helicopter's copy gets the same winch, and the ropes of the copy or of a crane's part we follow hold the host's
//    length and pick nothing up here.
// Game thread.
#include <cstdint>
#include <functional>
#include <string>

namespace coop::hostcommands {

void Install();
void Update();  // once a frame: what waits for its copy
void Clear();   // its mission or the session ended: the animation files let go, the world as it was
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void ClearRopes();  // the session ended: the host's ropes forgotten (G_MISSION_ENV ENV_ROPE)
extern int (*objectHandleOf)(uint16_t netId);  // the copy of the host's mission object (missionobjects::HandleOf)
extern std::function<std::string()> hostMission;  // the host's story mission's name (the PC's), empty for none
bool ActionShown();  // a help of the host's mission for our doing is up: the button "Action" shows
void Act();          // that button tapped

}  // namespace coop::hostcommands
