#pragma once
#include "Api/RuntimeAnimationData.h"
#include "Api/Math/WorldMath.h"
namespace GRuntime::AnimationMotion {
// Local per-frame deltas stay float in prepared clips and script events.
struct AccumulatedMotion {
    Vector3d Translation;
    Quaternion Rotation;
};
AccumulatedMotion Accumulate(const AccumulatedMotion&,const AccumulatedMotion&);
Quaternion ComposeRotation(Quaternion a,Quaternion b);
RootMotionDelta Compose(const RootMotionDelta&,const RootMotionDelta&);
RootMotionDelta Inverse(const RootMotionDelta&);
RootMotionDelta Blend(const RootMotionDelta&,const RootMotionDelta&,float weight);
Mat4 Matrix(const RootMotionDelta&);
bool Delta(const AnimationClipData&,double previous,double current,bool loop,RootMotionDelta&,std::string& error);
bool Strip(const AnimationClipData&,const SkeletonData&,double time,bool loop,std::vector<TransformPose>&,std::string& error);
}
