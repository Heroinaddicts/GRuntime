#include "AnimatorComponent.h"
#include "GameObject.h"
#include "TransformComponent.h"
#include "Animation/JointSolver.h"
#include "Animation/AnimationSampling.h"
#include "Animation/HumanRetarget.h"
#include <algorithm>
#include <atomic>
#include <unordered_set>

namespace GRuntime {
namespace {
using Edits=std::span<const JointAdjustment>;
std::uint64_t NewBinding(){
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1,std::memory_order_relaxed);
}

bool CurrentRig(const AnimatorJointState& state,const Runtime& runtime,const ResourceReference& ref){
    auto* provider=runtime.GetResourceProvider();
    // Rebinding and provider replacement discard the whole state. Within
    // one binding, an unrelated clip import must not invalidate bone IDs.
    return state.Binding && provider && state.Generation==provider->GetResourceRevision(ref);
}

bool CheckHandle(const AnimatorJointState& state,const BoneHandle& handle,const SkeletonData& rig,
                 const AnimatorComponent& animator,const GameObjectState& owner,GameObjectState*& node,std::string& error){
    if(!handle.Binding || state.Binding!=handle.Binding || state.Generation!=handle.Generation || handle.Index>=rig.Nodes.size()){
        error="StaleHandle: joint belongs to another binding or skeleton revision";return false;
    }
    const auto& bone=rig.Nodes[handle.Index];
    std::size_t cursor=handle.Index;
    node=animator.ResolveBoundNode(owner,bone.Path,cursor);
    if(!node || node->ID!=handle.ObjectID || !node->BuiltinTransform){
        error="StaleHandle: missing joint "+bone.Path;return false;
    }
    if(bone.Parent>=0){
        cursor=std::size_t(bone.Parent);
        const auto* parent=animator.ResolveBoundNode(owner,rig.Nodes[bone.Parent].Path,cursor);
        if(!parent || parent!=node->Parent){
            error="StaleHandle: joint hierarchy changed at "+bone.Path;return false;
        }
    }
    return true;
}

bool Writable(GameObjectState& node,std::uint64_t owner,const std::string& path,std::string& error){
    if(!node.BuiltinTransform || !node.BuiltinTransform->CanSetEvaluatedPose(owner)){
        error=path+": scene root or pose already owned by another Animator or simulation";return false;
    }
    // Physics may own the next fixed step even before the first pose was
    // published. An adjustment must never steal the body in this interval.
    if(auto* body=node.Object->GetComponent<IRigidbodyComponent>()){
        const auto settings=body->GetSettings();
        if(settings.Enabled&&settings.MotionType==PhysicsMotionType::Dynamic){
            error=path+": dynamic body owns this joint";return false;
        }
    }
    return true;
}

bool CheckEdits(const AnimatorJointState& state,Edits edits,const SkeletonData& rig,
                const ResourceReference& skeleton,const AnimatorComponent& animator,const GameObjectState& owner,std::string& error){
    if(!CurrentRig(state,owner.Owner,skeleton)){
        error="StaleHandle: skeleton revision changed";return false;
    }
    for(const auto& edit:edits){
        GameObjectState* node=nullptr;
        if(!CheckHandle(state,edit.Bone,rig,animator,owner,node,error) ||
           !Writable(*node,owner.ID,rig.Nodes[edit.Bone.Index].Path,error))return false;
    }
    return true;
}

// Direct playback deliberately retains no second pose array when idle.
// Obtain the first edit's source from the same immutable samples and frozen
// playback time. No pose decomposition, events, root movement or clock writes.
bool ClipSample(AnimationResources& resources,const AnimationClipPlaybackState& playback,
                const SkeletonData& rig,const ResourceReference& avatar,std::vector<TransformPose>& poses,
                std::string& error){
    const auto* clip=resources.Clip(playback.Clip,error);
    if(!clip)return false;
    if(clip->SourceAvatar.Guid.empty()){
        return AnimationSampling::Sample(resources,*clip,rig,playback.Time,playback.Loop,poses,error)&&
               AnimationMotion::Strip(*clip,rig,playback.Time,playback.Loop,poses,error);
    }
    const auto* target=resources.Avatar(avatar,error);
    if(!target)return false;
    const auto* source=resources.Avatar(clip->SourceAvatar,error);
    if(!source)return false;
    const auto* original=resources.Skeleton(source->Skeleton,error);
    if(!original)return false;
    std::vector<float> coverage;
    return HumanRetarget::Sample(resources,*clip,*original,*source,rig,*target,playback.Time,playback.Loop,
                                 true,poses,coverage,error);
}
} // namespace

