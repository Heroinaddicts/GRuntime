#pragma once
#include "Api/RuntimeAnimationData.h"
#include "Components/AnimatorJointState.h"
#include <span>

namespace GRuntime::JointSolver {
// Poses are disposable samples. No node is mutated by adjustment or IK.
bool Adjust(const SkeletonData&, std::span<const JointAdjustment>, std::vector<TransformPose>&,
            JointEvaluation&, std::string& error);
bool Limb(const SkeletonData&, std::vector<TransformPose>&, JointEvaluation&, int upper, int lower, int end,
          const AnimatorIKGoal&, std::string& error);
bool Look(const SkeletonData&, std::vector<TransformPose>&, JointEvaluation&, int node, Quaternion reference,
          Quaternion axis, const AnimatorLookAt&, float partWeight, std::string& error);
bool Orientation(const Mat4d&, Quaternion&);
}
