#include "AnimatorComponent.h"
#include "GameObject.h"
#include "TransformComponent.h"
#include "Animation/AnimationSampling.h"
#include "Animation/AnimationMotion.h"
#include "RuntimeMath.h"
#include "Api/HumanoidValidation.h"
#include <algorithm>
#include <cmath>
#include <map>

namespace GRuntime {
namespace {
Quaternion Product(const Quaternion& a,const Quaternion& b){
    Quaternion result{a.W*b.X+a.X*b.W+a.Y*b.Z-a.Z*b.Y,a.W*b.Y-a.X*b.Z+a.Y*b.W+a.Z*b.X,
        a.W*b.Z+a.X*b.Y-a.Y*b.X+a.Z*b.W,a.W*b.W-a.X*b.X-a.Y*b.Y-a.Z*b.Z};
    result.TryNormalize(result);return result;
}
bool NonzeroScale(const Vector3& scale){return std::fabs(scale.X)>1e-6f&&std::fabs(scale.Y)>1e-6f&&std::fabs(scale.Z)>1e-6f;}
TransformPose Additive(const TransformPose& lower,const TransformPose& pose,const TransformPose& reference,float weight){
    TransformPose result=lower;result.Position=lower.Position+(pose.Position-reference.Position)*weight;
    Quaternion inverse;reference.Rotation.TryNormalize(inverse);inverse={-inverse.X,-inverse.Y,-inverse.Z,inverse.W};
    TransformPose identity,delta;delta.Rotation=Product(inverse,pose.Rotation);
    result.Rotation=Product(lower.Rotation,AnimationSampling::Blend(identity,delta,weight).Rotation);
    // Local scale is multiplicative: reference 2, animated 4 yields a 2x contribution at weight 1.
    result.Scale={lower.Scale.X*(1+(pose.Scale.X/reference.Scale.X-1)*weight),
        lower.Scale.Y*(1+(pose.Scale.Y/reference.Scale.Y-1)*weight),lower.Scale.Z*(1+(pose.Scale.Z/reference.Scale.Z-1)*weight)};
    return result;
}
}
bool AnimatorComponent::InitializeLayers(){
    _Layers.clear();_Layers.resize(_ControllerData->Layers.size());
    for(std::size_t index=0;index<_Layers.size();++index){auto& layer=_Layers[index];const auto& definition=_ControllerData->Layers[index];
        layer.Current=int(definition.DefaultState);layer.Weight=definition.DefaultWeight;
        if(!ValidateLayerClips(definition,_MorphBindings))return false;
        layer.MaskWeights.assign(_SkeletonData->Nodes.size(),1);
        if(!definition.Mask.Guid.empty()){
            const auto* mask=Owner().GetAnimationResources().Mask(definition.Mask,_Error);if(!mask)return false;
            layer.Mask=mask;
            if(mask->Mode==AvatarMaskMode::Morph) {
                // No skeletal masking. Root and transform weights are unchanged.
            }else if(mask->Mode==AvatarMaskMode::Humanoid){
                if(!_AvatarData){_Error="Humanoid mask requires target Avatar";return false;}
                std::map<std::string,float> weights;
                for(const auto& mapping:_AvatarData->Bones){float weight=mask->DefaultWeight;const auto part=HumanBoneBodyPart(mapping.Bone);for(const auto& value:mask->HumanParts)if(value.Part==part)weight=value.Weight;weights[mapping.Path]=weight;}
                std::vector<bool> resolved(_SkeletonData->Nodes.size());
                for(std::size_t i=0;i<resolved.size();++i){std::vector<int> chain;int at=int(i);while(at>=0&&!resolved[at]){chain.push_back(at);at=_SkeletonData->Nodes[at].Parent;}
                    while(!chain.empty()){const int node=chain.back();chain.pop_back();const auto found=weights.find(_SkeletonData->Nodes[node].Path);const int parent=_SkeletonData->Nodes[node].Parent;
                        layer.MaskWeights[node]=found!=weights.end()?found->second:(parent<0?mask->DefaultWeight:layer.MaskWeights[parent]);resolved[node]=true;}}
            }else{
            if(mask->Skeleton.Guid!=_Skeleton.Guid||mask->Skeleton.LocalID!=_Skeleton.LocalID){_Error="AvatarMask Skeleton differs from Animator Skeleton: "+definition.Name;return false;}
            std::map<std::string,float> overrides;for(const auto& node:mask->Nodes)overrides.emplace(node.Path,node.Weight);
            std::map<std::string,std::size_t> paths;for(std::size_t i=0;i<_SkeletonData->Nodes.size();++i)paths.emplace(_SkeletonData->Nodes[i].Path,i);
            for(const auto& node:mask->Nodes)if(!paths.count(node.Path)){_Error="AvatarMask path does not belong to Skeleton: "+node.Path;return false;}
            // Skeleton storage need not be parent-first. Resolve each chain once, iteratively.
            std::vector<bool> resolved(_SkeletonData->Nodes.size(),false);
            for(std::size_t i=0;i<resolved.size();++i){std::vector<std::size_t> chain;std::int32_t at=std::int32_t(i);
                while(at>=0&&!resolved[at]){chain.push_back(std::size_t(at));at=_SkeletonData->Nodes[at].Parent;}
                while(!chain.empty()){const auto node=chain.back();chain.pop_back();const auto found=overrides.find(_SkeletonData->Nodes[node].Path);
                    const auto parent=_SkeletonData->Nodes[node].Parent;
                    layer.MaskWeights[node]=found!=overrides.end()?found->second:(parent<0?mask->DefaultWeight:layer.MaskWeights[parent]);resolved[node]=true;
                }
            }
            }
            if(mask->Mode!=AvatarMaskMode::Morph)layer.RootMotionWeight=mask->RootMotionWeight;
        }
        layer.ReferencePose.reserve(_SkeletonData->Nodes.size());for(const auto& node:_SkeletonData->Nodes)layer.ReferencePose.push_back(node.Transform);
        if(definition.BlendingMode==AnimatorLayerBlendingMode::Additive){
            if(!definition.ReferenceClip.Guid.empty()){
                const auto* clip=Owner().GetAnimationResources().Clip(definition.ReferenceClip,_Error);if(!clip)return false;
                if(_Skeleton.Guid.empty()&&!clip->Tracks.empty()){_Error="Additive reference requires a Skeleton";return false;}
                layer.ReferenceClip=clip;
                std::vector<float> coverage;if(!SampleClip(*clip,definition.ReferenceTime,false,layer.ReferencePose,coverage))return false;
            }
            for(const auto& pose:layer.ReferencePose)if(!NonzeroScale(pose.Scale)){_Error="Additive reference scale cannot contain zero: "+definition.Name;return false;}
        }
    }
    return true;
}
bool AnimatorComponent::LayerPose(std::uint32_t index,std::vector<TransformPose>& output){
    auto& layer=_Layers[index];const auto& definition=_ControllerData->Layers[index];
    const auto& baseline=definition.BlendingMode==AnimatorLayerBlendingMode::Additive?layer.ReferencePose:output;
    std::vector<TransformPose> sampled;std::vector<float> coverage;
    if(layer.Frozen){sampled=layer.FrozenPose;coverage=layer.FrozenCoverage;layer.Morphs=layer.FrozenMorphs;}
    else if(!StatePose(index,layer.Current,layer.Time,sampled,&baseline,&coverage,&layer.Morphs))return false;
    if(layer.Next>=0){std::vector<TransformPose> next;std::vector<float> nextCoverage;MorphPose nextMorphs;
        if(!StatePose(index,layer.Next,layer.NextTime,next,&baseline,&nextCoverage,&nextMorphs))return false;
        const float weight=layer.TransitionSeconds>0?std::clamp(layer.TransitionElapsed/layer.TransitionSeconds,0.f,1.f):1;
        AnimationSampling::BlendContributions(sampled,coverage,next,nextCoverage,weight);
        AnimationSampling::BlendMorphs(layer.Morphs,nextMorphs,weight);
    }
    // Both endpoints have finished reading the lower layer. The blend is
    // pointwise, so update it in place and keep the unblended fade snapshot.
    for(std::size_t i=0;i<output.size();++i){const float weight=layer.Weight*layer.MaskWeights[i]*coverage[i];if(weight==0)continue;
        output[i]=definition.BlendingMode==AnimatorLayerBlendingMode::Additive?Additive(output[i],sampled[i],layer.ReferencePose[i],weight):AnimationSampling::Blend(output[i],sampled[i],weight);
    }
    layer.Pose=std::move(sampled);layer.PoseCoverage=std::move(coverage);
    return true;
}
bool AnimatorComponent::ApplyPose(){
    if(!Owner().IsInScene(Owner().Find(_GameObject))){_Error="Animator is not attached to a live scene";return false;}
    if(_ClipPlayback.Active)return true;
    if(!_ControllerData||!_SkeletonData||_Layers.empty())return false;
    // The complete skeleton is known before sampling any layer.
    std::vector<TransformPose> output;
    output.reserve(_SkeletonData->Nodes.size());
    for(const auto& node:_SkeletonData->Nodes)output.push_back(node.Transform);
    for(std::uint32_t index=0;index<_Layers.size();++index){if(_Layers[index].Weight==0)continue;
        if(!LayerPose(index,output))return false;
    }
    // A face-only controller on an existing rig has no claims on its body.
    // A mixed graph still uses all of its currently authored transform layers.
    const bool hasMorphs=std::any_of(_Layers.begin(),_Layers.end(),[](const auto& l){return l.Weight>0&&!l.Morphs.empty();});
    MorphBatch batch;
    if(hasMorphs&&
       (!_AvatarData||std::none_of(_ControllerData->Layers.begin(),_ControllerData->Layers.end(),[](const auto& l){return l.IKPass;}))&&
       std::none_of(_Layers.begin(),_Layers.end(),[](const auto& l){
           return l.Weight>0&&std::any_of(l.PoseCoverage.begin(),l.PoseCoverage.end(),[](float w){return w>0;});
       })) {
        _IKAborted=false;
        if(!BuildMorphBatch(_MorphBindings,nullptr,batch,true))return false;
        if(_Joints&&!_Joints->Adjustments.empty()){
            // Only explicitly adjusted nodes remain owned in a reference
            // pose. Rebuild once when leaving skeletal playback, not on each
            // subsequent expression sample. Keep the last pose on failure.
            if(!_Pose.empty()||!_Joints->Sample.empty()||_AppliedGeneration!=_Generation||
               _Applied.size()!=_Joints->Adjustments.size()){
                std::vector<TransformPose> previous;
                previous.swap(_Pose);
                if(!RefreshJointPose()){previous.swap(_Pose);return false;}
            }
        }else{
            for(auto id:_Applied)if(auto* node=Owner().Find(id);node&&node->BuiltinTransform)
                node->BuiltinTransform->ClearEvaluatedPose(_GameObject->GetInstanceID());
            _Applied.clear();_Pose.clear();
            if(_Joints)RefreshJointPose();
        }
        CommitMorphs(batch);
        _ControllerPublished=true;
        return true;
    }
    JointEvaluation joints;
    if(!PrepareJointPose(*_SkeletonData,output,joints,true,_DispatchIK))return false;
    if(_IKAborted||(_DispatchIK&&!_Playing))return true;
    if(hasMorphs&&!BuildMorphBatch(_MorphBindings,nullptr,batch,true))return false;
    std::vector<TransformComponent*> transforms;std::vector<Mat4d> matrices;transforms.reserve(output.size());matrices.reserve(output.size());
    const auto* animator=Owner().Find(_GameObject);
    if(!Owner().IsInScene(animator)){_Error="Animator is not attached to a live scene";return false;}
    const bool reuseIDs=CanReusePoseIDs(*_SkeletonData);
    for(std::size_t i=0;i<output.size();++i){
        auto* node=ResolvePoseNode(*animator,*_SkeletonData,i,reuseIDs);
        if(!node){_Error="Animator binding was removed: "+_SkeletonData->Nodes[i].Path;return false;}
        auto* transform=node->BuiltinTransform;if(!transform){_Error="Animator requires Runtime Transform nodes";return false;}
        if(!transform->CanSetEvaluatedPose(animator->ID)){_Error="Skeleton pose is owned by another Animator";return false;}
        transforms.push_back(transform);
        try{matrices.push_back(joints.Local(i,output[i]));}
        catch(const std::invalid_argument& e){_Error=e.what();return false;}
        if(!joints.ParentScale.empty()&&!RuntimeMath::IsFinite(matrices.back())){_Error="Invalid Animator joint matrix";return false;}
    }
    _Applied.clear();for(std::size_t i=0;i<output.size();++i){if(!transforms[i]->SetEvaluatedPose(_GameObject->GetInstanceID(),matrices[i],output[i].Rotation)){_Error="Skeleton pose is owned by another Animator or has an invalid rotation";return false;}_Applied.push_back(transforms[i]->GetGameObject()->GetInstanceID());}
    CommitJointPose(joints);
    CommitMorphs(batch);
    _ControllerPublished=true;
    _AppliedGeneration=_Generation;_Pose=std::move(output);return true;
}
void AnimatorComponent::Evaluate(float delta){
    // TickAnimationPhase has just resolved the live component. Both Ensure
    // and ApplyClipPlayback recheck membership before accessing resources.
    _RootMotionDelta={};_MotionEventCount=0;_ConsumedTriggers.clear();
    if(_ClipPlayback.Active){UpdateClipPlayback(delta);return;}
    if(!_Playing&&_Stopped&&_Joints&&!_Joints->Adjustments.empty())return;
    if(!Ensure()||!_Playing)return;
    if(delta>0&&_Speed>0)PlaybackChanged();
    for(auto& layer:_Layers){layer.MotionDelta={};layer.HasRootMotion=false;}
    for(std::uint32_t index=0;index<_Layers.size();++index)if(_ControllerData->Layers[index].SyncedLayerIndex<0&&!UpdateLayer(index,delta))return;
    // All layers observe the same parameter snapshot, including shared trigger pulses.
    for(const auto& trigger:_ConsumedTriggers)_Parameters[trigger]=0;
    const auto version=_SignalVersion;_DispatchIK=true;const bool applied=ApplyPose();_DispatchIK=false;
    if(version!=_SignalVersion||_IKAborted)return;
    if(!applied){MotionFailure(_Error);return;}
    if(delta>0&&_Speed>0&&_RootMotionMode!=RootMotionMode::Disabled&&!_Pose.empty()){
        for(std::size_t index=0;index<_Layers.size();++index){const auto& layer=_Layers[index];const float weight=layer.Weight*layer.RootMotionWeight;if(weight==0||!layer.HasRootMotion)continue;
            if(_ControllerData->Layers[index].BlendingMode==AnimatorLayerBlendingMode::Override)_RootMotionDelta=AnimationMotion::Blend(_RootMotionDelta,layer.MotionDelta,weight);
            else _RootMotionDelta=AnimationMotion::Compose(_RootMotionDelta,AnimationMotion::Blend({},layer.MotionDelta,weight));
        }
        RootMotionNotification notification;notification.SceneID=_GameObject->GetScene()->GetInstanceID();notification.ObjectID=_GameObject->GetInstanceID();notification.Delta=_RootMotionDelta;notification.Mode=_RootMotionMode;
        if(!Owner().QueueRootMotion(*this,notification))MotionFailure("Animation root-motion queue exceeded 8192 pending records");
    }
}
}
