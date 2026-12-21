#include "GRuntime.h"
#include "GameObject.h"
#include "Scene.h"
#include "Components/ScriptComponent.h"
#include <limits>
#include <stdexcept>
#include <utility>

namespace GRuntime {
namespace {
constexpr std::size_t MaximumScriptPosts=4096;
}

std::uint64_t Runtime::RegisterScriptLifetime(IScript* instance,ScriptComponent& owner) {
    if(_NextScriptLifetime==std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("Native script lifetimes exhausted");
    if(!_ScriptByNative.emplace(instance,&owner).second)
        throw std::logic_error("Native script instance is already registered");
    return ++_NextScriptLifetime;
}
void Runtime::EndScriptLifetime(IScript* instance,std::uint64_t lifetime) noexcept {
    _ScriptByNative.erase(instance);
    DiscardScriptPosts(lifetime);
}
void Runtime::DiscardScriptPosts(std::uint64_t lifetime) noexcept {
    if(_ScriptPosts.empty())return;
    // Destroy closures outside container operations. Their captures may release
    // other objects, cancel more posts or attempt to post from a destructor.
    const bool previous=std::exchange(_DiscardingScriptPosts,true);
    std::uint64_t last=0;
    for(;;) {
        auto entry=_ScriptPosts.upper_bound(last);
        if(entry==_ScriptPosts.end())break;
        last=entry->first;
        if(!lifetime||entry->second.Lifetime==lifetime) {
            auto discarded=_ScriptPosts.extract(entry);
        }
    }
    _DiscardingScriptPosts=previous;
}

ScriptComponent* Runtime::ResolveScriptTarget(const IScript* target,bool posting) const {
    if(!target||!_ScriptExecutionEnabled||_ShuttingDown||_DiscardingScriptPosts)return nullptr;
    // Do not dereference a caller's possibly foreign or expired borrow.
    const auto found=_ScriptByNative.find(target);
    if(found==_ScriptByNative.end())return nullptr;
    auto* script=found->second;
    const auto* node=Find(script->GetGameObject());
    if(!IsInScene(node)||!node->SceneOwner->IsSimulationEnabled()||!node->IsActiveInHierarchy()||
       !script->Lifetime()||script->GetLiveScript()!=target||!script->IsScriptTypeAvailable()||
       !script->IsDomainAllowed()||!script->HasCreatedInstance())return nullptr;
    // OnCreate may schedule a later callback. Actual delivery always requires
    // completed initialization and never resumes a gated or disabled script.
    if(!posting&&(!script->IsInitialized()||_ConstructionDepth))return nullptr;
    return script;
}

bool Runtime::InvokeScript(const IScript* target,const std::function<void(IScript&)>& invoke,std::string& error) {
    error.clear();
    if(!IsOwnerThread()||!invoke) {error="Script invocation requires a callback on the Runtime owner thread";return false;}
    auto* script=ResolveScriptTarget(target,false);
    if(!script) {error="Script invocation requires an active initialized instance in this Runtime";return false;}
    // InvokeExternal owns the structural barrier, nested dispatch context and
    // failure policy. The component may already be gone when it returns.
    const auto depth=_ConstructionDepth;
    const bool success=script->InvokeExternal([&] {
        if(ResolveScriptTarget(target,false)!=script)
            throw std::logic_error("Script became unavailable inside the lifecycle wrapper");
        invoke(*script->PeekNativeInstance());
    },&error);
    // Stopping the target (including OnRelease) and flushing structural
    // commands can run project code after the External callback has returned.
    if(_ConstructionDepth!=depth) {
        _ConstructionDepth=depth;
        if(success||error.empty())error="Script cleanup left an unbalanced object construction scope";
        return false;
    }
    if(success)error.clear();
    return success;
}
bool Runtime::PostScript(const IScript* target,std::function<void(IScript&)> invoke,std::string& error) {
    error.clear();
    if(!IsOwnerThread()||!invoke) {error="Posting requires a callback on the Runtime owner thread";return false;}
    auto* script=ResolveScriptTarget(target,true);
    if(!script) {error="Posting requires an active native instance in this Runtime";return false;}
    if(_ScriptPosts.size()>=MaximumScriptPosts||_NextScriptPost==std::numeric_limits<std::uint64_t>::max()) {
        error="Script post queue is full or sequence exhausted";return false;
    }
    try {
        _ScriptPosts.emplace(++_NextScriptPost,PostedScript{script->GetGameObject()->GetInstanceID(),
            script->GetComponentInstanceID(),script->Lifetime(),std::move(invoke)});
        return true;
    }catch(...) {error="Could not enqueue script callback";return false;}
}
void Runtime::DispatchScriptPosts(std::uint64_t through) {
    // Keep pending items in the owner queue so Stop can drop even work inside
    // this frame's snapshot. A nested post always has a later sequence.
    while(!_ScriptPosts.empty()&&_ScriptPosts.begin()->first<=through) {
        auto entry=_ScriptPosts.extract(_ScriptPosts.begin());
        const auto& post=entry.mapped();
        auto* node=Find(post.ObjectID);
        if(!IsInScene(node))continue;
        const IScript* target=nullptr;
        for(const auto& slot:node->Components)if(slot.Serial==post.ComponentID&&!slot.PendingRemove) {
            auto* script=dynamic_cast<ScriptComponent*>(slot.Pointer);
            if(script&&script->Lifetime()==post.Lifetime)target=script->GetLiveScript();
            break;
        }
        if(!target)continue;
        std::string error;
        InvokeScript(target,post.Invoke,error);
    }
}
}
