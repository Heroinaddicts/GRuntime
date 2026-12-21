#include "GRuntime.h"
#include "../Tools/FrameTiming.h"
#include <exception>
#include <limits>

namespace GRuntime {
bool Runtime::RegisterFixedStepListener(IFixedStepListener* listener) {
    if(!IsOwnerThread()||!listener||_ShuttingDown||
       _NextFixedStepListener==std::numeric_limits<std::uint64_t>::max())return false;
    for(const auto& entry:_FixedStepListeners)if(entry.second==listener)return false;
    _FixedStepListeners.emplace(++_NextFixedStepListener,listener);
    return true;
}
void Runtime::UnregisterFixedStepListener(IFixedStepListener* listener) {
    if(!IsOwnerThread()||!listener)return;
    for(auto it=_FixedStepListeners.begin();it!=_FixedStepListeners.end();++it)
        if(it->second==listener) {_FixedStepListeners.erase(it);return;}
}
void Runtime::ReportFixedStepError(const char* phase,const char* reason) noexcept {
    _FixedStepFailed=true;
    if(_Listeners.empty())return;
    try {
        SceneNodeEvent event;
        event.Type=SceneNodeEventType::OperationFailed;
        event.ComponentType="GRuntime.FixedStep";
        event.Error=std::string(phase)+" step "+std::to_string(_FixedStepSequence)+": "+reason;
        _Events.push_back({++_EventSequence,std::move(event)});
    }catch(...) {}
}
void Runtime::DispatchFixedStep(const FixedStepEvent& event,std::uint64_t lastListener,bool after) noexcept {
    if(_FixedStepListeners.empty())return;
    RuntimeOperation operation(*this);
    const auto* phase=after?"OnAfterFixedStep":"OnBeforeFixedStep";
    std::uint64_t previous=0;
    while(previous<lastListener) {
        // Never cache the next pointer. Removing and registering even the same
        // address creates a new ID outside the cutoff shared by both phases.
        const auto next=_FixedStepListeners.upper_bound(previous);
        if(next==_FixedStepListeners.end()||next->first>lastListener)break;
        previous=next->first;
        auto* listener=next->second;
        const auto depth=_ConstructionDepth;
        try {
            if(after)listener->OnAfterFixedStep(event);
            else listener->OnBeforeFixedStep(event);
        }catch(const std::exception& exception) {ReportFixedStepError(phase,exception.what());}
         catch(...) {ReportFixedStepError(phase,"listener threw an exception");}
        if(_ConstructionDepth!=depth) {
            _ConstructionDepth=depth;
            ReportFixedStepError(phase,"listener left an unbalanced object construction scope");
        }
    }
}
void Runtime::TickFixedStep(std::vector<FrameComponent>& batch,float delta) {
    const auto lastListener=_NextFixedStepListener;
    FixedStepEvent event{++_FixedStepSequence,delta,false};
    // Script and module bridges catch user exceptions locally. Record failures
    // independently of whether anyone consumes their queued diagnostics.
    _FixedStepFailed=false;
    DispatchFixedStep(event,lastListener,false);
    try {
        {
            GAMESPROUT_FRAME_SCOPE(Runtime, "simulation/fixed_callbacks");
            TickGameModulePhase(FixedTick,delta);
            TickComponentPhase(batch,FixedTick,delta);
        }
        if(!_ConstructionDepth) {
            GAMESPROUT_FRAME_SCOPE(Runtime, "simulation/physics");
            const bool stepped=StepPhysics(delta);
            event.Success=stepped&&!_FixedStepFailed&&!_ConstructionDepth;
        }
    }catch(...) {
        // Preserve the existing propagation of unexpected engine/provider
        // exceptions, but always close a step which listeners have observed.
        event.Success=false;
        DispatchFixedStep(event,lastListener,true);
        throw;
    }
    DispatchFixedStep(event,lastListener,true);
}
}
