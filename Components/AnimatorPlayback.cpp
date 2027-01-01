#include "AnimatorComponent.h"
#include "GameObject.h"
#include "RuntimeMath.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace GRuntime {
AnimatorComponent::PlaybackEdit::PlaybackEdit(AnimatorComponent& animator,bool replacePreview)
    :Animator(animator),Playing(animator._Playing),Stopped(animator._Stopped),Motion(animator._RootMotionDelta) {
    if(!animator._MorphBindings.empty()||animator._Joints||animator._ClipPlayback.Active)
        Previous=animator._Layers;
    if(replacePreview&&animator._ClipPlayback.Active){
        Preview=std::move(animator._ClipPlayback);
        animator._ClipPlayback={};
        ++animator._SignalVersion;
    }
}
AnimatorComponent::PlaybackEdit::~PlaybackEdit(){
    if(Accepted||Previous.empty())return;
    Animator._Layers.swap(Previous);
    if(Preview.Active)Animator._ClipPlayback=std::move(Preview);
    Animator._Playing=Playing;Animator._Stopped=Stopped;
    Animator._RootMotionDelta=Motion;
    ++Animator._SignalVersion; // discard markers queued by the rejected edit
}
void AnimatorComponent::PlaybackEdit::Accept(){
    if(Preview.Active){Animator._ClipMorphs.clear();Animator._MorphPreview=false;}
    Accepted=true;
}

void AnimatorComponent::PlaybackChanged() {
    auto& state=dynamic_cast<ObjectAccess*>(_GameObject)->State();
    if(state.HasPropertyObservers)state.Owner.MarkObjectPropertiesChanged(state.ID,RuntimePropertyChange::AnimationPlayback);
}

bool AnimatorComponent::RestoreClipPlaybackState(const AnimationClipPlaybackState& state) {
    if(!Owner().IsOwnerThread()||_DispatchIK||Owner().IsDispatchingAnimatorOperation())return false;
    if(!state.Active){StopClipInternal();return true;}
    if((state.MorphLayout.BindingRevision||!state.MorphLayout.Outputs.empty())&&state.MorphLayout!=CaptureMorphLayout()){
        _Error="Stale direct clip morph binding layout";return false;
    }
    if(state.Clip.Guid.empty()||!state.Clip.LocalID||!std::isfinite(state.Time)||state.Time<0||
       !std::isfinite(state.Speed)||state.Speed<0) {
        _Error="Invalid direct clip playback state";return false;
    }
    auto candidate=state;
    if(!ApplyClipPlayback(candidate))return false;
    _ClipPlayback=std::move(candidate);
    _Playing=false;_Stopped=true;
    ++_SignalVersion;PlaybackChanged();return true;
}

