#include "MeshComponent.h"
#include "MeshRendererComponent.h"
#include "SkinnedMeshRendererComponent.h"
#include "ComponentFactory.h"

namespace GRuntime {
MeshComponent::MeshComponent(IGameObject* owner)
    : BuiltinComponent<IMeshComponent>(owner, "GRuntime.Mesh") {}
void MeshComponent::SetMesh(const ResourceReference& value) {
    if (_Mesh == value) return;
    const bool replacing=!_Mesh.Guid.empty();
    _Mesh = value;
    _Bounds={};
    // Components can be restored in either order. A first binding must not
    // erase the previously decoded renderer's authored weights.
    if (replacing) {
        if (auto* renderer=dynamic_cast<MeshRendererComponent*>(_GameObject->GetComponent<IMeshRendererComponent>()))
            renderer->OnMeshChanged();
        if (auto* skin=dynamic_cast<SkinnedMeshRendererComponent*>(_GameObject->GetComponent<ISkinnedMeshRendererComponent>()))
            skin->OnMeshChanged();
    }
    NotifyComponentChanged(_GameObject, this);
}
}
