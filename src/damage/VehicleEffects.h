#pragma once

#include "Dent.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace damage {

constexpr float Radians = 3.14159265f / 180.0f;
using Rotation = std::array<float, 9>;
using Matrix = std::array<float, 16>;

inline Rotation Rotate(Vec3 axis, float radians) {
    const float c = std::cos(radians), s = std::sin(radians), t = 1 - c;
    const auto [x, y, z] = axis;
    return {c+x*x*t, x*y*t+z*s, x*z*t-y*s,
            x*y*t-z*s, c+y*y*t, y*z*t+x*s,
            x*z*t+y*s, y*z*t-x*s, c+z*z*t};
}

inline Vec3 Transform(Vec3 point, const Rotation& rotation) {
    return {point.x * rotation[0] + point.y * rotation[3] + point.z * rotation[6],
        point.x * rotation[1] + point.y * rotation[4] + point.z * rotation[7],
        point.x * rotation[2] + point.y * rotation[5] + point.z * rotation[8]};
}

inline Rotation Basis(const float* matrix) {
    return {matrix[0], matrix[1], matrix[2], matrix[4], matrix[5], matrix[6], matrix[8], matrix[9], matrix[10]};
}

inline Rotation Transpose(const Rotation& a) {
    return {a[0],a[3],a[6],a[1],a[4],a[7],a[2],a[5],a[8]};
}

inline Rotation Compose(const Rotation& a, const Rotation& b) {
    Rotation out{};
    for (size_t row = 0; row < 3; ++row)
        for (size_t col = 0; col < 3; ++col)
            for (size_t k = 0; k < 3; ++k)
                out[row * 3 + col] += a[row * 3 + k] * b[k * 3 + col];
    return out;
}

inline Rotation Orthonormalize(const Rotation& rotation) {
    const Vec3 x = Normalize({rotation[0], rotation[1], rotation[2]});
    const Vec3 initialY{rotation[3], rotation[4], rotation[5]};
    const Vec3 y = Normalize(initialY - x * Dot(initialY, x));
    const Vec3 z = Cross(x, y);
    return {x.x,x.y,x.z,y.x,y.y,y.z,z.x,z.y,z.z};
}

inline void SetBasis(float* matrix, const Rotation& basis) {
    for (size_t row = 0; row < 3; ++row)
        std::copy_n(basis.data() + 3 * row, 3, matrix + 4 * row);
}

inline float WheelHit(float previous, Vec3 wheel, const Dent& dent) {
    constexpr float reach = 1.1f;
    const Vec3 offset = wheel - dent.point;
    const float distance = std::hypot(offset.x, offset.y);
    return (std::min)(1.0f, previous + dent.depth * 6.0f * (std::max)(0.0f, 1.0f - distance / reach));
}

inline constexpr float WheelCamberDegrees = 15.0f;
inline constexpr float WheelToeDegrees = 8.0f;

inline void BendWheel(float* matrix, const float* body, float damage, float side, bool spins) {
    const float angle = damage * Radians;
    auto orientation = Basis(matrix);
    if (spins) orientation = Compose(Rotate({1,0,0}, 4.0f * angle), orientation);
    const auto camber = Rotate({1,0,0}, side * WheelCamberDegrees * angle);
    const auto toe = Rotate({0,0,1}, side * WheelToeDegrees * angle);
    const auto base = Basis(body);
    const auto inWorld = Compose(Transpose(base), Compose(Compose(camber, toe), base));
    SetBasis(matrix, Compose(orientation, inWorld));
}

enum class JointKind { Droop, Lid, Door };
enum class Push { Any, Frontal, Rear, FromLeft, FromRight };

struct JointSpec {
    JointKind kind;
    Push push;
    int side;
    float limitDeg;
    float wind;
    float fallScale;
    bool mirror = false;
    bool spoiler = false;
};

struct Joint {
    std::array<float, 2> wear{};
    Vec3 hinge{};
    Vec3 axis{};
    float lever = 0;
    float maxAngle = 0;
    float angle = 0;
    float rate = 0;
    bool loose = false;
    bool detached = false;
};

inline bool PushCounts(Push push, Vec3 direction) {
    switch (push) {
    case Push::Frontal: return direction.x < -0.3f;
    case Push::Rear: return direction.x > 0.3f;
    case Push::FromLeft: return direction.y < -0.3f;
    case Push::FromRight: return direction.y > 0.3f;
    default: return true;
    }
}

inline float DistanceToBox(Vec3 at, Vec3 lo, Vec3 hi) {
    return Length(at - Vec3{std::clamp(at.x,lo.x,hi.x), std::clamp(at.y,lo.y,hi.y),
        std::clamp(at.z,lo.z,hi.z)});
}

