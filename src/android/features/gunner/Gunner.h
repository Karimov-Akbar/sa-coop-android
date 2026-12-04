#pragma once
// The second gunner (the PC's Missions.cpp, the partner's side). The host's mission puts its CJ on its vehicle with a gun
// (ATTACH_CHAR_TO_CAR: the minigun in the door of the helicopter of "The Da Nang Thang", the AK at the back of Sweet's
// car in "Reuniting the Families"), or on the train of "Catalyst" with none, and the partner had nothing to do there. Our
// CJ goes on our copy of that vehicle too, on its other side with the same gun (the sides 1 and 3 swapped, one in the
// middle 0.7 m to the right, a second partner 0.8 m beside the first), on the carriage nearest the host's copy for a
// train (trains are each game's own). The host's game puts our copy there (G_PED_ATTACH). "Reuniting the Families" for
// three or four: the first partner drives the partners' car behind Sweet's (made on Sweet's way where its copy drove
// lately, brought back when it falls behind), the others go on it (the PC's GunCar, both ways). The button "Get off"
// by the SA:COOP button takes our CJ off for the rest of that part, back where he
// stood; on the train the button "Throw" held powers the box up, its release throws it from our camera (G_PLAYER_AIM
// AIM_THROW: the host's mission makes it). The vehicle's gun goes with the attachment, our own of its slot comes back.
// Game thread.
#include <cstdint>

namespace coop::gunner {

void Install();
void Update();  // once a frame
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
// the host's word on its CJ (G_PED_ATTACH of the host's player, not riding a vehicle with no seat): features/on-cars
void OnHostAttached(bool on, uint16_t car, float x, float y, float z, int side, float range, int weapon);
bool OffShown();    // our CJ is on: the button "Get off"
void Off();         // ... tapped
bool ThrowShown();  // on the train with no gun: the button "Throw"
void ThrowHeld(bool down);  // each frame while it shows: its finger down or not
extern bool (*hostOnMission)();  // the host's story mission runs (hostmission::Running)
extern const char* (*hostMission)();  // its script's name (the PC's), empty for none
// the partners' car of "Reuniting the Families" for three or four (ours, or the first partner's copy): the host's move
// takes everybody out of it to the host on foot (host-scenes), as the PC's IsGunCar
bool IsPartnersCar(void* vehicle);

}  // namespace coop::gunner
