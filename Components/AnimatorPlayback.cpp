#include "AnimatorComponent.h"
#include "GameObject.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace GRuntime {
void AnimatorComponent::PlaybackChanged() {
    auto& state=dynamic_cast<ObjectAccess*>(_GameObject)->State();
    if(state.HasPropertyObservers)state.Owner.MarkObjectPropertiesChanged(state.ID,RuntimePropertyChange::AnimationPlayback);
}
void AnimatorComponent::Replayed(std::uint32_t index) {
    _Layers[index].ReplaySequence=++_ReplaySequence;
    PlaybackChanged();
}

bool AnimatorComponent::RestoreClipPlaybackState(const AnimationClipPlaybackState& state) {
    if(!Owner().IsOwnerThread()||_DispatchIK)return false;
    if(!state.Active){StopClip();return true;}
    if(state.Clip.Guid.empty()||!state.Clip.LocalID||!std::isfinite(state.Time)||state.Time<0||
       !std::isfinite(state.Speed)||state.Speed<0) {
        _Error="Invalid direct clip playback state";return false;
    }
    auto candidate=state;
    if(!ApplyClipPlayback(candidate))return false;
    _ClipPlayback=std::move(candidate);
    _Playing=false;_Stopped=true;_ReplaySequence=std::max(_ReplaySequence,state.ReplaySequence);
    ++_SignalVersion;PlaybackChanged();return true;
}

bool AnimatorComponent::RestorePlaybackState(const AnimatorPlaybackState& state) {
    if(!Owner().IsOwnerThread()||_DispatchIK||!Ensure())return false;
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
        layer.ReplaySequence=state.ReplaySequence;layer.Frozen=false;
        layer.StartMarkers.clear();layer.EnteredStates.clear();layer.EnteredStates.insert(current);
        if(next>=0)layer.EnteredStates.insert(next);
    }
    if(!state.Stopped&&!ApplyPose()) {
        auto failure=_Error;
        _Parameters.swap(parameters);_Layers.swap(previous);_Loop=previousLoop;_ClipPlayback=previousClip;
        if(_ClipPlayback.Active)ApplyClipPlayback(_ClipPlayback);
        else if(!_Pose.empty()||_Playing)ApplyPose();
        _Error=std::move(failure);return false;
    }
    if(state.Stopped)ClearPoses();
    _Speed=state.Speed;_Playing=state.Playing;_Stopped=!state.Playing;
    _ReplaySequence=std::max(_ReplaySequence,state.ReplaySequence);
    _RootMotionDelta={};_AccumulatedMotion={};_Error.clear();++_SignalVersion;PlaybackChanged();
    return true;
}
}
