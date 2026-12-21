#pragma once
#include "RuntimeTerrainVegetationApi.h"
#include <cmath>
#include <unordered_set>

namespace GRuntime {
inline bool ValidateTerrainVegetationData(const TerrainVegetationData& data, std::string& error) {
    error.clear();
    const auto fail = [&](const char* message) { error = message; return false; };
    const auto validReference = [](const ResourceReference& reference) {
        if (reference.Guid.size() != 32 || !reference.LocalID) return false;
        bool nonzero = false;
        for (char digit : reference.Guid) {
            if (!(digit >= '0' && digit <= '9') && !(digit >= 'a' && digit <= 'f')) return false;
            nonzero |= digit != '0';
        }
        return nonzero;
    };
    if (data.Parts.size() > MaximumTerrainVegetationParts || data.Instances.size() > MaximumTerrainVegetationInstances)
        return fail("Terrain vegetation group exceeds the part or instance limit");
    const bool unbound = data.Source.Guid.empty() && !data.Source.LocalID;
    if (!data.Prototype.Guid.empty() || data.Prototype.LocalID)
        return fail("Resolved vegetation prototypes belong to the viewport, not the scene binding");
    if (!data.Cell.Guid.empty() || data.Cell.LocalID) {
        if (!validReference(data.Cell) || data.Cell.LocalID != 1)
            return fail("Vegetation Cell requires a valid GUID and LocalID 1");
        if (!unbound || !data.Parts.empty() || !data.Instances.empty())
            return fail("External vegetation cells cannot contain inline data");
        const auto& lo=data.BoundsMin;
        const auto& hi=data.BoundsMax;
        if (!RuntimeMath::IsFinite(lo) || !RuntimeMath::IsFinite(hi) ||
            lo.X>hi.X || lo.Y>hi.Y || lo.Z>hi.Z || !std::isfinite(data.StreamDistance) || data.StreamDistance<0)
            return fail("Vegetation Cell requires ordered finite bounds and a nonnegative finite StreamDistance");
        return true;
    }
    if (data.StreamDistance!=0 || data.BoundsMin.X!=0 || data.BoundsMin.Y!=0 || data.BoundsMin.Z!=0 ||
        data.BoundsMax.X!=0 || data.BoundsMax.Y!=0 || data.BoundsMax.Z!=0)
        return fail("Vegetation bounds and streaming distance require an external Cell");
    if (unbound && data.Parts.empty() && data.Instances.empty()) return true;
    if (!validReference(data.Source) || data.Parts.empty())
        return fail("Terrain vegetation needs a source and at least one mesh part");
    Mat4 inverse;
    for (const auto& part : data.Parts) {
        if (!std::isfinite(part.MinDistance) || !std::isfinite(part.MaxDistance) ||
            part.MinDistance < 0 || (part.MaxDistance != 0 && part.MaxDistance <= part.MinDistance))
            return fail("Invalid terrain vegetation part distance range (MinDistance, MaxDistance)");
        if (!validReference(part.Mesh) || !IsValidShadowCastingMode(part.Casting) ||
            !RuntimeMath::TryInverseAffine(part.LocalTransform, inverse))
            return fail("Invalid terrain vegetation mesh, shadow mode or part transform");
        if (part.Materials.size() > MaximumTerrainVegetationMaterials)
            return fail("Terrain vegetation part exceeds the material slot limit");
        for (const auto& material : part.Materials)
            if ((!material.Guid.empty() || material.LocalID) && !validReference(material))
                return fail("Invalid terrain vegetation material reference");
    }
    std::unordered_set<std::uint64_t> ids;
    ids.reserve(data.Instances.size());
    for (const auto& instance : data.Instances) {
        if (!instance.ID || !ids.insert(instance.ID).second)
            return fail("Terrain vegetation instance IDs must be nonzero and unique within the group");
        if (!RuntimeMath::TryInverseAffine(instance.LocalTransform, inverse))
            return fail("Invalid terrain vegetation instance transform");
    }
    return true;
}
}
