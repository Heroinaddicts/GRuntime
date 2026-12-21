#pragma once
#include "GRuntimeApi.h"
#include <array>

namespace GRuntime {
inline constexpr std::size_t MaximumTerrainVegetationInstances = 32768;
inline constexpr std::size_t MaximumTerrainVegetationParts = 256;
inline constexpr std::size_t MaximumTerrainVegetationMaterials = 1024;

// Static renderer transform relative to the coordinate system defined by one
// instance. The placement and the part together apply the source hierarchy once.
struct TerrainVegetationPart {
    ResourceReference Mesh;
    std::vector<ResourceReference> Materials;
    Mat4 LocalTransform;
    ShadowCastingMode Casting = ShadowCastingMode::On;
    bool ReceiveShadows = true;
    // Metres from the camera to the plant origin, [MinDistance, MaxDistance).
    // A zero upper bound is unlimited. Explicit ranges replace automatic LOD
    // for the whole prototype. Parts with both values zero remain visible.
    float MinDistance = 0;
    float MaxDistance = 0;
};

struct TerrainVegetationInstance {
    std::uint64_t ID = 0; // Stable within this group, independent of array order.
    Mat4 LocalTransform;
};

struct TerrainVegetationData {
    ResourceReference Source;
    std::vector<TerrainVegetationPart> Parts;
    std::vector<TerrainVegetationInstance> Instances;
    // A scene component stores either the inline group above or a Cell binding
    // with local bounds and a world-space loading radius in metres (0 = always).
    // Provider results also carry the referenced Prototype and resolved fields.
    ResourceReference Cell;
    ResourceReference Prototype;
    Vector3 BoundsMin{}, BoundsMax{};
    float StreamDistance = 0;
};

struct TerrainVegetationLODStatistics {
    // Visible plants with a reducible source, counted once per plant in the main color view.
    std::array<std::uint32_t,3> VisibleInstances{}; // Source, middle, far.
};

// Optional extension of a Runtime viewport, queried with dynamic_cast. LOD is enabled by default.
class GRUNTIME_PUBLIC_TYPE IVegetationLODView {
public:
    virtual void SetVegetationLODEnabled(bool enabled)=0;
    virtual TerrainVegetationLODStatistics GetVegetationLODStatistics() const=0;
protected:
    virtual ~IVegetationLODView()=default;
};

// One group per terrain chunk and source. The renderer composes owner world *
// instance local * part local. Numeric IDs belong to the group, never the scene.
class GRUNTIME_PUBLIC_TYPE ITerrainVegetationComponent : public IComponent {
public:
    // Main-thread borrow valid until the next successful SetData or removal.
    virtual const TerrainVegetationData& GetData() const = 0;
    // Copies the complete value atomically. Failure leaves the old group intact.
    virtual bool SetData(const TerrainVegetationData& data, std::string& error) = 0;
protected:
    using IComponent::IComponent;
};
}
