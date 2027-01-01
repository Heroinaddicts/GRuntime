#pragma once
#include "Api/RuntimeAnimationData.h"
namespace GRuntime { class AnimationResources; }
namespace GRuntime::AnimationSampling {
bool Validate(const SkeletonData&, std::string&);
// Validate the Runtime's private copy and normalize its frame rotations once
// before publishing it in AnimationResources. Discard the copy on failure.
bool PrepareClip(AnimationClipData&, std::string&);
// Validated keys only. The caller supplies the clip-local time in seconds.
double SampleMorph(const MorphTrack&,double time);
void SampleMorphs(const AnimationClipData&,double seconds,bool loop,
                  std::vector<AnimatorMorphContribution>&,const AnimatorLayer* layer=nullptr,
                  const AnimationClipData* reference=nullptr);
void AccumulateMorph(const AnimatorMorphContribution&,const MorphBinding&,double alpha,
                     double& baseFactor,double& offset);
void BlendMorphs(std::vector<AnimatorMorphContribution>&,
                 const std::vector<AnimatorMorphContribution>&,double weight);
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
