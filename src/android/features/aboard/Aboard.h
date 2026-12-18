#pragma once
// A ride on a plane, a helicopter or a boat with no seat for our player (the PC's features/aboard): another player drives
// it and none of its seats is free. The button "Aboard" by SA:COOP's puts our CJ on it as a mission puts its gunner
// (ATTACH_CHAR_TO_CAR): on a boat on a seat of its model (the PC's kBoats) with his gun in hand, in an aircraft the first
// in sight beside the pilot where the model has that seat, the others hidden behind the front seats. The others put his
// copy there (G_PED_ATTACH with the aboard flags, features/on-cars). "Get off" takes him off: beside an aircraft, with a
// parachute up in the air, or where he sits on the boat. "View": from behind the vehicle, or the cabin's or his gun's.
// Standing on a car's bed or roof (the PC's #183), "Aboard" ties him on it where he stands.
// Game thread.
#include <cstdint>

namespace coop::aboard {

void Install();
void Update();  // once a frame, after the game's frame
void Clear();   // the session ended: off it (the other games' vehicles go with it)
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerResync();  // a game that started anew hears where we ride
bool BoardShown();    // an aircraft or a boat another player drives near, no seat free on it: the button "Aboard"
void Board();
bool OffShown();      // aboard: the button "Get off"
void Off();
bool ViewShown();     // aboard: the button "View"
void ToggleView();
bool GunShown();      // on a boat or in a pickup's bed: the manual drive-by's button (features/driveby) is there too
void ToggleGun();     // it: the gun's view with a gun in hand, and back
// Android's UI thread: a finger on the right part of the screen turns the look in the cabin view; never takes the touch
bool Touch(int type, int id, float x, float y);
// The host's mission moves its partners (host-scenes, CS_FOLLOW): aboard with another player at the wheel the vehicle
// brings us out in the street (true: no move of ours); else off it where we are, and the move takes us. To a start point
// (the host's "start now") and into an interior off it in any case.
bool MovedByHost(bool indoors, bool toStart);
// The host's aircraft (or boat) where its mission put the host, with no seat for us (host-scenes: "Freefall"'s Shamal
// in the air): our CJ aboard it whatever the controls, as the PC's Board(only). False: not taken (not another player's
// aircraft or boat within 150 m, or ours is busy).
bool BoardHostAircraft(void* vehicle);

}  // namespace coop::aboard
