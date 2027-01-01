#include "AnimatorComponent.h"
#include "ComponentFactory.h"
#include "GameObject.h"
#include "TransformComponent.h"
#include "Animation/AnimationSampling.h"
#include <set>
#include <algorithm>
#include <cmath>
namespace {bool Same(const GRuntime::ResourceReference& a,const GRuntime::ResourceReference& b){return a.Guid==b.Guid&&a.LocalID==b.LocalID;}}
namespace GRuntime {
AnimatorComponent::AnimatorComponent(IGameObject* object):BuiltinComponent<IAnimatorComponent>(object,"GRuntime.Animator"),
    _Owner(dynamic_cast<ObjectAccess&>(*object).State().Owner){}
void AnimatorComponent::ClearPoses(bool retainClipPose){
    if(!retainClipPose){
        ClearMorphs();
        for(auto id:_Applied){auto* object=Owner().QueryGameObject(id);if(object)if(auto* transform=dynamic_cast<TransformComponent*>(object->GetTransform()))transform->ClearEvaluatedPose(_GameObject->GetInstanceID());}
        _Applied.clear();
        if(auto* transform=dynamic_cast<TransformComponent*>(_GameObject->GetTransform()))transform->ClearEvaluatedPose(_GameObject->GetInstanceID());
    }
    _ControllerPublished=false;
    _Pose.clear();for(auto& layer:_Layers){layer.Pose.clear();layer.FrozenPose.clear();layer.PoseCoverage.clear();layer.FrozenCoverage.clear();layer.Morphs.clear();layer.FrozenMorphs.clear();layer.Frozen=false;}
    _RootMotionDelta={};_AccumulatedMotion={};
}
void AnimatorComponent::OnRelease(IGRuntime*){_ClipPlayback={};_Joints.reset();ClearPoses();UnregisterMorphBindings();Owner().ForgetAnimatorReferences(_GameObject->GetInstanceID());}
void AnimatorComponent::ForgetObject(std::uint64_t id){
    bool lost=false,required=false;
    for(auto& route:_MorphBindings)if(route.ObjectID==id){route.ObjectID=0;lost=true;required|=!route.Optional;}
    if(lost)++_MorphRevision;
    bool changed=false;for(auto& binding:_Bindings)if(binding.ObjectID==id){binding.ObjectID=0;changed=true;}
    if(changed)_Joints.reset();
    if(changed||required){StopInternal();_Error=changed?"Animator skeleton node was deleted":"Required Animator morph target was deleted";}
    if(changed||lost)NotifyComponentChanged(_GameObject,this);
}
void AnimatorComponent::ConfigurationChanged(){
    _ClipPlayback={};for(auto& goal:_IKGoals)goal={};_LookAt={};
    ++_SignalVersion;_Layers.clear();ClearPoses();
    _Generation=0;_SkeletonData=nullptr;_ControllerData=nullptr;_AvatarData=nullptr;
    _Playing=false;_Stopped=false;_Error.clear();
    if(_Joints)RefreshJointPose();
    NotifyComponentChanged(_GameObject,this);
}
void AnimatorComponent::SetAvatar(const ResourceReference& ref){if(!Same(_Avatar,ref)){_Joints.reset();_Avatar=ref;ConfigurationChanged();}}
void AnimatorComponent::SetSkeleton(const ResourceReference& ref){if(!Same(_Skeleton,ref)){_Joints.reset();_Skeleton=ref;ConfigurationChanged();}}
void AnimatorComponent::SetController(const ResourceReference& ref){if(!Same(_Controller,ref)){_Controller=ref;ConfigurationChanged();}}
void AnimatorComponent::SetDefaultClip(const ResourceReference& ref){if(!Same(_DefaultClip,ref)){_DefaultClip=ref;ConfigurationChanged();}}
bool AnimatorComponent::SetNodeBindings(const std::vector<AnimationNodeBinding>& bindings){
    if(bindings.size()>100000)return false;std::set<std::string> paths;std::set<std::uint64_t> ids;
    for(const auto& binding:bindings){if(binding.Path.empty()||!paths.insert(binding.Path).second)return false;
        if(binding.ObjectID){if(_RootMotionMode!=RootMotionMode::Disabled&&binding.ObjectID==_GameObject->GetInstanceID())return false;auto* state=Owner().Find(binding.ObjectID);if(!Owner().IsUsable(state)||state->GetScene()!=_GameObject->GetScene()||state->Object==state->GetScene()||!ids.insert(binding.ObjectID).second)return false;}}
    bool same=bindings.size()==_Bindings.size();if(same)for(std::size_t i=0;i<bindings.size();++i)if(bindings[i].Path!=_Bindings[i].Path||bindings[i].ObjectID!=_Bindings[i].ObjectID){same=false;break;}
    if(same)return true;
    auto next=bindings;
    _Joints.reset();
    ClearPoses();
    for(const auto& route:_MorphBindings)if(route.ObjectID)ids.insert(route.ObjectID);
    Owner().SetAnimationBindingOwners(_GameObject->GetInstanceID(),_Bindings,ids);
    _Bindings.swap(next);
    ConfigurationChanged();
    return true;
}
bool AnimatorComponent::SetSpeed(float value){
    if(_Owner.IsDispatchingAnimatorOperation()||!std::isfinite(value)||value<0)return false;
    if(_Speed!=value){_Speed=value;NotifyComponentChanged(_GameObject,this);}
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::SetSpeed,[&](auto& op){op.Speed=value;});
    return true;
}
void AnimatorComponent::SetPlayOnStart(bool value){if(value==_PlayOnStart)return;_PlayOnStart=value;NotifyComponentChanged(_GameObject,this);}
void AnimatorComponent::SetLoop(bool value){
    if(_Owner.IsDispatchingAnimatorOperation())return;
    if(value!=_Loop){_Loop=value;NotifyComponentChanged(_GameObject,this);}
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::SetLoop,[&](auto& op){op.Loop=value;});
}
bool AnimatorComponent::ResolveBone(const std::string& path,std::uint64_t& id)const{
    id=0;
    auto& runtime=Owner();
    const auto* animator=runtime.Find(_GameObject);
    if(!runtime.IsInScene(animator))return false;
    std::size_t cursor=0;
    const auto* node=ResolveBoundNode(*animator,path,cursor);
    if(!node)return false;
    id=node->ID;
    return true;
}
GameObjectState* AnimatorComponent::ResolveBoundNode(const GameObjectState& animator,const std::string& path,
    std::size_t& cursor) const {
    // Consecutive mesh bones often follow binding order. Paths are unique,
    // but a mesh can omit, reorder or repeat them, so validate every hit.
    if(cursor>=_Bindings.size()||_Bindings[cursor].Path!=path) {
        const auto found=std::find_if(_Bindings.begin(),_Bindings.end(),
            [&](const AnimationNodeBinding& binding){return binding.Path==path;});
        if(found==_Bindings.end())return nullptr;
        cursor=static_cast<std::size_t>(found-_Bindings.begin());
    }
    auto* node=animator.Owner.Find(_Bindings[cursor++].ObjectID);
    return animator.Owner.IsInScene(node)&&node->SceneOwner==animator.SceneOwner?node:nullptr;
}
bool AnimatorComponent::CanReusePoseIDs(const SkeletonData& skeleton)const{
    // Only reuse the order of IDs. Rebinding clears _Applied, reimport can
    // reorder the skeleton, and a live ID can move to another scene.
    return _Applied.size()==skeleton.Nodes.size()&&_AppliedGeneration==Owner().GetAnimationResources().GetCachedGeneration();
}
GameObjectState* AnimatorComponent::ResolvePoseNode(const GameObjectState& animator,const SkeletonData& skeleton,std::size_t index,bool reuseIDs)const{
    if(!reuseIDs)return ResolveBoundNode(animator,skeleton.Nodes[index].Path,index);
    auto& runtime=animator.Owner;
    auto* state=runtime.Find(_Applied[index]);
    return runtime.IsInScene(state)&&state->SceneOwner==animator.SceneOwner?state:nullptr;
}
bool AnimatorComponent::Ensure(){
    if(!Owner().IsInScene(Owner().Find(_GameObject))){_Error="Animator is not attached to a live scene";return false;}
    auto& resources=Owner().GetAnimationResources();const auto generation=resources.GetGeneration();
    if(_Generation==generation&&_SkeletonData&&_ControllerData)return true;
    const bool referencePose=_Joints&&!_Joints->Adjustments.empty()&&!_ControllerPublished;
    ++_SignalVersion;_Layers.clear();ClearPoses(_ClipPlayback.Active||referencePose);_SkeletonData=nullptr;_ControllerData=nullptr;_Error.clear();
    if(_Skeleton.Guid.empty()){
        if(_Skeleton.LocalID||!_Avatar.Guid.empty()||_Avatar.LocalID||_RootMotionMode!=RootMotionMode::Disabled){
            _Error="Avatar or root motion requires a Skeleton";return false;
        }
        // The layer evaluator accepts zero transform channels. No resource,
        // fabricated node or transform binding is needed for a morph-only graph.
        static const SkeletonData empty;
        _SkeletonData=&empty;
    }else{
        _SkeletonData=resources.Skeleton(_Skeleton,_Error);if(!_SkeletonData)return false;
    }
    _AvatarData=nullptr;if(!_Avatar.Guid.empty()){_AvatarData=resources.Avatar(_Avatar,_Error);if(!_AvatarData||_AvatarData->Skeleton!=_Skeleton){_Error="Target Avatar does not match Animator Skeleton";return false;}}
    if(!_Controller.Guid.empty())_ControllerData=resources.Controller(_Controller,_Error);
    else {if(_DefaultClip.Guid.empty()){_Error="Animator requires a Controller or DefaultClip";return false;}
        _Fallback={};AnimatorState state;state.Name="Default";state.Clip=_DefaultClip;state.Loop=true;AnimatorLayer layer;layer.Name="Base Layer";layer.States.push_back(state);_Fallback.Layers.push_back(layer);_ControllerData=&_Fallback;}
    if(!_ControllerData)return false;
    for(const auto& node:_SkeletonData->Nodes){std::uint64_t id;if(!ResolveBone(node.Path,id)){_Error="Animator skeleton node is missing: "+node.Path;_SkeletonData=nullptr;_ControllerData=nullptr;return false;}}
    _Parameters.clear();for(const auto& p:_ControllerData->Parameters)_Parameters[p.Name]=p.DefaultValue;
    if(!InitializeLayers()){_Layers.clear();_SkeletonData=nullptr;_ControllerData=nullptr;return false;}
    _Generation=generation;_Playing=_PlayOnStart&&!_Stopped;return true;
}
bool AnimatorComponent::SetParameter(const std::string& name,AnimatorParameterType type,double value){
    if(_Owner.IsDispatchingAnimatorOperation()||!std::isfinite(value)||!Ensure())return false;
    for(const auto& parameter:_ControllerData->Parameters)if(parameter.Name==name){
        if(parameter.Type!=type)return false;
        const double previous=_Parameters[name];
        std::vector<std::pair<double,double>> durations;
        for(std::uint32_t i=0;i<_Layers.size();++i){const auto& layer=_Layers[i];const auto& definition=_ControllerData->Layers[i];
            const bool current=type==AnimatorParameterType::Float&&layer.Current>=0;
            const bool next=type==AnimatorParameterType::Float&&layer.Next>=0;
            const double a=current?Duration(i,layer.Current):0,b=next?Duration(i,layer.Next):0;
            if(a<0||b<0)return false;durations.push_back({a,b});
        }
        _Parameters[name]=value;
        std::vector<std::pair<double,double>> changed;
        for(std::uint32_t i=0;i<_Layers.size();++i){const auto& layer=_Layers[i];const auto& definition=_ControllerData->Layers[i];
            const bool current=type==AnimatorParameterType::Float&&layer.Current>=0;
            const bool next=type==AnimatorParameterType::Float&&layer.Next>=0;
            const double a=current?Duration(i,layer.Current):0,b=next?Duration(i,layer.Next):0;
            if(a<0||b<0){_Parameters[name]=previous;return false;}changed.push_back({a,b});
        }
        for(std::size_t i=0;i<_Layers.size();++i){auto& layer=_Layers[i];
            if(durations[i].first>0)layer.Time=layer.Time/durations[i].first*changed[i].first;
            if(durations[i].second>0)layer.NextTime=layer.NextTime/durations[i].second*changed[i].second;
        }
        if(previous!=value)PlaybackChanged();
        const auto kind=type==AnimatorParameterType::Float?AnimatorOperationKind::SetFloat:
            type==AnimatorParameterType::Int?AnimatorOperationKind::SetInt:
            type==AnimatorParameterType::Bool?AnimatorOperationKind::SetBool:
            value?AnimatorOperationKind::SetTrigger:AnimatorOperationKind::ResetTrigger;
        _Owner.ReportAnimatorOperation(*this,kind,[&](auto& op){
            op.Name=name;
            if(type!=AnimatorParameterType::Trigger)op.Value=value;
        });
        return true;
    }return false;
}
bool AnimatorComponent::SetFloat(const std::string& n,float v){return SetParameter(n,AnimatorParameterType::Float,v);}
bool AnimatorComponent::SetInt(const std::string& n,std::int32_t v){return SetParameter(n,AnimatorParameterType::Int,v);}
bool AnimatorComponent::SetBool(const std::string& n,bool v){return SetParameter(n,AnimatorParameterType::Bool,v?1:0);}
bool AnimatorComponent::SetTrigger(const std::string& n){return SetParameter(n,AnimatorParameterType::Trigger,1);}
bool AnimatorComponent::ResetTrigger(const std::string& n){return SetParameter(n,AnimatorParameterType::Trigger,0);}
bool AnimatorComponent::GetParameter(const std::string& name,double& value)const{if(!const_cast<AnimatorComponent*>(this)->Ensure())return false;const auto found=_Parameters.find(name);if(found==_Parameters.end())return false;value=found->second;return true;}
int AnimatorComponent::StateIndex(std::uint32_t index,const std::string& name)const {
    const auto& layer=_ControllerData->Layers[index];if(name.empty())return int(layer.DefaultState);
    for(std::size_t i=0;i<layer.States.size();++i)if(layer.States[i].Name==name)return int(i);return -1;
}
std::uint32_t AnimatorComponent::GetLayerCount() const {return const_cast<AnimatorComponent*>(this)->Ensure()?std::uint32_t(_Layers.size()):0;}
std::string AnimatorComponent::GetLayerName(std::uint32_t index) const {return const_cast<AnimatorComponent*>(this)->Ensure()&&index<_Layers.size()?_ControllerData->Layers[index].Name:std::string{};}
float AnimatorComponent::GetLayerWeight(std::uint32_t index) const {return const_cast<AnimatorComponent*>(this)->Ensure()&&index<_Layers.size()?_Layers[index].Weight:0;}
bool AnimatorComponent::SetLayerWeight(std::uint32_t index,float weight){
    if(_Owner.IsDispatchingAnimatorOperation()||!std::isfinite(weight)||weight<0||weight>1||!Ensure()||index==0||index>=_Layers.size())return false;
    const auto report=[&] {
        _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::SetLayerWeight,[&](auto& op){
            op.LayerIndex=index;op.Weight=weight;
        });
        return true;
    };
    if(_Layers[index].Weight==weight)return report();
    PlaybackEdit edit(*this);
    std::vector<std::pair<double,double>> before;for(std::uint32_t i=0;i<_Layers.size();++i)before.push_back({Duration(i,_Layers[i].Current),_Layers[i].Next>=0?Duration(i,_Layers[i].Next):0});
    ++_SignalVersion;_Layers[index].Weight=weight;_RootMotionDelta={};
    for(std::uint32_t i=0;i<_Layers.size();++i){if(before[i].first>0)_Layers[i].Time=_Layers[i].Time/before[i].first*Duration(i,_Layers[i].Current);if(before[i].second>0)_Layers[i].NextTime=_Layers[i].NextTime/before[i].second*Duration(i,_Layers[i].Next);}
    if(!ApplyPose())return false;
    edit.Accept();PlaybackChanged();return report();
}
bool AnimatorComponent::Play(const std::string& name,float normalized,std::uint32_t index){
    if(_Owner.IsDispatchingAnimatorOperation()||!std::isfinite(normalized)||normalized<0||!Ensure()||index>=_Layers.size())return false;
    const auto requested=index;
    index=SourceLayer(index);const int state=StateIndex(index,name);if(state<0){_Error="Animator state does not exist: "+name;return false;}
    const double duration=Duration(index,state);if(duration<0)return false;
    std::vector<TransformPose> checked;if(!StatePose(index,state,normalized*duration,checked))return false;
    PlaybackEdit edit(*this,true);
    ++_SignalVersion;for(std::uint32_t i=0;i<_Layers.size();++i)if(SourceLayer(i)==index)ExitStates(i);auto& layer=_Layers[index];layer.Current=state;layer.Next=-1;layer.Time=normalized*duration;
    _Playing=true;_Stopped=false;layer.Frozen=false;_Error.clear();
    SynchronizeLayers(index);
    if(!ApplyPose()){_Playing=false;return false;}
    edit.Accept();EnterState(index,layer.Current);PlaybackChanged();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::Play,[&](auto& op){
        op.Name=name;op.LayerIndex=requested;op.NormalizedTime=normalized;
    });
    return true;
}
void AnimatorComponent::Pause(){
    if(_Owner.IsDispatchingAnimatorOperation())return;
    _Playing=false;_Stopped=true;_ClipPlayback.Playing=false;_RootMotionDelta={};++_SignalVersion;PlaybackChanged();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::Pause);
}
void AnimatorComponent::Resume(){
    if(_Owner.IsDispatchingAnimatorOperation())return;
    StopClipInternal();
    if(!Ensure())return;
    _Playing=true;_Stopped=false;PlaybackChanged();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::Resume);
}
void AnimatorComponent::Stop(){
    if(_Owner.IsDispatchingAnimatorOperation())return;
    StopInternal();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::Stop);
}
void AnimatorComponent::StopInternal(){
    _ClipPlayback={};
    // Direct playback can observe a resource revision while the Controller is
    // frozen. Its old immutable definitions have then been invalidated.
    if(_Generation!=Owner().GetAnimationResources().GetGeneration()){
        _Layers.clear();_ControllerData=nullptr;_SkeletonData=nullptr;_AvatarData=nullptr;_Generation=0;
    }
    for(auto& goal:_IKGoals)goal={};_LookAt={};
    ++_SignalVersion;for(std::uint32_t i=0;i<_Layers.size();++i){ExitStates(i);auto& layer=_Layers[i];layer.Time=0;layer.Next=-1;layer.Frozen=false;}
    _Playing=false;_Stopped=true;ClearPoses();if(_Joints)RefreshJointPose();PlaybackChanged();
}
bool AnimatorComponent::Seek(float seconds,std::uint32_t index){
    if(_Owner.IsDispatchingAnimatorOperation()||!std::isfinite(seconds)||seconds<0||!Ensure()||index>=_Layers.size())return false;
    const auto requested=index;
    PlaybackEdit edit(*this);
    index=SourceLayer(index);++_SignalVersion;_RootMotionDelta={};
    // Seeking abandons the transition silently. SynchronizeLayers normally
    // queues enter/exit markers, which would replay gameplay on a scrub.
    const int current=_Layers[index].Current;
    for(std::uint32_t i=0;i<_Layers.size();++i)if(SourceLayer(i)==index){
        auto& layer=_Layers[i];layer.Current=current;layer.Time=seconds;
        layer.Next=-1;layer.NextTime=0;layer.Frozen=false;
        layer.TransitionElapsed=layer.TransitionSeconds=0;
        layer.StartMarkers.clear();layer.EnteredStates.clear();layer.EnteredStates.insert(current);
    }
    if(!ApplyPose())return false;
    edit.Accept();PlaybackChanged();
    _Owner.ReportAnimatorOperation(*this,AnimatorOperationKind::Seek,[&](auto& op){op.Seconds=seconds;op.LayerIndex=requested;});
    return true;
}
AnimatorPlaybackState AnimatorComponent::GetPlaybackState(std::uint32_t index)const{
    AnimatorPlaybackState result;
    if(!const_cast<AnimatorComponent*>(this)->Ensure()||index>=_Layers.size())return result;
    const auto& layer=_Layers[index];
    const auto source=SourceLayer(index);
    const auto& states=_ControllerData->Layers[source].States;
    result.LayerIndex=index;result.LayerWeight=layer.Weight;
    result.Playing=_Playing;result.Stopped=!_Playing&&!_ControllerPublished;
    result.MorphLayout=CaptureMorphLayout();
    result.Speed=_Speed;result.AnimatorLoop=_Loop;
    if(index==0)for(const auto& p:_ControllerData->Parameters)
        result.Parameters.push_back({p.Name,p.Type,_Parameters.at(p.Name)});
    if(layer.Current>=0) {
        const auto& current=states[layer.Current];
        result.CurrentState=current.Name;result.Time=float(layer.Time);
        result.StateSpeed=current.Speed;result.Loop=current.Loop&&_Loop;
        const auto duration=const_cast<AnimatorComponent*>(this)->Duration(index,layer.Current);
        if(duration>0){result.Duration=float(duration);result.NormalizedTime=float(layer.Time/duration);}
    }
    if(layer.Next>=0) {
        const auto& next=states[layer.Next];
        result.NextState=next.Name;result.NextTime=float(layer.NextTime);
        result.NextStateSpeed=next.Speed;result.NextLoop=next.Loop&&_Loop;
        const auto duration=const_cast<AnimatorComponent*>(this)->Duration(index,layer.Next);
        if(duration>0){result.NextDuration=float(duration);result.NextNormalizedTime=float(layer.NextTime/duration);}
        result.TransitionSeconds=layer.TransitionSeconds;result.TransitionElapsed=layer.TransitionElapsed;
        if(layer.Frozen)for(std::uint32_t i=0;i<_Layers.size();++i)if(SourceLayer(i)==source) {
            const auto& item=_Layers[i];
            result.FrozenLayers.push_back({i,item.FrozenPose,item.FrozenCoverage,item.FrozenMorphs});
        }
        if(layer.TransitionSeconds>0)result.TransitionWeight=std::clamp(layer.TransitionElapsed/layer.TransitionSeconds,0.f,1.f);
    }
    return result;
}
}