std::span<const JointAdjustment> AnimatorComponent::GetJointAdjustments() const{
    return _Joints?Edits(_Joints->Adjustments):Edits{};
}
std::span<const JointSolveDiagnostic> AnimatorComponent::GetJointDiagnostics() const{
    if(!_Joints)return {};
    return _Joints->Diagnostics;
}

bool AnimatorComponent::ResolveBoneHandle(const std::string& path,BoneHandle& out){
    if(!Owner().IsOwnerThread())return false;
    if(path.empty()||_Skeleton.Guid.empty()){_Error="Missing skeleton or bone path";return false;}
    auto& resources=Owner().GetAnimationResources();
    const auto* rig=resources.Skeleton(_Skeleton,_Error);
    if(!rig)return false;
    const auto* owner=Owner().Find(_GameObject);
    if(!Owner().IsInScene(owner)){_Error="Animator is not in a live scene";return false;}
    const auto it=std::find_if(rig->Nodes.begin(),rig->Nodes.end(),[&](const auto& node){return node.Path==path;});
    std::uint64_t objectID=0;
    if(it==rig->Nodes.end()||!ResolveBone(path,objectID)){
        _Error="Missing bound skeleton node: "+path;return false;
    }
    if(!_Joints)_Joints=std::make_unique<AnimatorJointState>();
    if(!CurrentRig(*_Joints,Owner(),_Skeleton)){
        auto* provider=resources.GetProvider();
        if(!provider){_Error="Missing skeleton provider";return false;}
        _Joints->Binding=NewBinding();
        _Joints->Generation=provider->GetResourceRevision(_Skeleton);
    }
    BoneHandle handle{_Joints->Binding,_Joints->Generation,objectID,std::uint32_t(it-rig->Nodes.begin())};
    GameObjectState* node=nullptr;
    if(!CheckHandle(*_Joints,handle,*rig,*this,*owner,node,_Error))return false;
    out=handle;
    _Error.clear();return true;
}

bool AnimatorComponent::GetBonePose(const BoneHandle& handle,BonePoseSpace space,BoneSampleKind kind,Mat4d& out){
    if(!Owner().IsOwnerThread())return false;
    if(space>BonePoseSpace::World||kind>BoneSampleKind::Presentation){_Error="Invalid bone pose query";return false;}
    const auto* owner=Owner().Find(_GameObject);
    if(!_Joints||!Owner().IsInScene(owner)||!CurrentRig(*_Joints,Owner(),_Skeleton)){
        _Error="StaleHandle: invalid joint binding or skeleton revision";return false;
    }
    const auto* rig=Owner().GetAnimationResources().Skeleton(_Skeleton,_Error);
    GameObjectState* node=nullptr;
    if(!rig||!CheckHandle(*_Joints,handle,*rig,*this,*owner,node,_Error))return false;
    auto* transform=node->BuiltinTransform;
    Mat4d result;
    if(kind==BoneSampleKind::Logical){
        result=space==BonePoseSpace::World?transform->GetWorldMatrix():transform->GetLocalMatrix();
    }else if(kind==BoneSampleKind::Presentation){
        if(space==BonePoseSpace::World)result=transform->GetPresentationWorldMatrix();
        else if(!transform->_HasPresentationPhysicsWorld)result=transform->GetLocalMatrix();
        else {
            result=transform->GetPresentationWorldMatrix();
            if(node->Parent){
                Mat4d inverse;
                if(!RuntimeMath::TryInverseAffine(node->Parent->Object->GetTransform()->GetPresentationWorldMatrix(),inverse)){
                    _Error="Singular presentation parent";return false;
                }
                result=inverse*result;
            }
        }
    }else{
        const bool sampled=kind==BoneSampleKind::Animated&&((_ClipPlayback.Active&&!_MorphPreview)||(_ControllerPublished&&!_Pose.empty()));
        if(sampled&&(!CanReusePoseIDs(*rig)||(!_Joints->Sample.empty()&&_Joints->Sample.size()!=rig->Nodes.size()))){
            _Error="StaleHandle: animation sample needs refresh";return false;
        }
        for(int i=int(handle.Index);i>=0;i=rig->Nodes[i].Parent){
            if(!node||!node->BuiltinTransform||(sampled&&_Applied[i]!=node->ID)){
                _Error="StaleHandle: missing sample ancestor";return false;
            }
            const auto& bone=rig->Nodes[i];
            if(sampled&&_Joints->Sample.empty())result=node->BuiltinTransform->_EvaluatedMatrix*result;
            else {
                const auto& pose=sampled?_Joints->Sample[i]:bone.Transform;
                result=RuntimeMath::ComposeTRSd(pose.Position,pose.Rotation,pose.Scale)*result;
            }
            if(space==BonePoseSpace::Local)break;
            node=node->Parent;
            if(bone.Parent<0){
                if(node)result=node->Object->GetTransform()->GetWorldMatrix()*result;
            }else{
                std::size_t cursor=bone.Parent;
                if(!node||ResolveBoundNode(*owner,rig->Nodes[bone.Parent].Path,cursor)!=node){
                    _Error="StaleHandle: skeleton hierarchy changed at "+bone.Path;return false;
                }
            }
        }
    }
    if(!RuntimeMath::IsFinite(result)){_Error="Non-finite joint matrix";return false;}
    out=result;_Error.clear();return true;
}

