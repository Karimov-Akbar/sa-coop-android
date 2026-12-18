#include "shared/game/Ropes.h"

#include "shared/game/Game.h"

namespace coop::game::ropes {

uint8_t* At(int index) {
    static auto* ropes = (uint8_t*)Addr("_ZN6CRopes6aRopesE");
    return ropes && index >= 0 && index < kCount ? ropes + (size_t)index * 0x340 : nullptr;
}

int WinchOf(void* vehicle) { return vehicle ? (Field<uint8_t>(vehicle, 0x61A) >> 5) & 3 : 0; }

void SetWinch(void* vehicle, int type) {
    static auto initWinch = Fn<void (*)(void*, int)>("_ZN8CVehicle9InitWinchEi");
    if (vehicle && initWinch) initWinch(vehicle, type);
}

void Remove(uint8_t* rope) {
    static auto remove = Fn<void (*)(void*)>("_ZN5CRope6RemoveEv");
    if (rope && remove) remove(rope);
}

void Release(uint8_t* rope) {
    static auto release = Fn<void (*)(void*)>("_ZN5CRope21ReleasePickedUpObjectEv");
    if (rope && release) release(rope);
}

void PickUp(uint8_t* rope, void* thing) {
    static auto pickUp = Fn<void (*)(void*, void*)>("_ZN5CRope12PickUpObjectEP7CEntity");
    if (!rope || !thing || !pickUp) return;
    pickUp(rope, thing);
    Field<uint32_t>(thing, PHYSICAL_FLAGS) |= CARRIED_BY_ROPE;
}

bool MayPickUp(void* v) {
    return v && (Field<uint8_t>(v, 0x56D) & 0x10) && !(Field<uint32_t>(v, PHYSICAL_FLAGS) & SCORCHED) &&
           !(Field<uint8_t>(v, 0x61A) & 0x60);
}

bool CraneWorked() {
    static auto* crane = (const int32_t*)Addr("_ZN6CRopes19PlayerControlsCraneE");
    return crane && *crane != 0;
}

}  // namespace coop::game::ropes
