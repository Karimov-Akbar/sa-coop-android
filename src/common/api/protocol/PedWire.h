#pragma once
// The people's messages without the game's types, for the phone's client: the state of G_PED_CREATE and G_PED_SYNC. The
// PC's client has the same bytes in src/client/entities/ped/Peds.cpp (WriteState, ReadState); a change of one is a
// change of both and of kProtocolVersion.
#include <cstdint>

#include "common/lib/buffer/Buffer.h"

namespace coop::proto {

struct WirePedState {
    uint32_t time = 0;
    Vec3 pos, vel;  // vel in m/s
    float heading = 0;
    uint8_t moveState = 1, health = 100, armour = 0, weapon = 0, flags = 0;
    uint16_t vehNetId = 0;
    int8_t seat = -1, area = 0;
    Vec3 aim;  // F_AIMING: its gun's target relative to pos
    uint8_t aimKind = 0;
    uint16_t aimId = 0;
    uint32_t animBlockKey = 0, animKey = 0;  // an action animation by its block's and name's keys, 0: none
    uint16_t animFlags = 0;
    float animTime = 0;
    uint8_t walkGroup = 0xFF, extra = 0;
    enum : uint8_t { F_DEAD = 1, F_DUCKING = 2, F_IN_VEHICLE = 4, F_AIMING = 8, F_FIRING = 16, F_ENTERING = 32, F_LEAVING = 64, F_NO_DRAG = 128 };
    enum : uint8_t { X_WAVE = 1 };

    void Write(Writer& w) const {
        w.U32(time);
        w.Vec(pos);
        w.VecQ(vel, 30.0f);
        w.Angle(heading);
        w.U8(moveState);
        w.U8(health);
        w.U8(armour);
        w.U8(weapon);
        w.U8(flags);
        w.U16(vehNetId);
        w.I8(seat);
        w.I8(area);
        if (flags & F_AIMING) {
            w.VecQ(aim, 200.0f);
            w.U8(aimKind);
            if (aimKind) w.U16(aimId);
        }
        w.U32(animBlockKey);
        if (animBlockKey) {
            w.U32(animKey);
            w.U16(animFlags);
            w.F32(animTime);
        }
        w.U8(walkGroup);
        w.U8(extra);
    }
    bool Read(Reader& r) {
        time = r.U32();
        pos = r.Vec();
        vel = r.VecQ(30.0f);
        heading = r.Angle();
        moveState = r.U8(), health = r.U8(), armour = r.U8(), weapon = r.U8(), flags = r.U8();
        vehNetId = r.U16();
        seat = r.I8(), area = r.I8();
        if (flags & F_AIMING) {
            aim = r.VecQ(200.0f);
            aimKind = r.U8();
            if (aimKind) aimId = r.U16();
        }
        animBlockKey = r.U32();
        if (animBlockKey) {
            animKey = r.U32();
            animFlags = r.U16();
            animTime = r.F32();
        }
        walkGroup = r.U8(), extra = r.U8();
        return r.Ok();
    }
};

}  // namespace coop::proto
