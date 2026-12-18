#pragma once
// The vehicles' messages without the game's types, for the phone's client: G_VEH_CREATE's spawn, the state of G_VEH_SYNC
// and G_PLAYER_DRIVER. The PC's client has the same bytes in src/client/entities/vehicle/VehicleState.cpp; a change of
// one is a change of both and of kProtocolVersion.
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "common/lib/buffer/Buffer.h"

namespace coop::proto {

// the vehicle's axes in the world as a quaternion, 4 x int16 on the wire
struct WireQuat {
    float x = 0, y = 0, z = 0, w = 1;

    void Write(Writer& out) const {
        out.I16(Writer::Quant(x, 1.0f));
        out.I16(Writer::Quant(y, 1.0f));
        out.I16(Writer::Quant(z, 1.0f));
        out.I16(Writer::Quant(w, 1.0f));
    }
    void Read(Reader& r) {
        x = r.I16() / 32767.0f, y = r.I16() / 32767.0f, z = r.I16() / 32767.0f, w = r.I16() / 32767.0f;
        float n = std::sqrt(x * x + y * y + z * z + w * w);
        if (n < 1e-4f) {
            x = y = z = 0, w = 1;
        } else {
            x /= n, y /= n, z /= n, w /= n;
        }
    }
};

struct WireVehicleState {
    uint32_t time = 0;
    Vec3 pos;
    WireQuat rot;
    Vec3 vel;   // m/s
    Vec3 turn;  // rad/s
    float steer = 0, gas = 0, brake = 0, health = 1000;
    uint8_t flags = 0;
    enum : uint8_t { F_ENGINE = 1, F_LIGHTS = 2, F_SIREN = 4, F_HORN = 8, F_HANDBRAKE = 16, F_WRECKED = 32, F_SPRINT = 64, F_NO_COLLISION = 128 };
    uint8_t extras = 0;  // X_*: which of the parts below this vehicle has
    // X_NITRO: its nitro burns now (the PC's, 09.12). A flag with nothing after it: a reader that does not know it reads
    // the rest as before
    enum : uint8_t { X_MISC = 1, X_GEAR = 2, X_TURRET = 4, X_LIGHT = 8, X_TOW = 16, X_BIKE = 32, X_NITRO = 64 };
    uint16_t misc = 0;
    float gear = 0, turretYaw = 0, turretPitch = 0;
    Vec3 lightTarget;
    float lightPower = 0;
    uint16_t tower = 0;
    float lean = 0, leanFwd = 0;

    void Write(Writer& w) const {
        w.U32(time);
        w.Vec(pos);
        rot.Write(w);
        w.VecQ(vel, 150.0f);
        w.VecQ(turn, 30.0f);
        w.I8((int8_t)std::clamp(steer * 127.0f, -127.0f, 127.0f));
        w.SUnit8(gas);
        w.Unit8(brake);
        w.U16((uint16_t)std::clamp(health, 0.0f, 65535.0f));
        w.U8(flags);
        w.U8(extras);
        if (extras & X_MISC) w.U16(misc);
        if (extras & X_GEAR) w.I16(Writer::Quant(gear, 1.0f));
        if (extras & X_TURRET) {
            w.I16(Writer::Quant(turretYaw, 3.2f));
            w.I16(Writer::Quant(turretPitch, 3.2f));
        }
        if (extras & X_LIGHT) {
            w.Vec(lightTarget);
            w.Unit8(lightPower);
        }
        if (extras & X_TOW) w.U16(tower);
        if (extras & X_BIKE) {
            w.I16(Writer::Quant(lean, 3.2f));
            w.I16(Writer::Quant(leanFwd, 3.2f));
        }
    }
    bool Read(Reader& r) {
        time = r.U32();
        pos = r.Vec();
        rot.Read(r);
        vel = r.VecQ(150.0f);
        turn = r.VecQ(30.0f);
        steer = r.I8() / 127.0f;
        gas = r.SUnit8();
        brake = r.Unit8();
        health = (float)r.U16();
        flags = r.U8();
        extras = r.U8();
        if (extras & X_MISC) misc = r.U16();
        if (extras & X_GEAR) gear = r.I16() / 32767.0f;
        if (extras & X_TURRET) {
            turretYaw = r.I16() / 32767.0f * 3.2f;
            turretPitch = r.I16() / 32767.0f * 3.2f;
        }
        if (extras & X_LIGHT) {
            lightTarget = r.Vec();
            lightPower = r.Unit8();
        }
        if (extras & X_TOW) tower = r.U16();
        if (extras & X_BIKE) {
            lean = r.I16() / 32767.0f * 3.2f;
            leanFwd = r.I16() / 32767.0f * 3.2f;
        }
        return r.Ok();
    }
};

struct WireVehicleSpawn {
    uint16_t netId = 0, model = 0;
    uint8_t owner = 0;
    Vec3 pos;
    WireQuat rot;
    uint8_t colors[4] = {};
    float health = 1000;
    int8_t area = 0;
    uint8_t lockState = 0;
    bool script = false;  // a script's car in its owner's game (a mission's): never an ordinary car elsewhere
    bool owned = true;    // CVehicle::bHasBeenOwnedByPlayer: taking it is no theft
    int8_t extras[2] = {-1, -1};

    void Write(Writer& w) const {
        w.U16(netId);
        w.U16(model);
        w.U8(owner);
        w.Vec(pos);
        rot.Write(w);
        w.Raw(colors, 4);
        w.U16((uint16_t)std::clamp(health, 0.0f, 65535.0f));
        w.I8(area);
        w.U8(lockState);
        w.U8(script);
        w.U8(owned);
        w.I8(extras[0]);
        w.I8(extras[1]);
    }
    bool Read(Reader& r) {
        netId = r.U16();
        model = r.U16();
        owner = r.U8();
        pos = r.Vec();
        rot.Read(r);
        r.Raw(colors, 4);
        health = (float)r.U16();
        area = r.I8();
        lockState = r.U8();
        script = r.U8() != 0;
        owned = r.U8() != 0;
        extras[0] = r.I8();
        extras[1] = r.I8();
        return r.Ok();
    }
};

}  // namespace coop::proto
