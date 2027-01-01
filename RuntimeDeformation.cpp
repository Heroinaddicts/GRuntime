#include "Scene.h"
#include "Components/RendererAppearance.h"
#include "Components/ComponentFactory.h"
#include "Api/RuntimeRenderChanges.h"

namespace GRuntime {
std::uint64_t Runtime::GetResourceProviderGeneration() {
    if (!IsOwnerThread() || IsShuttingDown() || !GetResourceProvider()) return 0;
    return AppearanceCache().Generation;
}

const SurfaceBinding* MeshRendererComponent::GetSurfaceBinding() const {
    const auto& state=dynamic_cast<ObjectAccess&>(*_GameObject).State();
    return state.Owner.IsOwnerThread() && state.Owner.IsUsable(&state) ? _Surface.get() : nullptr;
}

bool MeshRendererComponent::SetSurfaceBinding(const SurfaceBinding* binding,std::string& error) {
    const auto& state=dynamic_cast<ObjectAccess&>(*_GameObject).State();
    if (!state.Owner.IsOwnerThread() || !state.Owner.IsInScene(&state)) {
        error="Surface binding requires a live renderer on the owner thread";
        return false;
    }
    RuntimeOperation operation(state.Owner);
    RenderChangeSet change;
    auto& part=change.Parts.emplace_back();
    part.ObjectID=state.ID;
    part.Surface=binding ? *binding : SurfaceBinding{};
    return state.SceneOwner->ApplyRenderChanges(change,error);
}

void MeshRendererComponent::ClearMeshDependencies() {
    auto& state=dynamic_cast<ObjectAccess&>(*_GameObject).State();
    state.Owner.ForgetMeshLinks(state.ID,_Surface.get());
    _Surface.reset();
}

void Runtime::ForgetMeshLinks(std::uint64_t id,const SurfaceBinding* oldBinding) {
    if (!_Deformations || _ShuttingDown) return;
    auto& index=*_Deformations;
    index.Drivers.erase(id);
    if (oldBinding) {
        auto previous=index.Followers.find(oldBinding->SourceObjectID);
        if (previous!=index.Followers.end()) {
            previous->second.erase(id);
            if (previous->second.empty()) index.Followers.erase(previous);
        }
    }
    // Direct SetMesh and component removal have no paired replacement.
    // Release links even for hidden or detached objects before an ID can
    // resolve to another component. Batched swaps were checked as a unit.
    auto outgoing=index.Followers.extract(id);
    if (outgoing.empty()) return;
    for (const auto target:outgoing.mapped()) {
        auto* node=Find(target);
        if (!node || node->Destroying) continue;
        auto* renderer=dynamic_cast<MeshRendererComponent*>(node->Object->GetComponent<IMeshRendererComponent>());
        if (!renderer || !renderer->_Surface || renderer->_Surface->SourceObjectID!=id) continue;
        renderer->_Surface.reset();
        NotifyComponentChanged(node->Object,renderer,true);
    }
}

void Runtime::ForgetDriverAnimator(std::uint64_t id) {
    if (!_Deformations || _ShuttingDown) return;
    auto& drivers=_Deformations->Drivers;
    for (auto it=drivers.begin();it!=drivers.end();) {
        if (it->second!=id) {++it;continue;}
        auto* node=Find(it->first);
        it=drivers.erase(it);
        if (!node || node->Destroying) continue;
        auto* renderer=dynamic_cast<MeshRendererComponent*>(node->Object->GetComponent<IMeshRendererComponent>());
        if (!renderer || !renderer->_Appearance) continue;
        auto& appearance=*renderer->_Appearance;
        appearance.ClearDrivers();
        appearance.Compose();
        if (node->SceneOwner) NotifyComponentChanged(node->Object,renderer,true);
    }
}

void Runtime::EvaluateMorphDrivers() {
    // Animation and LateUpdate have finished. Work only on registered
    // renderers. Re-resolve each stable ID so no pointer survives a callback.
    auto& drivers=_Deformations->Drivers;
    std::string error;
    for (auto it=drivers.begin();it!=drivers.end();) {
        const auto id=it->first;
        auto* node=Find(id);
        if (IsInScene(node) && node->SceneOwner->IsSimulationEnabled() && node->IsActiveInHierarchy()) {
            auto* renderer=node->Object->GetComponent<IMeshRendererComponent>();
            if (renderer) renderer->EvaluateMorphDrivers(error);
        }
        it=drivers.upper_bound(id);
    }
}
}
