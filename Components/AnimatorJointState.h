#pragma once
#include "Api/RuntimeJointData.h"
#include "Api/RuntimePose.h"
#include "Api/Math/TransformMath.h"
#include <memory>
#include <vector>

namespace GRuntime {
struct AnimatorJointState {
    std::uint64_t Binding = 0, Generation = 0;
    std::vector<JointAdjustment> Adjustments;
    std::vector<TransformPose> Sample;
    std::vector<JointSolveDiagnostic> Diagnostics;
};

// One private evaluation, never retained on failure. Empty vectors allocate
// nothing when there are no adjustments, samples or active IK goals.
struct JointEvaluation {
    std::vector<TransformPose> Sample;
    std::vector<Vector3> ParentScale;
    std::vector<JointSolveDiagnostic> Diagnostics;

    Mat4d Local(std::size_t index, const TransformPose& pose) const {
        auto local = RuntimeMath::ComposeTRSd(pose.Position, pose.Rotation, pose.Scale);
        if (!ParentScale.empty()) {
            const auto divisor = ParentScale[index];
            // T * inverse(parent adjustment) * R * S. Do not divide column 3.
            for (unsigned c = 0; c < 3; ++c) {
                local(0, c) /= divisor.X;
                local(1, c) /= divisor.Y;
                local(2, c) /= divisor.Z;
            }
        }
        return local;
    }
};
} // namespace GRuntime
