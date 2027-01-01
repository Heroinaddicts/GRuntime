#pragma once
#include "Math/WorldMath.h"
#include "Math/Quaternion.h"
#include <cstdint>
#include <string>

namespace GRuntime {
// Runtime-only binding. Resolve again after changing the rig or resource
// generation. Persist canonical paths, never these tokens.
struct BoneHandle {
    std::uint64_t Binding = 0, Generation = 0, ObjectID = 0;
    std::uint32_t Index = 0;
    bool operator==(const BoneHandle&) const = default;
};
enum class BonePoseSpace : std::uint8_t { Local, World };
enum class BoneSampleKind : std::uint8_t { Reference, Animated, Logical, Presentation };

struct JointAdjustment {
    BoneHandle Bone;
    Vector3 PositionOffset; // Parent-space metres, added after the reference length change.
    Quaternion RotationDelta; // Post-multiplied in bone space.
    Vector3 ScaleMultiplier{1, 1, 1};
    float LengthMultiplier = 1;
    // Remove only the direct parent's additional scale from this basis.
    // The distance to the joint is still affected by that scale.
    bool CompensateParentScale = false;
};

enum class JointSolveStatus : std::uint8_t { Solved, Unreachable, Singular, Degenerate, NonFinite };
struct JointSolveDiagnostic {
    std::string Path;
    JointSolveStatus Status = JointSolveStatus::Solved;
    double PositionResidual = 0; // Metres to the weighted model-space goal.
    double RotationResidual = 0; // Radians to the weighted orthogonal orientation.
    std::uint32_t Iterations = 0; // Zero for an analytic solve.
};
} // namespace GRuntime
