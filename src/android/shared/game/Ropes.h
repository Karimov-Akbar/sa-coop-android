#pragma once
// The ropes of this build (CRopes::aRopes), read off libGame.so 2.11.311 on 25.11.2026 (CRopes::RegisterRope, FindRope,
// IsCarriedByRope, CRope::Remove, ReleasePickedUpObject, Update): 8 CRope of 0x340 bytes (the PC's 0x328: the id is 64-bit
// here and the pointers 8 bytes). The holder +0x318 (the PC's 0x310), its hook +0x320 (0x314), what it carries +0x328
// (0x318), its length +0x330 (0x31C: 0.01-0.9 of the whole, CRope::Update holds it there), the type +0x339 (0x325: 1-3 a
// vehicle's winch, 4-7 the cranes', 8 a SWAT officer's), the frames before it picks up again +0x33A (0x326). A vehicle's
// winch type: bits 5-6 of the byte 0x61A (CVehicle::InitWinch; the PC's 0x4A8). The cranes' controls are our player's
// while CRopes::PlayerControlsCrane is not 0. Game thread.
#include <cstdint>

namespace coop::game::ropes {

constexpr int kCount = 8;
constexpr int HOLDER = 0x318, HOOK = 0x320, CARRIED = 0x328, LENGTH = 0x330, TYPE = 0x339, PICKUP_WAIT = 0x33A;

uint8_t* At(int index);                  // that rope, null out of range or with no ropes in this build
int WinchOf(void* vehicle);              // its winch's type, 0 for none
void SetWinch(void* vehicle, int type);  // CVehicle::InitWinch, as ATTACH_WINCH_TO_HELI gives one (0: none)
void Remove(uint8_t* rope);              // CRope::Remove: its hook too
void Release(uint8_t* rope);             // CRope::ReleasePickedUpObject: what it carries let go
bool CraneWorked();                      // our player works a crane

// A car on a magnet (REA 13.12: CRope::Update's pick up 0x4B8A24, CRope::PickUpObject): CPhysical's flags +0x64 (the PC's
// +0x40) with bit 31 bCarriedByRope, which the pick up of CRope::Update sets and ReleasePickedUpObject clears, and bit 29
// bRenderScorched (a burnt-out car is never picked up); CVehicle::bWinchCanPickMeUp is bit 4 of the byte 0x56D (the PC's
// 0x42D: WINCH_CAN_PICK_VEHICLE_UP). A winch of its own: 0x60 of the byte 0x61A.
constexpr int PHYSICAL_FLAGS = 0x64;
constexpr uint32_t CARRIED_BY_ROPE = 0x80000000u, SCORCHED = 1u << 29;
void PickUp(uint8_t* rope, void* thing);  // CRope::PickUpObject, marked as CRope::Update's own pick up marks it
bool MayPickUp(void* vehicle);            // as CRope::Update asks: a mission lets it, not burnt out, no winch of its own

}  // namespace coop::game::ropes
