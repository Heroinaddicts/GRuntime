#pragma once
#include "GRuntimeApi.h"
#include "RuntimeAnimationData.h"
#include "RuntimeJointData.h"
#include <span>

namespace GRuntime {
struct BoneRemap;
// A successful explicit call, including repeated equal arguments. Controller
// evaluation, internal delegation and restoring a snapshot emit no operation.
enum class AnimatorOperationKind {
    Play, PlayClip, CrossFade, Pause, Resume, Stop, Seek,
    SetSpeed, SetLoop, SetLayerWeight,
    SetFloat, SetInt, SetBool, SetTrigger, ResetTrigger,
    SetClipPlaybackPlaying, SeekClip, StopClip
};

struct AnimatorOperation {
    AnimatorOperationKind Kind{};
    // Local instance IDs at commit. A detached object has SceneID zero.
    std::uint64_t SceneID{}, ObjectID{}, ComponentInstanceID{};
    std::uint32_t LayerIndex{};
    // State or parameter name. Keep the requested layer and input times.
    std::string Name;
    ResourceReference Clip;
    float Seconds{}, NormalizedTime{}, Speed{1}, Weight{};
    double Value{}; // SetFloat, SetInt or SetBool (0/1). Triggers use Name only.
    bool Loop{}, Playing{};
};

class GRUNTIME_PUBLIC_TYPE IRuntimeAnimatorOperationObserver {
public:
    virtual ~IRuntimeAnimatorOperationObserver() = default;
    // Owner thread, synchronously after commit. Query results or copy the
    // value here. Do not mutate components or the world in this callback.
    // May unregister. The reference expires on return.
    virtual void OnAnimatorOperation(const AnimatorOperation&) = 0;
};

class GRUNTIME_PUBLIC_TYPE IAnimatorComponent : public IComponent {
public:
    // Target human profile, authored in the scene. Empty means Generic animation.
    virtual ResourceReference GetAvatar() const = 0;
    virtual void SetAvatar(const ResourceReference&) = 0;
    // All IK positions/hints/rotations are Animator-wrapper-local (model space).
    // Goals persist until Clear/Stop/configuration replacement; never dirty/save the scene.
    // Positive weights require a valid Human Avatar. Paused edits recompute the pose.
    // OnAnimatorIK executes only during Update, after all layers, before the solve.
    virtual bool SetIKGoal(AvatarIKGoal, const AnimatorIKGoal&) = 0;
    virtual AnimatorIKGoal GetIKGoal(AvatarIKGoal) const = 0;
    virtual bool SetLookAt(const AnimatorLookAt&) = 0;
    virtual AnimatorLookAt GetLookAt() const = 0;
    virtual void ClearIKGoals() = 0;
    virtual ResourceReference GetSkeleton() const = 0;
    virtual void SetSkeleton(const ResourceReference&) = 0;
    virtual ResourceReference GetController() const = 0;
    virtual void SetController(const ResourceReference&) = 0;
    virtual ResourceReference GetDefaultClip() const = 0;
    virtual void SetDefaultClip(const ResourceReference&) = 0;
    virtual const std::vector<AnimationNodeBinding>& GetNodeBindings() const = 0;
    virtual bool SetNodeBindings(const std::vector<AnimationNodeBinding>&) = 0;
    // Complete replacement. Bindings reference same-scene objects. Borrowed
    // spans expire on mutation, evaluation or component destruction.
    virtual bool ValidateMorphBindings(std::span<const MorphBinding>) { return false; }
    virtual bool SetMorphBindings(std::span<const MorphBinding>) { return false; }
    virtual std::span<const MorphBinding> GetMorphBindings() const { return {}; }
    virtual bool ResolveBoneHandle(const std::string&, BoneHandle&) { return false; }
    virtual bool GetBonePose(const BoneHandle&, BonePoseSpace, BoneSampleKind, Mat4d&) { return false; }
    virtual bool ValidateJointAdjustments(std::span<const JointAdjustment>) { return false; }
    virtual bool ApplyJointAdjustments(std::span<const JointAdjustment>) { return false; }
    virtual bool ClearJointAdjustments() { return false; }
    virtual std::span<const JointAdjustment> GetJointAdjustments() const { return {}; }
    virtual std::span<const JointSolveDiagnostic> GetJointDiagnostics() const { return {}; }
    virtual float GetSpeed() const = 0;
    virtual bool SetSpeed(float) = 0;
    virtual bool GetPlayOnStart() const = 0;
    virtual void SetPlayOnStart(bool) = 0;
    virtual bool GetLoop() const = 0;
    virtual void SetLoop(bool) = 0;
    virtual RootMotionMode GetRootMotionMode() const = 0;
    virtual bool SetRootMotionMode(RootMotionMode) = 0;
    // During this object's OnRootMotion only: submit one collision-solved local delta.
    // Runtime applies it once after all listeners; submitting also suppresses the default delta.
    virtual bool ApplyRootMotionDelta(const RootMotionDelta&) = 0;
    virtual RootMotionDelta GetRootMotionDelta() const = 0; // Last evaluated Update; Seek never emits motion.
    // Runtime parameter changes and playback never mark the editing scene dirty.
    virtual bool SetFloat(const std::string&, float) = 0;
    virtual bool SetInt(const std::string&, std::int32_t) = 0;
    virtual bool SetBool(const std::string&, bool) = 0;
    virtual bool SetTrigger(const std::string&) = 0;
    virtual bool ResetTrigger(const std::string&) = 0;
    virtual bool GetParameter(const std::string&, double&) const = 0;
    virtual std::uint32_t GetLayerCount() const = 0;
    virtual std::string GetLayerName(std::uint32_t layer) const = 0;
    virtual float GetLayerWeight(std::uint32_t layer) const = 0;
    // Base layer is always Override, weight 1. Weights are transient instance state.
    virtual bool SetLayerWeight(std::uint32_t layer, float weight) = 0;
    virtual bool Play(const std::string& state = "", float normalizedTime = 0, std::uint32_t layer = 0) = 0;
    virtual bool CrossFade(const std::string&, float seconds, float normalizedTime = 0, std::uint32_t layer = 0) = 0;
    virtual void Pause() = 0;
    virtual void Resume() = 0;
    virtual void Stop() = 0; // Clears evaluated poses; authoring transforms are retained.
    virtual bool Seek(float seconds, std::uint32_t layer = 0) = 0;
    virtual AnimatorPlaybackState GetPlaybackState(std::uint32_t layer = 0) const = 0;
    virtual const std::string& GetLastError() const = 0;
    virtual bool ResolveBone(const std::string& path, std::uint64_t& objectID) const = 0;
    // Temporarily sample one Clip without Controller transitions/layers, IK callbacks,
    // notifications or root motion. Controller state and authoring settings are retained.
    // Failure retains the previous valid clip pose; seconds are clamped/wrapped to duration.
    virtual bool PlayClip(const ResourceReference&, float seconds = 0, float speed = 1, bool loop = true) = 0;
    virtual bool SetClipPlaybackPlaying(bool) = 0;
    virtual bool SeekClip(float seconds) = 0;
    // Skeletal preview restores authoring transforms and leaves the Controller
    // paused. Morph-only preview preserves the body and restores the Controller.
    virtual void StopClip() = 0;
    virtual AnimationClipPlaybackState GetClipPlaybackState() const = 0;
    // Apply one layer's logical clocks, weight and shared speed/loop without
    // operations, markers or root motion. Apply only to matching
    // controller definitions. Synchronized layers share the source clock.
    virtual bool RestorePlaybackState(const AnimatorPlaybackState&) {return false;}
    // An inactive value, including {}, silently leaves direct clip playback.
    virtual bool RestoreClipPlaybackState(const AnimationClipPlaybackState&) {return false;}
protected:
    using IComponent::IComponent;
};
class GRUNTIME_PUBLIC_TYPE ISkinnedMeshRendererComponent : public IComponent {
public:
    // This component augments Mesh + MeshRenderer on the same object.
    virtual std::uint64_t GetAnimatorObjectID() const = 0;
    virtual bool SetAnimatorObjectID(std::uint64_t) = 0;
    // Borrowed palette order is Mesh bone order, not Skeleton or Clip order.
    virtual bool GetSkinMatrices(const std::vector<SkinBinding>& bones,
        std::vector<Mat4>& matrices, std::string& error) const = 0;
    // Copy a mesh-local palette in Mesh bone order, including inverse bind matrices.
    // An empty span restores the Animator path. The override is transient.
    virtual bool SetSkinPose(std::span<const Mat4>) { return false; }
    virtual bool SetBoneRemap(std::span<const BoneRemap>) { return false; }
    virtual std::span<const BoneRemap> GetBoneRemap() const { return {}; }
    // Shadow settings are shared with the same object's MeshRenderer. Until it
    // exists, reads return defaults, SetShadowCastingMode fails and SetReceiveShadows is a no-op.
    ShadowCastingMode GetShadowCastingMode() const {
        const auto* renderer=_GameObject->GetComponent<IMeshRendererComponent>();
        return renderer?renderer->GetShadowCastingMode():ShadowCastingMode::On;
    }
    bool SetShadowCastingMode(ShadowCastingMode mode) {
        auto* renderer=_GameObject->GetComponent<IMeshRendererComponent>();
        return renderer&&renderer->SetShadowCastingMode(mode);
    }
    bool GetReceiveShadows() const {
        const auto* renderer=_GameObject->GetComponent<IMeshRendererComponent>();
        return !renderer||renderer->GetReceiveShadows();
    }
    void SetReceiveShadows(bool enabled) {
        if(auto* renderer=_GameObject->GetComponent<IMeshRendererComponent>())renderer->SetReceiveShadows(enabled);
    }
protected:
    using IComponent::IComponent;
};
}
