#pragma once
#include "BuiltinComponent.h"

namespace GRuntime {
class TerrainVegetationComponent final : public BuiltinComponent<ITerrainVegetationComponent> {
public:
    explicit TerrainVegetationComponent(IGameObject* owner)
        : BuiltinComponent(owner, "GRuntime.TerrainVegetation") {}
    const TerrainVegetationData& GetData() const override { return _Data; }
    bool SetData(const TerrainVegetationData&, std::string& error) override;
private:
    TerrainVegetationData _Data;
};
}
