#pragma once
// A vehicle's orientation as on the wire: the PC's Quat (src/client/entities/vehicle/VehicleState.cpp there), on the
// game's matrix of the phone (CMatrix: right 0x00, forward 0x10, up 0x20, pos 0x30, as the PC's).
#include <cmath>

#include "common/api/protocol/VehicleWire.h"
#include "shared/game/Game.h"

namespace coop::vehicles {

using proto::WireQuat;

struct Axes {
    game::CVector right, forward, up;
};

inline WireQuat FromAxes(const Axes& m) {
    float m00 = m.right.x, m01 = m.forward.x, m02 = m.up.x;
    float m10 = m.right.y, m11 = m.forward.y, m12 = m.up.y;
    float m20 = m.right.z, m21 = m.forward.z, m22 = m.up.z;
    WireQuat q;
    float tr = m00 + m11 + m22;
    if (tr > 0) {
        float s = std::sqrt(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s, q.x = (m21 - m12) / s, q.y = (m02 - m20) / s, q.z = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / s, q.x = 0.25f * s, q.y = (m01 + m10) / s, q.z = (m02 + m20) / s;
    } else if (m11 > m22) {
        float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / s, q.x = (m01 + m10) / s, q.y = 0.25f * s, q.z = (m12 + m21) / s;
    } else {
        float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m10 - m01) / s, q.x = (m02 + m20) / s, q.y = (m12 + m21) / s, q.z = 0.25f * s;
    }
    float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n > 1e-6f) q.x /= n, q.y /= n, q.z /= n, q.w /= n;
    return q;
}

inline Axes ToAxes(const WireQuat& q) {
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z, xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    return {{1 - 2 * (yy + zz), 2 * (xy + wz), 2 * (xz - wy)},
            {2 * (xy - wz), 1 - 2 * (xx + zz), 2 * (yz + wx)},
            {2 * (xz + wy), 2 * (yz - wx), 1 - 2 * (xx + yy)}};
}

inline WireQuat Slerp(const WireQuat& a, WireQuat b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) d = -d, b.x = -b.x, b.y = -b.y, b.z = -b.z, b.w = -b.w;
    float wa = 1 - t, wb = t;
    if (d <= 0.9995f) {
        float th = std::acos(d), s = std::sin(th);
        wa = std::sin((1 - t) * th) / s, wb = std::sin(t * th) / s;
    }
    WireQuat r{a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
    float n = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
    r.x /= n, r.y /= n, r.z /= n, r.w /= n;
    return r;
}

// q turned on for t seconds by the world's angular velocity w (rad/s): a spin goes on from a state as the position does
inline WireQuat Turned(const WireQuat& q, const Vec3& w, float t) {
    float rate = std::sqrt(w.x * w.x + w.y * w.y + w.z * w.z), a = rate * t;
    if (a < 1e-4f) return q;
    float s = std::sin(a * 0.5f) / rate, c = std::cos(a * 0.5f);
    WireQuat d{w.x * s, w.y * s, w.z * s, c};
    return {d.w * q.x + d.x * q.w + d.y * q.z - d.z * q.y, d.w * q.y - d.x * q.z + d.y * q.w + d.z * q.x,
            d.w * q.z + d.x * q.y - d.y * q.x + d.z * q.w, d.w * q.w - d.x * q.x - d.y * q.y - d.z * q.z};
}

}  // namespace coop::vehicles
