#pragma once
#include "MeshRendererComponent.h"
#include "Api/RuntimeResourceApi.h"
#include "Api/RuntimeMorphDriver.h"
#include <map>
#include <memory>

namespace GRuntime {
class Runtime;
class IScene;
struct MeshLayout {
    ResourceReference Resource;
    std::uint64_t Version = 0;
    std::uint32_t MaterialSlots = 0;
    std::vector<MorphChannelInfo> Channels;
    std::vector<SkinBinding> Bones;
    bool HasTangents = false;
};
struct MaterialLayout {
    ResourceReference Resource;
    std::uint64_t Version = 0, ShaderVersion = 0;
    MaterialRenderData Material;
    std::vector<ShaderUniformMember> Members;
    std::vector<std::string> Textures;
    bool NeedsTangent = false;
};
// Only used by consumers that request a layout or write an override. No
// vertex bytes, shader programs or texture pixels survive resource probing.
struct AppearanceResources {
    using Key = std::pair<std::string,std::uint64_t>;
    std::map<Key,std::weak_ptr<const MeshLayout>> Meshes;
    std::map<Key,std::weak_ptr<const MaterialLayout>> Materials;
    IRuntimeResourceProvider* Provider = nullptr;
    std::uint64_t Generation = 0;
    std::shared_ptr<const MeshLayout> GetMesh(const ResourceReference&,std::string&);
    std::shared_ptr<const MaterialLayout> GetMaterial(const ResourceReference&,std::string&);
};
struct AnimatedMorph {
    std::uint64_t Animator = 0;
    MorphAnimationValue Operation;
    bool operator==(const AnimatedMorph&) const = default;
};
struct BoundTexture {
    ResourceReference Resource;
    std::uint64_t ProviderGeneration = 0, Revision = 0;
    bool SRGB = false;
};
struct RendererAppearance {
    using Weights = std::vector<MorphWeight>;
    using Values = std::vector<MaterialOverride>;
    std::uint64_t Generation = 0, Layout = 0;
    std::shared_ptr<const MeshLayout> Mesh;
    RendererDefaults Defaults;
    Weights Base, Live;
    std::vector<AnimatedMorph> Animation;
    std::shared_ptr<const MorphDriverSet> Drivers;
    Weights DriverParameters, DriverCorrections, DriverScratch;
    Values Overrides;
    std::map<std::uint32_t,std::shared_ptr<const MaterialLayout>> Slots;
    std::vector<BoundTexture> Textures;
    RendererAppearanceSnapshot Snapshot;
    std::string Error;

    bool MatchesMesh(const AppearanceResources&,const ResourceReference&) const;
    bool BindMesh(AppearanceResources&,const ResourceReference&,bool preserve);
    const MorphChannelInfo* Channel(MorphChannelID) const;
    bool CheckWeights(std::span<const MorphWeight>);
    bool CheckMaterials(AppearanceResources&,std::span<const ResourceReference>,std::span<const MaterialOverride>);
    void PruneBindings();
    void ClearDrivers();
    bool PrepareDrivers(Runtime&,IScene&,const MorphDriverSet* replacement,std::string& error);
    bool CheckDriverChannels(std::string& error) const;
    bool EvaluateDrivers(Runtime&,IScene&,std::string& error,bool* changed=nullptr);
    double AnimatedWeight(const MorphChannelInfo&,float base) const;
    float Weight(const MorphChannelInfo&,MorphSource) const;
    bool Compose();
    void InvalidateMesh();
};
}