bool AnimatorComponent::PrepareJointPose(const SkeletonData& rig,std::vector<TransformPose>& output,
                                         JointEvaluation& frame,bool controller,bool callbacks){
    _IKAborted=false;
    if(_Joints&&!_Joints->Adjustments.empty()){
        const auto* owner=Owner().Find(_GameObject);
        if(!Owner().IsInScene(owner)){_Error="Missing Animator owner";return false;}
        if(!CheckEdits(*_Joints,_Joints->Adjustments,rig,_Skeleton,*this,*owner,_Error))return false;
        frame.Sample=output;
        if(!JointSolver::Adjust(rig,_Joints->Adjustments,output,frame,_Error)){
            _Joints->Diagnostics=std::move(frame.Diagnostics);
            return false;
        }
    }
    if(controller&&!ApplyHumanIK(output,callbacks,frame)){
        if(!_Joints)_Joints=std::make_unique<AnimatorJointState>();
        _Joints->Diagnostics=std::move(frame.Diagnostics);
        return false;
    }
    // An IK listener can reparent a bone or enable its dynamic body without
    // replacing the controller. Recheck before publishing the pending pose.
    if(controller&&callbacks&&!_IKAborted&&_AvatarData&&_Joints&&!_Joints->Adjustments.empty()){
        const auto* owner=Owner().Find(_GameObject);
        if(!Owner().IsInScene(owner)){_Error="Missing Animator owner after IK dispatch";return false;}
        return CheckEdits(*_Joints,_Joints->Adjustments,rig,_Skeleton,*this,*owner,_Error);
    }
    return true;
}
void AnimatorComponent::CommitJointPose(JointEvaluation& frame){
    if(!_Joints){
        if(frame.Sample.empty()&&frame.Diagnostics.empty())return;
        _Joints=std::make_unique<AnimatorJointState>();
    }
    _Joints->Sample=std::move(frame.Sample);
    _Joints->Diagnostics=std::move(frame.Diagnostics);
}

bool AnimatorComponent::RefreshJointPose(){
    if(!_Joints)return true;
    if(_Joints->Adjustments.empty()){
        _Joints->Diagnostics.clear();_Joints->Sample.clear();
        return true;
    }
    return EvaluateJointBatch(_Joints->Adjustments,true);
}
bool AnimatorComponent::ValidateJointAdjustments(Edits edits){
    if(!Owner().IsOwnerThread())return false;
    if(_DispatchIK||Owner().IsDispatchingAnimatorOperation()){_Error="Cannot validate joints during Animator dispatch";return false;}
    return EvaluateJointBatch(edits,false);
}
bool AnimatorComponent::ApplyJointAdjustments(Edits edits){
    if(!Owner().IsOwnerThread())return false;
    if(_DispatchIK||Owner().IsDispatchingAnimatorOperation()){_Error="Cannot change joints during Animator dispatch";return false;}
    return EvaluateJointBatch(edits,true);
}
bool AnimatorComponent::ClearJointAdjustments(){return ApplyJointAdjustments({});}

