#include "AnimatorComponent.h"
#include "GameObject.h"
#include "TransformComponent.h"
#include "Animation/AnimationSampling.h"
#include "Animation/AnimationMotion.h"
#include "Animation/HumanRetarget.h"
#include "RuntimeMath.h"
#include <algorithm>
#include <cmath>
#include <set>

namespace GRuntime {
namespace {
float ClipTime(double seconds,float duration,bool loop){
    if(duration<=0)return 0;
    return float(loop?std::fmod(seconds,double(duration)):std::min(seconds,double(duration)));
}
}

bool AnimatorComponent::ApplyClipPlayback(AnimationClipPlaybackState& playback,bool scheduled){
    auto& runtime=Owner();
    if(!runtime.IsInScene(runtime.Find(_GameObject))){_Error="Animator is not attached to a live scene";return false;}
    // Resolve only the Clip and its skeleton profiles. A missing/invalid Controller
    // must never prevent direct pose playback, and no borrowed resource is retained.
    auto& resources=runtime.GetAnimationResources();
    const auto* clip=resources.Clip(playback.Clip,_Error);if(!clip)return false;
    playback.Duration=clip->Duration;
    playback.Time=ClipTime(playback.Time,clip->Duration,playback.Loop);
    MorphPose curves;
    MorphBatch batch;
    const bool hasCurves=!clip->MorphTracks.empty();
    if(hasCurves) {
        AnimationSampling::SampleMorphs(*clip,playback.Time,false,curves);
        if(!BuildMorphBatch(_MorphBindings,&curves,batch,false))return false;
    }
    auto publish=[&] {
        if(!_ClipPlayback.Active){_ResumePlaying=_Playing;_ResumeStopped=_Stopped;}
        _MorphPreview=clip->Tracks.empty();
        if(hasCurves) {
            CommitMorphs(batch);
            playback.MorphLayout=std::move(batch.Layout);
        }else if(!_ClipMorphs.empty()) {
            ClearMorphs();
            playback.MorphLayout={};
        }
        _ClipMorphs=std::move(curves);
        _RootMotionDelta={};_Error.clear();
    };
    if(clip->Tracks.empty()){publish();return true;}
    if(_Skeleton.Guid.empty()||!_Skeleton.LocalID){_Error="Skeletal direct Clip requires a Skeleton";return false;}
    const auto* skeleton=resources.Skeleton(_Skeleton,_Error);if(!skeleton)return false;
    std::vector<TransformPose> poses;
    if(!clip->SourceAvatar.Guid.empty()){
        if(_Avatar.Guid.empty()){_Error="Humanoid clip requires a target Avatar";return false;}
        const auto* target=resources.Avatar(_Avatar,_Error);if(!target)return false;
        if(target->Skeleton!=_Skeleton){_Error="Target Avatar does not match Animator Skeleton";return false;}
        const auto* source=resources.Avatar(clip->SourceAvatar,_Error);if(!source)return false;
        const auto* sourceSkeleton=resources.Skeleton(source->Skeleton,_Error);if(!sourceSkeleton)return false;
        std::vector<float> coverage;
        if(!HumanRetarget::Sample(resources,*clip,*sourceSkeleton,*source,*skeleton,*target,playback.Time,playback.Loop,true,poses,coverage,_Error))return false;
    }else{
        if(!AnimationSampling::Sample(resources,*clip,*skeleton,playback.Time,playback.Loop,poses,_Error))return false;
        // Preview the pose in place. Extracted trajectories never move the model
        // wrapper or run a gameplay/root-motion callback.
        if(!AnimationMotion::Strip(*clip,*skeleton,playback.Time,playback.Loop,poses,_Error))return false;
    }
    JointEvaluation joints;
    if(!PrepareJointPose(*skeleton,poses,joints,false,false))return false;
    std::vector<TransformComponent*> transforms;
    std::vector<std::uint64_t> applied;
    std::vector<Mat4d> matrices;
    const auto* animator=runtime.Find(_GameObject);
    if(!runtime.IsInScene(animator)){_Error="Animator is not attached to a live scene";return false;}
    // ResolvePoseNode reuses only the order of these IDs. Validate the live
    // nodes and pose ownership on every sample, including paused playback.
    const bool reuseIDs=CanReusePoseIDs(*skeleton);
    const auto ownerID=animator->ID;
    bool includesOwner=false;
    transforms.reserve(poses.size());matrices.reserve(poses.size());
    if(!reuseIDs)applied.reserve(poses.size());
    for(std::size_t i=0;i<poses.size();++i){
        auto* node=ResolvePoseNode(*animator,*skeleton,i,reuseIDs);
        if(!node){_Error="Animator skeleton node is missing: "+skeleton->Nodes[i].Path;return false;}
        auto* transform=node->BuiltinTransform;
        if(!transform||!transform->CanSetEvaluatedPose(ownerID)){_Error="Skeleton pose is owned by another Animator";return false;}
        // ComposeTRSd validates both TRS inputs and the resulting matrix.
        try{matrices.push_back(joints.Local(i,poses[i]));}
        catch(const std::invalid_argument& e){_Error=e.what();return false;}
        if(!joints.ParentScale.empty()&&!RuntimeMath::IsFinite(matrices.back())){_Error="Invalid Animator joint matrix";return false;}
        transforms.push_back(transform);
        if(!reuseIDs)applied.push_back(node->ID);
        if(node->ID==ownerID)includesOwner=true;
    }
    // Validation above is complete before mutating any bone, so a failed Clip
    // switch leaves the last valid pose and playback state intact.
    if(!reuseIDs&&_Applied!=applied){
        const std::set<std::uint64_t> retained(applied.begin(),applied.end());
        for(auto id:_Applied)if(!retained.count(id)){
            auto* object=Owner().QueryGameObject(id);
            if(object)if(auto* transform=dynamic_cast<TransformComponent*>(object->GetTransform()))transform->ClearEvaluatedPose(_GameObject->GetInstanceID());
        }
    }
    if(!includesOwner&&animator->BuiltinTransform)animator->BuiltinTransform->ClearEvaluatedPose(ownerID);
    // Only the scheduled, already bound clip can share a render root. Keep
    // explicit operations, rebinding and any earlier cleanup independent.
    std::uint64_t renderRoot=0;
    auto* coverage=scheduled&&reuseIDs?&renderRoot:nullptr;
    for(std::size_t i=0;i<transforms.size();++i)
        if(!transforms[i]->CommitEvaluatedPose(ownerID,matrices[i],poses[i].Rotation,coverage))renderRoot=0;
    if(!reuseIDs)_Applied=std::move(applied);
    _AppliedGeneration=resources.GetCachedGeneration();
    CommitJointPose(joints);
    publish();
    return true;
}

bool AnimatorComponent::PlayClip(const ResourceReference& clip,float seconds,float speed,bool loop){
    if(_Owner.IsDispatchingAnimatorOperation())return false;
    if(clip.Guid.empty()||!clip.LocalID||!std::isfinite(seconds)||seconds<0||!std::isfinite(speed)||speed<0){_Error="Invalid direct Clip playback settings";return false;}
    AnimationClipPlaybackState next;next.Clip=clip;next.Active=true;next.Playing=true;next.Loop=loop;next.Time=seconds;next.Speed=speed;
    if(!ApplyClipPlayback(next))return false;
    ++_SignalVersion;_ClipPlayback=next;_Playing=false;_Stopped=true;PlaybackChanged();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::PlayClip,[&](auto& op){
        op.Clip=clip;op.Seconds=seconds;op.Speed=speed;op.Loop=loop;
    });
    return true;
}

