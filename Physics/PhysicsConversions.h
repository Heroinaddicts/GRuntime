#pragma once
#include "Api/GRuntimeApi.h"
#include "Api/Math/TransformMath.h"
#include "Api/RuntimeColliderMath.h"
#include "GPhysics.h"
#include <cmath>
#include <cstring>

namespace GRuntime {
// Unity-style world values stay numerically identical at the physics boundary.
// GPhysics and Unity use the same component-wise quaternion rotation/cross-product
// algebra; +Z positions, normals and velocities must not be reflected here.
// Angular velocity uses that same quaternion convention, without a sign flip.
inline GPhysics::Vector3 PhysicsVector(Vector3 value) {
    return {value.X, value.Y, value.Z};
}
inline Vector3 RuntimeVector(GPhysics::Vector3 value) {
    return {value.X, value.Y, value.Z};
}
inline GPhysics::WorldPoint PhysicsPoint(WorldPoint value) {
    return {value.X, value.Y, value.Z};
}
inline WorldPoint RuntimePoint(GPhysics::WorldPoint value) {
    return {value.X, value.Y, value.Z};
}
inline GPhysics::Quaternion PhysicsRotation(Quaternion value) {
    return {value.X, value.Y, value.Z, value.W};
}
inline Quaternion RuntimeRotation(GPhysics::Quaternion value) {
    return {value.X, value.Y, value.Z, value.W};
}
// GPhysics capsules are Y-aligned. Apply the collider's local axis before the pose.
inline bool PhysicsCapsuleRotation(Quaternion rotation, PhysicsAxis axis, GPhysics::Quaternion &result) {
    if (axis != PhysicsAxis::X && axis != PhysicsAxis::Y && axis != PhysicsAxis::Z)
        return false;
    const Quaternion identity{};
    if (axis == PhysicsAxis::Y && std::memcmp(&rotation, &identity, sizeof(rotation)) == 0) {
        result = PhysicsRotation(identity);
        return true;
    }
    const float half = std::sqrt(0.5f);
    const Quaternion offset = axis == PhysicsAxis::X ? Quaternion{0, 0, -half, half}
                            : axis == PhysicsAxis::Z ? Quaternion{half, 0, 0, half}
                                                     : Quaternion{};
    const Mat4 matrix = RuntimeMath::ComposeTRS({}, rotation, {1, 1, 1}) *
                        RuntimeMath::ComposeTRS({}, offset, {1, 1, 1});
    RuntimePhysicsMath::ColliderFrame frame;
    if (!RuntimePhysicsMath::TryGetColliderFrame(matrix, frame))
        return false;
    result = PhysicsRotation(frame.Rotation);
    return true;
}
inline bool PhysicsNear(float a, float b) {
    // Overflow in a scaled dimension must reach backend validation, even
    // when the relative tolerance would also be infinite.
    const float difference = std::fabs(a - b);
    return std::isfinite(difference) && difference <= 0.00005f * std::max({1.0f, std::fabs(a), std::fabs(b)});
}
inline bool PhysicsNear(GPhysics::Vector3 a, GPhysics::Vector3 b) {
    return PhysicsNear(a.X, b.X) && PhysicsNear(a.Y, b.Y) && PhysicsNear(a.Z, b.Z);
}
inline bool PhysicsNear(GPhysics::Quaternion a, GPhysics::Quaternion b) {
    const float dot = a.X * b.X + a.Y * b.Y + a.Z * b.Z + a.W * b.W;
    return std::fabs(std::fabs(dot) - 1) < 0.00005f;
}
inline bool PhysicsMeshRotationNear(GPhysics::Quaternion a, GPhysics::Quaternion b) {
    const float dot=a.X*b.X+a.Y*b.Y+a.Z*b.Z+a.W*b.W;
    const float sign=dot<0?-1.0f:1.0f;
    return PhysicsNear(a.X,sign*b.X)&&PhysicsNear(a.Y,sign*b.Y)&&
        PhysicsNear(a.Z,sign*b.Z)&&PhysicsNear(a.W,sign*b.W);
}
inline bool PhysicsNear(const Mat4 &a, const Mat4 &b) {
    for (unsigned i = 0; i < 12; ++i)
        if (!PhysicsNear(a.Data[i], b.Data[i]))
            return false;
    // The last column is in local metres, independent of the collider offset.
    for (unsigned i = 12; i < 16; ++i)
        if (std::abs(a.Data[i] - b.Data[i]) > 1.e-6f)
            return false;
    return true;
}
inline bool PhysicsSameBasis(const Mat4d &a, const Mat4d &b) {
    // The first three columns include signed scale, shear and reflection.
    return std::memcmp(a.Data, b.Data, 12 * sizeof(double)) == 0;
}
inline bool PhysicsWorldNear(const Mat4d &a, const Mat4d &b) {
    for (unsigned column = 0; column < 4; ++column)
        for (unsigned row = 0; row < 3; ++row) {
            // A translation tolerance scaled by distance from the world origin
            // would discard real movements of meters in distant scenes.
            const double tolerance = column == 3 ? 1.e-8 :
                1.e-8 * std::max({1., std::abs(a(row,column)), std::abs(b(row,column))});
            if (std::abs(a(row,column) - b(row,column)) > tolerance)
                return false;
        }
    return true;
}
// Body carriers remove position/rotation only; signed scale belongs to mesh
// geometry. Static sheared meshes can bake their complete linear transform.
inline bool PhysicsBodyPose(const Mat4d &world,GPhysics::WorldPose &pose,Vector3 &scale,bool isStatic,std::string &error) {
    Vector3d position;Quaternion rotation;
    if(RuntimeMath::TryDecomposeTRS(world,position,rotation,scale) && scale.X!=0 && scale.Y!=0 && scale.Z!=0) {
        pose={{position.X,position.Y,position.Z},PhysicsRotation(rotation)};return true;
    }
    Mat4d inverse;
    if(isStatic && RuntimeMath::TryInverseAffine(world,inverse)) {
        pose={PhysicsPoint(world.Translation()),{}};scale={1,1,1};return true;
    }
    error="Rigidbody transforms require an invertible orthogonal TRS (no shear or zero scale)";return false;
}
inline bool PhysicsShapeEqual(const GPhysics::Shape &a, const GPhysics::Shape &b) {
    return a.Collider == b.Collider && a.Type == b.Type &&
           std::abs(a.LocalPose.Position.X-b.LocalPose.Position.X) <= 1.e-6f &&
           std::abs(a.LocalPose.Position.Y-b.LocalPose.Position.Y) <= 1.e-6f &&
           std::abs(a.LocalPose.Position.Z-b.LocalPose.Position.Z) <= 1.e-6f &&
           (a.GeometryRevision ? PhysicsMeshRotationNear(a.LocalPose.Rotation, b.LocalPose.Rotation)
                               : PhysicsNear(a.LocalPose.Rotation, b.LocalPose.Rotation)) &&
           PhysicsNear(a.MeshScale,b.MeshScale) &&
           PhysicsNear(a.HalfExtents, b.HalfExtents) && PhysicsNear(a.Radius, b.Radius) &&
           PhysicsNear(a.HalfHeight, b.HalfHeight) && a.Trigger == b.Trigger && a.Layer == b.Layer &&
           a.Mask == b.Mask && a.Surface == b.Surface && a.GeometryRevision == b.GeometryRevision;
}
inline bool PhysicsBodyEqual(const GPhysics::BodySettings &a, const GPhysics::BodySettings &b) {
    if (a.Motion != b.Motion || a.Mass != b.Mass || a.GravityFactor != b.GravityFactor ||
        a.LinearDamping != b.LinearDamping || a.AngularDamping != b.AngularDamping ||
        a.AllowedDOFs != b.AllowedDOFs || a.Continuous != b.Continuous || a.Shapes.size() != b.Shapes.size())
        return false;
    for (std::size_t i = 0; i < a.Shapes.size(); ++i)
        if (!PhysicsShapeEqual(a.Shapes[i], b.Shapes[i]))
            return false;
    return true;
}
} // namespace GRuntime
