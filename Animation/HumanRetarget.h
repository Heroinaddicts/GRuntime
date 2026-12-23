#pragma once
#include "Api/HumanoidValidation.h"
namespace GRuntime { class AnimationResources; }
namespace GRuntime::HumanRetarget {
bool Sample(AnimationResources&,const AnimationClipData&,const SkeletonData&,const HumanoidAvatarData&,const SkeletonData&,const HumanoidAvatarData&,
    double,bool,bool,std::vector<TransformPose>&,std::vector<float>&,std::string&);
}
