#include "AnimatorComponent.h"
#include "GRuntime.h"
#include "Animation/HumanRetarget.h"
#include "Animation/AnimationSampling.h"
#include "Animation/AnimationMotion.h"
namespace GRuntime {
bool AnimatorComponent::SampleClip(const AnimationClipData& clip,double time,bool loop,std::vector<TransformPose>& output,std::vector<float>& coverage){
    auto& resources=Owner().GetAnimationResources();
    if(!clip.SourceAvatar.Guid.empty()){
        if(!_AvatarData){_Error="Humanoid clip requires a target Avatar";return false;}
        const auto* avatar=resources.Avatar(clip.SourceAvatar,_Error);if(!avatar)return false;
        const auto* skeleton=resources.Skeleton(avatar->Skeleton,_Error);if(!skeleton)return false;
        return HumanRetarget::Sample(resources,clip,*skeleton,*avatar,*_SkeletonData,*_AvatarData,time,loop,_RootMotionMode!=RootMotionMode::Disabled,output,coverage,_Error);
    }
    if(!AnimationSampling::Sample(resources,clip,*_SkeletonData,time,loop,output,_Error,&coverage))return false;
    if(_RootMotionMode!=RootMotionMode::Disabled&&!AnimationMotion::Strip(clip,*_SkeletonData,time,loop,output,_Error))return false;
    return true;
}
float AnimatorComponent::RetargetScale(const AnimationClipData& clip){
    if(clip.SourceAvatar.Guid.empty())return 1;
    if(!_AvatarData){_Error="Humanoid root motion requires target Avatar";return -1;}
    const auto* source=Owner().GetAnimationResources().Avatar(clip.SourceAvatar,_Error);return source?_AvatarData->HumanScale/source->HumanScale:-1;
}
}

namespace GRuntime {
bool AnimatorComponent::RetargetRoot(const AnimationClipData& clip,RootMotionDelta& delta){
 if(clip.SourceAvatar.Guid.empty())return true;
 const float scale=RetargetScale(clip);if(scale<0)return false;
 const auto* source=Owner().GetAnimationResources().Avatar(clip.SourceAvatar,_Error);Quaternion a,b;
 for(const auto& mapping:source->Bones)if(mapping.Bone==HumanBone::Hips)a=mapping.Axis;
 for(const auto& mapping:_AvatarData->Bones)if(mapping.Bone==HumanBone::Hips)b=mapping.Axis;
 const auto frame=HumanMath::Product(b,HumanMath::Inverse(a));delta.Translation=HumanMath::Rotate(frame,delta.Translation)*scale;
 delta.Rotation=HumanMath::Product(HumanMath::Product(frame,delta.Rotation),HumanMath::Inverse(frame));return true;
}
}
