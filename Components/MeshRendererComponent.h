#pragma once
#include "BuiltinComponent.h"
#include <memory>
#include <vector>

namespace GRuntime {
struct MorphAnimationValue {
    MorphChannelID Channel = 0;
    double BaseFactor = 1, Offset = 0;
    bool operator==(const MorphAnimationValue&) const = default;
};
struct RendererAppearance;
struct RendererCandidate;
class MeshRendererComponent final : public BuiltinComponent<IMeshRendererComponent> {
public:
    explicit MeshRendererComponent(IGameObject* owner);
    ~MeshRendererComponent() override;
    std::size_t GetMaterialCount() const override { return _Materials.size(); }
    ResourceReference GetMaterial(std::size_t slot) const override;
    const std::vector<ResourceReference>& GetMaterialBindings() const { return _Materials; }
    bool SetMaterial(std::size_t slot, const ResourceReference& material) override;
    bool SetMaterials(const std::vector<ResourceReference>& materials) override;
    void SetVisible(bool value) override;
    bool IsVisible() const override { return _Visible; }
    ShadowCastingMode GetShadowCastingMode() const override { return _ShadowCastingMode; }
    bool SetShadowCastingMode(ShadowCastingMode mode) override;
    bool GetReceiveShadows() const override { return _ReceiveShadows; }
    void SetReceiveShadows(bool enabled) override;
    std::span<const MorphChannelInfo> GetMorphLayout() const override;
    bool ResolveMorph(MorphChannelID, MorphHandle&) const override;
    bool ReadMorphWeight(MorphHandle, MorphSource, float&) const override;
    bool ApplyMorphWeights(MorphLayer, std::span<const MorphWrite>) override;
    bool ClearMorphWeights(MorphLayer) override;
    bool ApplyMaterialOverrides(std::span<const MaterialOverride>) override;
    bool ClearMaterialOverrides(std::uint32_t, std::string_view name = {}) override;
    RendererDefaults GetAppearanceDefaults() const override;
    bool SetAppearanceDefaults(const RendererDefaults&) override;
    const RendererAppearanceSnapshot* GetAppearanceSnapshot() const override;
    std::string GetAppearanceError() const override;
    const SurfaceBinding* GetSurfaceBinding() const override;
    bool SetSurfaceBinding(const SurfaceBinding* binding, std::string& error) override;
    const MorphDriverSet* GetMorphDrivers() const override;
    bool SetMorphDrivers(const MorphDriverSet* drivers, std::string& error) override;
    bool SetMorphDriverParameter(std::uint64_t id, float value) override;
    bool EvaluateMorphDrivers(std::string& error) override;
    void ClearMeshDependencies();
    bool ValidateMorphAnimation(std::uint64_t animatorID, std::span<const MorphAnimationValue>, std::string&);
    void CommitMorphAnimation(std::uint64_t animatorID, std::span<const MorphAnimationValue>);
    void ClearMorphAnimation(std::uint64_t animatorID);
    void OnMeshChanged();

private:
    friend class Runtime;
    friend class Scene;
    friend struct RendererCandidate;
    mutable std::unique_ptr<RendererAppearance> _Appearance;
    std::unique_ptr<SurfaceBinding> _Surface;
    bool _EvaluatingMorphDrivers = false;
    RendererAppearance* AccessAppearance(bool layout) const;
    void MaterialBindingChanged(std::size_t slot);
    void PublishAppearance(bool authored = false);
    std::vector<ResourceReference> _Materials;
    ShadowCastingMode _ShadowCastingMode = ShadowCastingMode::On;
    bool _Visible = true;
    bool _ReceiveShadows = true;
};
}
