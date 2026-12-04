#pragma once
// People on vehicles (G_PED_ATTACH, the PC's Missions.cpp HandlePersonOnCar and SendPersonOnCar): a story mission's person
// tied onto a car (ATTACH_CHAR_TO_CAR: Johnny on the hood of "Fender Ketchup", the gunner at the back of the car in
// "Reuniting the Families", the minigun in the helicopter's door of "The Da Nang Thang"), and a player riding a vehicle
// with no seat for it (the PC's features/aboard: on a boat's deck, in a plane's cabin, hidden inside). The copy here goes
// on our copy of that vehicle at the same place with the same gun, or off; without, the copy ran after the car, walked
// into it or stood on its roof (the PC's 30.10). Our story mission's people go out the same way when the phone hosts
// (CPed::AttachPedToEntity and DettachPedFromEntity, called by its commands and by a dive off at its end).
// Game thread.
#include <cstdint>

namespace coop::oncars {

void Install();
void Update();  // once a frame: those waiting for their copies, ours waiting to be networked
void Clear();
extern bool (*missionSending)();  // our story mission or the side job we lead goes to the others (story-sender)
// the host's word on its CJ on a vehicle as its mission's gunner (features/gunner): on, the vehicle's net id (0xFFFF a
// train), the place, the side it faces, its range and gun
extern void (*hostAttached)(bool on, uint16_t car, float x, float y, float z, int side, float range, int weapon);

}  // namespace coop::oncars
