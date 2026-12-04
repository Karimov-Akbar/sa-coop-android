#pragma once
// G_PLAYER_ONFOOT on the wire, without the game's types: the phone's client writes and reads it with this. The PC's
// client has the same bytes in src/client/entities/player/PlayerState.cpp (its structs hold the game's own vectors);
// a change of one is a change of both and of kProtocolVersion.
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "common/lib/buffer/Buffer.h"

namespace coop::proto {

struct WirePad {
    int8_t lx = 0, ly = 0, rx = 0, ry = 0;
    uint16_t buttons = 0;
    enum : uint16_t {
        B_SQUARE = 1 << 0, B_CROSS = 1 << 1, B_CIRCLE = 1 << 2, B_TRIANGLE = 1 << 3, B_RS1 = 1 << 4, B_LS2 = 1 << 6,
        B_RS2 = 1 << 7, B_SHOCKL = 1 << 8, B_WALK = 1 << 14  // the PC's PadState bits (look left, right: L2, R2)
    };

    void Write(Writer& w) const {
        w.I8(lx), w.I8(ly), w.I8(rx), w.I8(ry);
        w.U16(buttons);
    }
    void Read(Reader& r) {
        lx = r.I8(), ly = r.I8(), rx = r.I8(), ry = r.I8();
        buttons = r.U16();
    }
};

struct WireCamera {
    uint16_t mode = 4;  // MODE_FOLLOWPED
    uint16_t weaponMode = 0;
    float fov = 70.0f;
    Vec3 front{0, 1, 0}, sourceOffset{0, -3, 1}, up{0, 0, 1};
    float orientation = 0, alpha = 0, beta = 0, lookPitch = 0;
    bool useMouse3rd = true, lookLeft = false, lookRight = false, driveByOff = false;
    float chairX = 0.53f, chairY = 0.4f;

    void Write(Writer& w) const {
        w.U16(mode);
        w.U16(weaponMode);
        w.U8((uint8_t)std::clamp(fov, 0.0f, 255.0f));
        w.VecQ(front, 1.0f);
        w.VecQ(sourceOffset, 64.0f);
        w.VecQ(up, 1.0f);
        w.Angle(orientation);
        w.Angle(alpha);
        w.Angle(beta);
        w.I16(Writer::Quant(lookPitch, 3.2f));
        w.U8((useMouse3rd ? 1 : 0) | (lookLeft ? 2 : 0) | (lookRight ? 4 : 0) | (driveByOff ? 8 : 0));
        w.Unit8(chairX);
        w.Unit8(chairY);
    }
    void Read(Reader& r) {
        mode = r.U16();
        weaponMode = r.U16();
        fov = (float)r.U8();
        front = r.VecQ(1.0f);
        sourceOffset = r.VecQ(64.0f);
        up = r.VecQ(1.0f);
        orientation = r.Angle(), alpha = r.Angle(), beta = r.Angle();
        lookPitch = r.I16() / 32767.0f * 3.2f;
        uint8_t bits = r.U8();
        useMouse3rd = bits & 1, lookLeft = bits & 2, lookRight = bits & 4, driveByOff = bits & 8;
        chairX = r.Unit8();
        chairY = r.Unit8();
    }
};

struct WireOnFoot {
    uint32_t time = 0;
    Vec3 pos, vel;  // vel in m/s
    float rotation = 0, aimRotation = 0;
    uint8_t health = 100, armour = 0, weapon = 0;
    uint16_t ammo = 0;
    uint8_t flags = 0, flags2 = 0;
    int8_t area = 0;
    uint8_t moveState = 0, wanted = 0;
    WirePad pad;
    WireCamera cam;
    // F_TASK_WALK: no pad walks it, the receiver makes the stick from the speed and the heading
    enum : uint8_t { F_DUCKING = 1, F_IN_AIR = 2, F_DEAD = 4, F_SWIMMING = 8, F_JETPACK = 16, F_IN_TRAIN = 32, F_PHONE = 64, F_TASK_WALK = 128 };

    void Write(Writer& w) const {
        w.U32(time);
        w.Vec(pos);
        w.VecQ(vel, 40.0f);
        w.Angle(rotation);
        w.Angle(aimRotation);
        w.U8(health);
        w.U8(armour);
        w.U8(weapon);
        w.U16(ammo);
        w.U8(flags);
        w.U8(flags2);
        w.I8(area);
        w.U8(moveState);
        w.U8(wanted);
        pad.Write(w);
        cam.Write(w);
    }
    bool Read(Reader& r) {
        time = r.U32();
        pos = r.Vec();
        vel = r.VecQ(40.0f);
        rotation = r.Angle();
        aimRotation = r.Angle();
        health = r.U8(), armour = r.U8(), weapon = r.U8();
        ammo = r.U16();
        flags = r.U8(), flags2 = r.U8();
        area = r.I8();
        moveState = r.U8(), wanted = r.U8();
        pad.Read(r);
        cam.Read(r);
        return r.Ok();
    }
};

// The tail of G_PLAYER_DRIVER and G_PLAYER_PASSENGER after the car's part (WriteCommon/ReadCommon of the PC's Players.cpp)
struct WireCommon {
    WirePad pad;
    WireCamera cam;
    uint8_t health = 100, armour = 0, weapon = 0;
    uint16_t ammo = 0;
    int8_t area = 0;
    uint8_t wanted = 0;

    void Write(Writer& w) const {
        pad.Write(w);
        cam.Write(w);
        w.U8(health);
        w.U8(armour);
        w.U8(weapon);
        w.U16(ammo);
        w.I8(area);
        w.U8(wanted);
    }
    void Read(Reader& r) {
        pad.Read(r);
        cam.Read(r);
        health = r.U8(), armour = r.U8(), weapon = r.U8();
        ammo = r.U16();
        area = r.I8();
        wanted = r.U8();
    }
};

}  // namespace coop::proto
