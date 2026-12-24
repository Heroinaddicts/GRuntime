#include "GRuntime.h"
#include <algorithm>

namespace GRuntime {
bool Runtime::RegisterAnimatorOperationObserver(IRuntimeAnimatorOperationObserver* observer) {
    if(!IsOwnerThread()||_ShuttingDown||!observer||
       std::find(_AnimatorObservers.begin(),_AnimatorObservers.end(),observer)!=_AnimatorObservers.end())return false;
    try {_AnimatorObservers.push_back(observer);}
    catch(...) {return false;}
    return true;
}

void Runtime::UnregisterAnimatorOperationObserver(IRuntimeAnimatorOperationObserver* observer) {
    if(!IsOwnerThread()||!observer)return;
    const auto found=std::find(_AnimatorObservers.begin(),_AnimatorObservers.end(),observer);
    if(found==_AnimatorObservers.end())return;
    if(_DispatchingAnimatorOperation)*found=nullptr;
    else _AnimatorObservers.erase(found);
}

void Runtime::DispatchAnimatorOperation(const AnimatorOperation& operation) {
    RuntimeOperation scope(*this);
    _DispatchingAnimatorOperation=true;
    // A callback may unsubscribe, then subscribe at the same address. New
    // entries start on the next operation. Never retain a vector iterator.
    const auto count=_AnimatorObservers.size();
    for(std::size_t i=0;i<count;++i) {
        if(auto* observer=_AnimatorObservers[i]) {
            try {observer->OnAnimatorOperation(operation);}
            catch(...) {} // Do not let a tool suppress subsequent observers.
        }
    }
    _DispatchingAnimatorOperation=false;
    std::erase(_AnimatorObservers,nullptr);
}
}