inline void Loosen(Joint& joint, const JointSpec& spec, Vec3 lo, Vec3 hi, bool hitRight) {
    const Vec3 center = (lo + hi) * 0.5f;
    joint.loose = true;
    joint.maxAngle = spec.limitDeg * Radians;
    switch (spec.kind) {
    case JointKind::Droop: {
        const bool freeLeft = spec.side ? spec.side > 0 : !hitRight;
        joint.hinge = {center.x, freeLeft ? lo.y : hi.y, spec.mirror || spec.spoiler ? lo.z : hi.z};
        joint.axis = {freeLeft ? -1.0f : 1.0f, 0, 0};
        joint.lever = hi.y - lo.y;
        break;
    }
    case JointKind::Lid:
        joint.hinge = {spec.side < 0 ? lo.x : hi.x, center.y, hi.z};
        joint.axis = {0, static_cast<float>(spec.side), 0};
        joint.lever = hi.x - lo.x;
        joint.rate = 4.0f;
        break;
    case JointKind::Door:
        joint.hinge = {hi.x, spec.side > 0 ? hi.y : lo.y, center.z};
        joint.axis = {0, 0, static_cast<float>(-spec.side)};
        joint.lever = hi.x - lo.x;
        joint.rate = 3.0f;
        break;
    }
}

constexpr float DoorShockDepth = 0.20f;

inline void HitJoint(Joint& joint, const JointSpec& spec, const Dent& dent, Vec3 lo, Vec3 hi, bool doorShock) {
    if (joint.detached) return;
    if (spec.kind == JointKind::Door && !joint.loose && doorShock && dent.point.y * spec.side > 0) {
        Loosen(joint, spec, lo, hi, false);
        return;
    }
    if (!PushCounts(spec.push, dent.direction)) return;
    const float radius = DentRadius(dent, {});
    Vec3 contact = dent.point;
    if (spec.kind == JointKind::Lid || spec.spoiler) contact.z = (lo.z + hi.z) * 0.5f;
    const float distance = DistanceToBox(contact, lo, hi);
    if (distance >= radius) return;
    const unsigned side = spec.kind == JointKind::Droop && !spec.side && dent.point.y < (lo.y + hi.y) * 0.5f;
    joint.wear[side] += dent.depth * (1.0f - distance / radius);

    if (spec.fallScale > 0 && joint.wear[0] + joint.wear[1] > 0.70f * spec.fallScale) {
        joint.detached = true;
        return;
    }
    const float threshold = spec.kind == JointKind::Droop ? 0.18f
        : spec.kind == JointKind::Door ? 0.40f : spec.side < 0 ? 0.08f : 0.06f;
    if (!joint.loose && joint.wear[side] > threshold) Loosen(joint, spec, lo, hi, side != 0);
}

inline void SwingJoint(Joint& joint, const JointSpec& spec, Vec3 acceleration, Vec3 worldAcceleration,
    float speed, float gust, float dt) {
    if (!joint.loose || joint.detached) return;
    const float lever = (std::max)(joint.lever, 0.2f);
    const float airflow = speed * speed * 0.0006f;
    for (float remaining = dt; remaining > 1.0e-5f; remaining -= 1.0f / 120.0f) {
        const float step = (std::min)(remaining, 1.0f / 120.0f);
        const float c = std::cos(joint.angle), s = std::sin(joint.angle);
        float force = 0;
        switch (spec.kind) {
        case JointKind::Droop:
            force = 1.5f * (9.8f + acceleration.z) * c / lever;
            if (spec.mirror) force += 1.5f * worldAcceleration.y * spec.side * s / lever + 0.048f * speed * gust;
            break;
        case JointKind::Lid: {
            const float rest = std::clamp(6.0f * Radians + spec.wind * airflow, 0.0f, joint.maxAngle);
            force = 25.0f * (rest - joint.angle) - 1.5f * acceleration.z * c / lever + 0.0024f * speed * speed * gust;
            break;
        }
        case JointKind::Door:
            force = 1.5f * (-acceleration.x * s - acceleration.y * spec.side * c) / lever +
                spec.wind * airflow * 20.0f * c + 0.03f * speed * gust;
            break;
        }
        joint.rate += (force - 3.0f * joint.rate) * step;
        joint.angle += joint.rate * step;
        if (joint.angle > joint.maxAngle || joint.angle < 0) {
            joint.angle = std::clamp(joint.angle, 0.0f, joint.maxAngle);
            joint.rate *= -0.3f;
        }
    }
}

inline Matrix JointMatrix(const Joint& joint) {
    Matrix matrix{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    const auto rotation = Rotate(joint.axis, joint.angle);
    SetBasis(matrix.data(), rotation);
    const Vec3 offset = joint.hinge - Transform(joint.hinge, rotation);
    matrix[12] = offset.x;
    matrix[13] = offset.y;
    matrix[14] = offset.z;
    return matrix;
}

} // namespace damage
