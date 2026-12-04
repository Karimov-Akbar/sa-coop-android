#pragma once
// Our third-person aim on the wire, as a PC player's camera state says its own. The touch controls have no aim button a
// copy could replay (CPad::GetTarget is true only in an aircraft here) and the phone sent no camera: another game saw
// our gun come up only as it fired, level, whatever we aimed at (28.11, by the code).
//
// The PC's game points the gun of a copy that holds its target button at CCamera::Find3rdPersonCamTargetVector (the
// free aim of CTaskSimpleUseGun::AimGun, the camera in MODE_AIMWEAPON): the camera's front, turned by the crosshair's
// place off the middle of the screen, on the line through the camera's source that passes nearest the copy's chest (0.7
// over its place), 20 m on. A source on the chest's own line and a crosshair in the middle (0.5, 0.5) make that line
// the one we aim along. A two-handed gun takes the look pitch instead (CPedIK::PointGunInDirection): down is positive
// there (CWeapon::FireAreaEffect: the shot rises by minus its tangent; the PC's ApplyRemote gives a first-person aim
// minus the front's rise). Checked against the PC's formula in unit\test_aim_wire.cpp.
#include <cmath>

#include "common/api/protocol/PlayerWire.h"

namespace coop::players {

constexpr uint16_t kModeAimWeapon = 53;  // MODE_AIMWEAPON, the same number in both games

// dx, dy, dz: a unit vector from our chest to what we aim at
inline void AimAlong(float dx, float dy, float dz, proto::WireCamera& cam) {
    float flat = std::hypot(dx, dy), rise = std::atan2(dz, flat);
    cam.mode = cam.weaponMode = kModeAimWeapon;
    cam.fov = 70.0f;
    cam.front = {dx, dy, dz};
    cam.sourceOffset = {-dx * 3.0f, -dy * 3.0f, 0.7f - dz * 3.0f};
    cam.up = flat > 1e-4f ? Vec3{-dx / flat * dz, -dy / flat * dz, flat} : Vec3{0.0f, 1.0f, 0.0f};  // square to the front
    cam.alpha = rise;
    cam.beta = std::atan2(-dy, -dx);  // CCam: the front is (-cos beta cos alpha, -sin beta cos alpha, sin alpha)
    cam.lookPitch = -rise;
    cam.useMouse3rd = true;
    cam.chairX = cam.chairY = 0.5f;
}

}  // namespace coop::players
