#pragma once
#include "Api/RuntimeAnimationData.h"
namespace GRuntime { class AnimationResources; }
namespace GRuntime::AnimationSampling {
bool Validate(const SkeletonData&, std::string&);
// Validate the Runtime's private copy and normalize its frame rotations once
// before publishing it in AnimationResources. Discard the copy on failure.
bool PrepareClip(AnimationClipData&, std::string&);
bool Validate(const AnimatorControllerData&, std::string&);
TransformPose Blend(const TransformPose&, const TransformPose&, float weight);
// Mix only authored bone contributions. The remaining coverage belongs to the
// current lower/reference pose, which must never be baked into a frozen fade.
void BlendContributions(std::vector<TransformPose>& poses, std::vector<float>& coverage,
                        const std::vector<TransformPose>& other, const std::vector<float>& otherCoverage,
                        float weight);
// Clip and skeleton must be the immutable values from this resource cache.
bool Sample(AnimationResources&,const AnimationClipData&,const SkeletonData&,double seconds,bool loop,
            std::vector<TransformPose>& output,std::string& error,std::vector<float>* coverage=nullptr);
}
