#pragma once
#include "GameObject.h"

namespace GRuntime {
// Callers have already checked for Mesh and MeshRenderer. During a removal
// notification the component being removed still occupies its slot.
inline bool RetainsInactiveMesh(const GameObjectState& node, std::size_t removing = 0) {
    return node.BuiltinTransform && (node.Components.size() == 3 + removing ||
        (node.Components.size() == 4 + removing && node.Object->GetComponent<ISkinnedMeshRendererComponent>()));
}
}