bool AnimatorComponent::RestorePlaybackState(const AnimatorPlaybackState& state) {
    if(!Owner().IsOwnerThread()||_DispatchIK||Owner().IsDispatchingAnimatorOperation()||!Ensure())return false;
    const auto index=state.LayerIndex;
    const auto valid=[](float value){return std::isfinite(value)&&value>=0;};
    if(index>=_Layers.size()||!valid(state.Speed)||!valid(state.Time)||!valid(state.LayerWeight)||
       state.LayerWeight>1||(!index&&state.LayerWeight!=1)||state.CurrentState.empty()||
       !valid(state.NextTime)||!valid(state.TransitionSeconds)||!valid(state.TransitionElapsed)||
       (state.Stopped&&state.Playing)||state.TransitionElapsed>state.TransitionSeconds||
       (state.NextState.empty()!=(state.TransitionSeconds==0))) {
        _Error="Invalid Animator playback state";return false;
    }
    const auto source=SourceLayer(index);
    if(state.MorphLayout!=CaptureMorphLayout()){
        _Error="Stale Animator morph binding layout";return false;
    }
    if(!state.FrozenLayers.empty()){
        std::size_t expected=0;
        for(std::uint32_t i=0;i<_Layers.size();++i)if(SourceLayer(i)==source) {
            if(expected>=state.FrozenLayers.size()||state.FrozenLayers[expected++].LayerIndex!=i) {
                _Error="Incomplete frozen layer group";return false;
            }
        }
        if(expected!=state.FrozenLayers.size()||state.NextState.empty()||state.Stopped) {
            _Error="Invalid frozen transition group";return false;
        }
        for(const auto& item:state.FrozenLayers) {
            if(item.Pose.size()!=_SkeletonData->Nodes.size()||item.Coverage.size()!=item.Pose.size()) {
                _Error="Invalid frozen pose dimensions";return false;
            }
            for(std::size_t i=0;i<item.Pose.size();++i) {
                const auto& pose=item.Pose[i];Quaternion normalized;
                if(!RuntimeMath::IsFinite(pose.Position)||!RuntimeMath::IsFinite(pose.Scale)||!pose.Rotation.TryNormalize(normalized)||
                   !std::isfinite(item.Coverage[i])||item.Coverage[i]<0||item.Coverage[i]>1) {
                    _Error="Invalid frozen Animator transform";return false;
                }
            }
            std::set<std::pair<std::string_view,MorphChannelID>> keys;
            for(const auto& value:item.Morphs)
                if(value.Target.empty()||value.Target.find('\0')!=std::string::npos||!value.Channel||
                   !keys.emplace(value.Target,value.Channel).second||
                   !std::isfinite(value.Offset)||!std::isfinite(value.AbsoluteCoverage)||
                   value.AbsoluteCoverage<0||value.AbsoluteCoverage>1) {
                    _Error="Invalid frozen Animator morph";return false;
                }
        }
    }
    const int current=StateIndex(source,state.CurrentState);
    const int next=state.NextState.empty()?-1:StateIndex(source,state.NextState);
    if(current<0||(!state.NextState.empty()&&next<0)){
        _Error="Animator state does not exist in this layer";return false;
    }
    const auto& definitions=_ControllerData->Parameters;
    if(state.Parameters.size()!=(index==0?definitions.size():0)) {
        _Error="Animator parameter count differs from controller";return false;
    }
    auto parameters=_Parameters;
    for(std::size_t i=0;i<state.Parameters.size();++i) {
        const auto& p=state.Parameters[i];
        const auto v=p.Value;
        if(p.Name!=definitions[i].Name||p.Type!=definitions[i].Type||!std::isfinite(v)||
           (p.Type==AnimatorParameterType::Float&&std::abs(v)>std::numeric_limits<float>::max())||
           (p.Type==AnimatorParameterType::Int&&(std::trunc(v)!=v||v<INT32_MIN||v>INT32_MAX))||
           ((p.Type==AnimatorParameterType::Bool||p.Type==AnimatorParameterType::Trigger)&&v!=0&&v!=1)) {
            _Error="Invalid Animator parameter: "+p.Name;return false;
        }
        parameters[p.Name]=v;
    }
    // Stage clocks without calling Play/Seek or SynchronizeLayers. These
    // normally enqueue enter/exit markers, which a restored clock must not do.
    auto previous=_Layers;
    const auto previousClip=_ClipPlayback;
    const auto previousLoop=_Loop;
    _Loop=state.AnimatorLoop;_ClipPlayback={};_Parameters.swap(parameters);
    _Layers[index].Weight=state.LayerWeight;
    for(std::uint32_t i=0;i<_Layers.size();++i)if(SourceLayer(i)==source) {
        auto& layer=_Layers[i];
        layer.Current=current;layer.Next=next;layer.Time=state.Time;layer.NextTime=state.NextTime;
        layer.TransitionSeconds=state.TransitionSeconds;layer.TransitionElapsed=state.TransitionElapsed;
        layer.Frozen=false;
        layer.StartMarkers.clear();layer.EnteredStates.clear();layer.EnteredStates.insert(current);
        if(next>=0)layer.EnteredStates.insert(next);
    }
    for(const auto& item:state.FrozenLayers) {
        auto& layer=_Layers[item.LayerIndex];
        layer.Frozen=true;layer.FrozenPose=item.Pose;layer.FrozenCoverage=item.Coverage;layer.FrozenMorphs=item.Morphs;
    }
    bool validPose=true;
    if(!state.Stopped)validPose=ApplyPose();
    else if(_Joints&&!_Joints->Adjustments.empty()){
        // A stopped snapshot will publish the sparse reference adjustment.
        // Check it before releasing the previously valid body and expression.
        std::vector<TransformPose> previousSample;
        previousSample.swap(_Pose);
        validPose=EvaluateJointBatch(_Joints->Adjustments,false);
        previousSample.swap(_Pose);
    }
    if(!validPose) {
        auto failure=_Error;
        _Parameters.swap(parameters);_Layers.swap(previous);_Loop=previousLoop;_ClipPlayback=previousClip;
        _Error=std::move(failure);return false;
    }
    _ClipMorphs.clear();_MorphPreview=false;
    if(state.Stopped)ClearPoses();
    _Speed=state.Speed;_Playing=state.Playing;_Stopped=!state.Playing;
    if(state.Stopped&&_Joints&&!RefreshJointPose())return false;
    _RootMotionDelta={};_AccumulatedMotion={};_Error.clear();++_SignalVersion;PlaybackChanged();
    return true;
}
}
