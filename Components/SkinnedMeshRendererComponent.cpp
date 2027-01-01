#include "SkinnedMeshRendererComponent.h"
#include "AnimatorComponent.h"
#include "ComponentFactory.h"
#include "GameObject.h"
#include "RuntimeMath.h"
#include "Scene.h"
#include "Api/RuntimeRenderChanges.h"
#include <algorithm>
#include <cstring>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(_M_ARM64) && !defined(__clang__)
#include <arm64_neon.h>
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
namespace GRuntime {
namespace {
GameObjectState* OwnerState(IGameObject* owner) {
    const auto* access=dynamic_cast<const ObjectAccess*>(owner);
    return access?&access->State():nullptr;
}
bool IsFiniteSkinPose(std::span<const Mat4> matrices) {
#if defined(__SSE2__) || defined(_M_X64)
    const auto exponent=_mm_set1_epi32(0x7f800000);
    for(const auto& matrix:matrices) {
        const auto* values=matrix.Data;
        const auto badExponent=[&](std::size_t offset) {
            const auto bits=_mm_castps_si128(_mm_loadu_ps(values+offset));
            return _mm_cmpeq_epi32(_mm_and_si128(bits,exponent),exponent);
        };
        const auto invalid=_mm_or_si128(_mm_or_si128(badExponent(0),badExponent(4)),
            _mm_or_si128(badExponent(8),badExponent(12)));
        if(_mm_movemask_epi8(invalid))return false;
    }
    return true;
#elif (defined(_M_ARM64) && !defined(__clang__)) || (defined(__aarch64__) && defined(__ARM_NEON))
    // Removing the sign gives ordered IEEE-754 magnitudes. A maximum at
    // or above +Inf rejects every infinity and NaN, including negative NaNs.
    const auto magnitude=vdupq_n_u32(0x7fffffffu);
    const auto load=[&](const float* values) {
        return vandq_u32(vreinterpretq_u32_f32(vld1q_f32(values)),magnitude);
    };
    for(const auto& matrix:matrices) {
        const auto* p=matrix.Data;
        const auto lo=vmaxq_u32(load(p),load(p+4));
        const auto hi=vmaxq_u32(load(p+8),load(p+12));
        if(vmaxvq_u32(vmaxq_u32(lo,hi))>=0x7f800000u)return false;
    }
    return true;
#else
    return std::all_of(matrices.begin(),matrices.end(),
        [](const Mat4& matrix){return RuntimeMath::IsFinite(matrix);});
#endif
}
}
SkinnedMeshRendererComponent::SkinnedMeshRendererComponent(IGameObject* object)
    : BuiltinComponent<ISkinnedMeshRendererComponent>(object,"GRuntime.SkinnedMeshRenderer"),_OwnerState(OwnerState(object)) {}
void SkinnedMeshRendererComponent::OnMeshChanged() {
    _Remap.clear();
    _SkinPose.clear();
    ++_SkinPoseRevision;
    _SkinBoundsMeshIdentity=0;
    if (_OwnerState && _OwnerState->SceneOwner) _OwnerState->SceneOwner->InvalidateSkinPose();
}
bool SkinnedMeshRendererComponent::SetBoneRemap(std::span<const BoneRemap> remap) {
    if (!_OwnerState || !_OwnerState->Owner.IsOwnerThread() || !_OwnerState->Owner.IsInScene(_OwnerState)) return false;
    if (std::equal(remap.begin(),remap.end(),_Remap.begin(),_Remap.end())) return true;
    RenderChangeSet change;
    auto& part=change.Parts.emplace_back();
    part.ObjectID=_GameObject->GetInstanceID();
    part.Remap.emplace(remap.begin(),remap.end());
    std::string error;
    return _OwnerState->SceneOwner->ApplyRenderChanges(change,error);
}
bool SkinnedMeshRendererComponent::SetAnimatorObjectID(std::uint64_t id){
    if(!_OwnerState)return false;
    auto& runtime=_OwnerState->Owner;
    if(id){auto* state=runtime.Find(id);if(!runtime.IsUsable(state)||state->GetScene()!=_GameObject->GetScene()||!state->Object->GetComponent<IAnimatorComponent>())return false;}
    if(_AnimatorID==id)return true;
    runtime.SetSkinAnimatorReference(_GameObject->GetInstanceID(),_AnimatorID,id);
    _AnimatorID=id;
    NotifyComponentChanged(_GameObject,this);
    return true;
}
bool SkinnedMeshRendererComponent::SetSkinPose(std::span<const Mat4> matrices) {
    if(!_OwnerState||!_OwnerState->Owner.IsUsable(_OwnerState)||matrices.size()>_SkinPose.max_size())return false;
    if(matrices.size()==_SkinPose.size()&&
       (matrices.empty()||!std::memcmp(matrices.data(),_SkinPose.data(),matrices.size_bytes())))return true;
    if(!IsFiniteSkinPose(matrices))return false;
    _SkinPose.assign(matrices.begin(),matrices.end());
    ++_SkinPoseRevision;
    _SkinBoundsMeshIdentity=0;
    if(auto* scene=_OwnerState->SceneOwner)scene->InvalidateSkinPose();
    return true;
}
bool SkinnedMeshRendererComponent::GetSkinMatrices(const std::vector<SkinBinding>& bones,std::vector<Mat4>& output,std::string& error) const {
    return BuildSkinMatrices(bones,output,error,false);
}
bool SkinnedMeshRendererComponent::GetPresentationSkinMatrices(const std::vector<SkinBinding>& bones,std::vector<Mat4>& output,std::string& error) const {
    return BuildSkinMatrices(bones,output,error,true);
}
bool SkinnedMeshRendererComponent::BuildSkinMatrices(const std::vector<SkinBinding>& bones,std::vector<Mat4>& output,std::string& error,bool presentation) const {
    output.clear();error.clear();
    if(!_OwnerState){error="SkinnedMeshRenderer has no live Runtime owner";return false;}
    auto& runtime=_OwnerState->Owner;
    if(!runtime.IsInScene(_OwnerState)){error="SkinnedMeshRenderer is not attached to a live scene";return false;}
    if(!_SkinPose.empty()) {
        if(_SkinPose.size()!=bones.size()){error="Runtime skin pose does not match the mesh bone count";return false;}
        output=_SkinPose;
        return true;
    }
    auto* state=runtime.Find(_AnimatorID);
    auto* animator=runtime.IsInScene(state)&&state->GetScene()==_GameObject->GetScene()?state->Object->GetComponent<IAnimatorComponent>():nullptr;
    if(!animator){error="SkinnedMeshRenderer Animator binding is missing";return false;}
    const auto worldMatrix=[presentation](const IGameObject& object) {
        const auto* transform=object.GetTransform();
        return presentation?transform->GetPresentationWorldMatrix():transform->GetWorldMatrix();
    };
    Mat4d inverse;if(!RuntimeMath::TryInverseAffine(worldMatrix(*_GameObject),inverse)){error="SkinnedMeshRenderer transform is singular";return false;}
    output.reserve(bones.size());
    const auto* builtin=dynamic_cast<const AnimatorComponent*>(animator);
    std::size_t cursor=0;
    for(const auto& bone:bones){
        GameObjectState* node=nullptr;
        std::uint64_t id=0;
        const auto mapped=std::lower_bound(_Remap.begin(),_Remap.end(),bone.NodePath,
            [](const BoneRemap& mapping,const std::string& path){return mapping.MeshPath<path;});
        const auto& path=mapped!=_Remap.end() && mapped->MeshPath==bone.NodePath?mapped->SkeletonPath:bone.NodePath;
        if(builtin)node=builtin->ResolveBoundNode(*state,path,cursor);
        const bool resolved=builtin?node!=nullptr:animator->ResolveBone(path,id);
        if(!resolved){
            output.clear();error="Skin bone is missing: "+path;return false;
        }
        if(!builtin)node=runtime.Find(id);
        if(!runtime.IsUsable(node)){output.clear();error="Skin bone was destroyed";return false;}
        Mat4 matrix;
        if(!RuntimeMath::TryNarrow(inverse*worldMatrix(*node->Object)*bone.InverseBindMatrix,matrix)){output.clear();error="Skin matrix is not finite";return false;}output.push_back(matrix);
    }return true;
}
}