bool AnimatorComponent::EvaluateJointBatch(Edits edits,bool commit){
    if(!Owner().IsOwnerThread())return false;
    if(edits.empty()&&(!_Joints||_Joints->Adjustments.empty())){_Error.clear();return true;}
    if(!_Joints||(!edits.empty()&&!CurrentRig(*_Joints,Owner(),_Skeleton))){
        _Error="StaleHandle: unknown binding or changed skeleton revision";return false;
    }
    const auto* owner=Owner().Find(_GameObject);
    if(!Owner().IsInScene(owner)){_Error="Animator is not attached to a live scene";return false;}
    const bool direct=_ClipPlayback.Active&&!_MorphPreview;
    const bool controller=!direct&&_ControllerPublished&&!_Pose.empty();
    const bool animated=direct||controller;
    // Clearing a stopped instance must also work after a resource was
    // removed. Only its own previously published nodes can be released.
    if(!animated&&edits.empty()){
        if(commit){
            for(auto id:_Applied){
                auto* node=Owner().Find(id);
                if(node&&node->BuiltinTransform)node->BuiltinTransform->ClearEvaluatedPose(owner->ID);
            }
            _Applied.clear();_AppliedGeneration=0;
            _Joints->Adjustments.clear();_Joints->Sample.clear();_Joints->Diagnostics.clear();
        }
        _Error.clear();return true;
    }
    auto& resources=Owner().GetAnimationResources();
    const auto* rig=resources.Skeleton(_Skeleton,_Error);
    if(!rig)return false;
    if(edits.size()>rig->Nodes.size()){_Error="Too many adjustments for skeleton";return false;}
    // The caller may pass our own borrowed span. Stage all new values and all
    // writes before releasing previously owned nodes.
    std::vector<JointAdjustment> next(edits.begin(),edits.end());
    std::sort(next.begin(),next.end(),[](const auto& a,const auto& b){return a.Bone.Index<b.Bone.Index;});
    for(std::size_t n=1;n<next.size();++n)if(next[n-1].Bone.Index==next[n].Bone.Index){
        _Error="Duplicate joint adjustment";return false;
    }
    if(!next.empty()&&!CheckEdits(*_Joints,next,*rig,_Skeleton,*this,*owner,_Error))return false;
    if(animated&&(!CanReusePoseIDs(*rig)||(controller&&_Generation!=resources.GetCachedGeneration()))){
        _Error="StaleHandle: refresh the current animation before changing joints";return false;
    }

    std::vector<TransformPose> poses;
    if(animated&&!_Joints->Sample.empty())poses=_Joints->Sample;
    else if(controller)poses=_Pose;
    else if(direct){
        if(!ClipSample(resources,_ClipPlayback,*rig,_Avatar,poses,_Error))return false;
    }else{
        poses.reserve(rig->Nodes.size());
        for(const auto& bone:rig->Nodes)poses.push_back(bone.Transform);
    }
    if(poses.size()!=rig->Nodes.size()){_Error="Joint sample size mismatch";return false;}
    JointEvaluation frame;
    if(animated&&!next.empty())frame.Sample=poses;
    if(!JointSolver::Adjust(*rig,next,poses,frame,_Error)){
        if(commit&&!frame.Diagnostics.empty())_Joints->Diagnostics=std::move(frame.Diagnostics);
        return false;
    }
    if(controller&&(!ApplyHumanIK(poses,false,frame)||_IKAborted)){
        if(commit)_Joints->Diagnostics=std::move(frame.Diagnostics);
        return false;
    }

    struct Write { TransformComponent* Transform; Mat4d Local; Quaternion Rotation; };
    std::vector<Write> writes;
    std::vector<std::uint64_t> applied;
    writes.reserve(animated?poses.size():next.size());
    if(!animated)applied.reserve(next.size());
    for(std::size_t n=0;n<(animated?poses.size():next.size());++n){
        const auto i=animated?n:next[n].Bone.Index;
        auto* node=animated?ResolvePoseNode(*owner,*rig,i,true):Owner().Find(next[n].Bone.ObjectID);
        const auto& path=rig->Nodes[i].Path;
        if(!node){_Error="StaleHandle: missing bone "+path;return false;}
        if(!Writable(*node,owner->ID,path,_Error))return false;
        const auto& pose=poses[i];
        const auto local=frame.Local(i,pose);
        if(!RuntimeMath::IsFinite(local)){_Error=path+": joint transform overflow";return false;}
        writes.push_back({node->BuiltinTransform,local,pose.Rotation});
        if(!animated)applied.push_back(node->ID);
    }
    if(commit){
        if(!animated){
            const std::unordered_set<std::uint64_t> retained(applied.begin(),applied.end());
            for(auto id:_Applied)if(!retained.contains(id)){
                auto* node=Owner().Find(id);
                if(node&&node->BuiltinTransform)node->BuiltinTransform->ClearEvaluatedPose(owner->ID);
            }
            _Applied=std::move(applied);
            _AppliedGeneration=resources.GetCachedGeneration();
        }
        // No callbacks, clock changes, morph publication or root motion.
        // All writes use the same ownership and finite-TRS preconditions as
        // CommitEvaluatedPose. Only evaluated matrices change.
        for(const auto& write:writes)
            write.Transform->SetEvaluatedPose(owner->ID,write.Local,write.Rotation);
        if(controller)_Pose=std::move(poses);
        _Joints->Adjustments=std::move(next);
        CommitJointPose(frame);
    }
    _Error.clear();return true;
}
} // namespace GRuntime
