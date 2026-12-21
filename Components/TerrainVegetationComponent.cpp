#include "TerrainVegetationComponent.h"
#include "ComponentFactory.h"
#include "RuntimeTerrainVegetationValidation.h"
#include <new>

namespace GRuntime {
bool TerrainVegetationComponent::SetData(const TerrainVegetationData& data, std::string& error) {
    try {
        if (!ValidateTerrainVegetationData(data, error)) return false;
        TerrainVegetationData replacement(data);
        _Data = std::move(replacement);
    } catch (const std::bad_alloc&) {
        error = "Cannot allocate terrain vegetation group";
        return false;
    }
    NotifyComponentChanged(_GameObject, this);
    return true;
}
}
