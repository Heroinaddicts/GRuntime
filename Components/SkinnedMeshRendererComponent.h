#pragma once
#include "BuiltinComponent.h"
#include "Api/Math/Bounds.h"
namespace GRuntime {
class GameObjectState;

class SkinnedMeshRendererComponent final : public BuiltinComponent<ISkinnedMeshRendererComponent> {
public:
    explicit SkinnedMeshRendererComponent(IGameObject*);
    std::uint64_t GetAnimatorObjectID() const override {return _AnimatorID;}
    bool SetAnimatorObjectID(std::uint64_t) override;
    bool SetBoneRemap(std::span<const BoneRemap>) override;
    std::span<const BoneRemap> GetBoneRemap() const override {return _Remap;}
    void OnMeshChanged();
    bool SetSkinPose(std::span<const Mat4>) override;
    bool GetSkinMatrices(const std::vector<SkinBinding>&,std::vector<Mat4>&,std::string&) const override;
    bool GetPresentationSkinMatrices(const std::vector<SkinBinding>&,std::vector<Mat4>&,std::string&) const;
private:
    friend class Renderer;
    friend class Scene;
    friend struct RendererCandidate;
    std::vector<BoneRemap> _Remap;
    bool BuildSkinMatrices(const std::vector<SkinBinding>&,std::vector<Mat4>&,std::string&,bool presentation) const;
    GameObjectState* const _OwnerState;
    std::uint64_t _AnimatorID=0;
    std::vector<Mat4> _SkinPose;
    std::uint64_t _SkinPoseRevision=0;
    std::uint64_t _SkinBoundsMeshIdentity=0;
    Bounds _SkinPoseBounds;
};
}
