#pragma once
#include "RuntimeAppearanceApi.h"
#include "RuntimeAnimationData.h"
#include "RuntimeJointData.h"

namespace GRuntime {
// Resolve handles on this Animator. An empty present value clears a layer.
// The call never replaces NodeBindings or restarts a controller.
struct AnimatorRenderChange {
    std::uint64_t ObjectID = 0;
    std::optional<std::vector<JointAdjustment>> Joints;
    std::optional<std::vector<MorphBinding>> Bindings;
};
struct RenderChangeSet {
    std::vector<RenderPartChange> Parts;
    std::vector<AnimatorRenderChange> Animators;
};
}
