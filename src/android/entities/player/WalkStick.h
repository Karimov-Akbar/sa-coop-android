#pragma once
// The camera orientation our on-foot state carries (WireCamera::orientation), by which the PC makes our copy's stick.
// The touch controls fill no pad state: our state goes with F_TASK_WALK, and the PC's ApplyRemote puts the copy's stick
// at the angle of our heading plus this orientation, as hard as we move. Where its game steers by the camera (a walk, a
// crouch, a swim: the stick's angle less TheCamera.m_fOrientation) the orientation comes off again and the copy heads
// as we do whatever it is. Where its game reads the stick on the copy's own axes (a two-handed gun fired on the move:
// CTaskSimplePlayerOnFoot::PlayerControlZeldaWeapon into CTaskSimpleUseGun::ControlGunMove, x to its right and -y
// ahead; a jetpack) the angle is all there is: with the 0 sent before it was our compass heading, and the copy stepped
// ahead only when we faced north, back when south, sideways when east or west, sliding after us (28.11, by the code).
// The angle left for those is our velocity's from our heading, clockwise: ahead where we go as we face, to a side when
// we strafe round a target.
#include <cmath>

namespace coop::players {

// heading: CPed::m_fCurrentRotation (0 north, anticlockwise); vx, vy: our speed in m/s
inline float StickOrientation(float heading, float vx, float vy) {
    float along = -std::sin(heading) * vx + std::cos(heading) * vy, aside = std::cos(heading) * vx + std::sin(heading) * vy;
    return -(heading + (std::hypot(along, aside) > 0.3f ? std::atan2(aside, along) : 0.0f));  // 0.3: no stick under it there
}

}  // namespace coop::players