bool AnimatorComponent::SetClipPlaybackPlaying(bool playing){
    if(_Owner.IsDispatchingAnimatorOperation())return false;
    if(!_ClipPlayback.Active){_Error="No direct Clip playback is active";return false;}
    auto next=_ClipPlayback;
    if(!ApplyClipPlayback(next))return false;
    next.Playing=playing;_ClipPlayback=next;++_SignalVersion;PlaybackChanged();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::SetClipPlaybackPlaying,[&](auto& op){op.Playing=playing;});
    return true;
}

bool AnimatorComponent::SeekClip(float seconds){
    if(_Owner.IsDispatchingAnimatorOperation())return false;
    if(!_ClipPlayback.Active||!std::isfinite(seconds)||seconds<0){_Error="Invalid direct Clip seek time";return false;}
    auto next=_ClipPlayback;next.Time=seconds;
    if(!ApplyClipPlayback(next))return false;
    _ClipPlayback=next;++_SignalVersion;PlaybackChanged();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::SeekClip,[&](auto& op){op.Seconds=seconds;});
    return true;
}

void AnimatorComponent::StopClip(){
    if(_Owner.IsDispatchingAnimatorOperation())return;
    StopClipInternal();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::StopClip);
}

void AnimatorComponent::StopClipInternal(){
    if(!_ClipPlayback.Active)return;
    const bool restore=_MorphPreview;
    _ClipPlayback={};_Playing=false;_Stopped=true;++_SignalVersion;
    PlaybackChanged();
    if(restore) {
        _MorphPreview=false;_ClipMorphs.clear();
        _Playing=_ResumePlaying;_Stopped=_ResumeStopped;
        if(_ControllerPublished&&_Generation==Owner().GetAnimationResources().GetGeneration()) {
            if(!ApplyPose()){ClearMorphs();_Playing=false;_Stopped=true;}
            return;
        }
    }
    ClearMorphs();
    _ControllerPublished=false;
    // Keep the Controller's clock/parameters/transition snapshots intact. Only
    // remove evaluated transforms; its next explicit Play/Resume can evaluate it.
    for(auto id:_Applied){
        auto* object=Owner().QueryGameObject(id);
        if(object)if(auto* transform=dynamic_cast<TransformComponent*>(object->GetTransform()))transform->ClearEvaluatedPose(_GameObject->GetInstanceID());
    }
    if(auto* transform=dynamic_cast<TransformComponent*>(_GameObject->GetTransform()))transform->ClearEvaluatedPose(_GameObject->GetInstanceID());
    _Applied.clear();_Pose.clear();_RootMotionDelta={};_AccumulatedMotion={};_Error.clear();
    if(_Joints)RefreshJointPose();
}

void AnimatorComponent::UpdateClipPlayback(float delta){
    auto next=_ClipPlayback;
    if(next.Playing){
        const double seconds=double(next.Time)+double(delta)*next.Speed;
        next.Time=ClipTime(seconds,next.Duration,next.Loop);
        if(!next.Loop&&seconds>=next.Duration)next.Playing=false;
    }
    if(ApplyClipPlayback(next,true)){
        if(next.Time!=_ClipPlayback.Time||next.Playing!=_ClipPlayback.Playing)PlaybackChanged();
        _ClipPlayback=next;return;
    }
    if(_Joints&&!_Joints->Adjustments.empty()){
        // The sampled frame or adjusted chain failed preflight. Retain the
        // last complete publication, including the old direct playback time.
        if(_ClipPlayback.Playing){_ClipPlayback.Playing=false;PlaybackChanged();}
        return;
    }
    const std::string error=_Error;StopClipInternal();_Error=error;
}
}
