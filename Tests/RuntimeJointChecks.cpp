#include "GRuntimeExport.h"
#include "RuntimeResourceApi.h"
#include "HumanoidValidation.h"
#include "Math/TransformMath.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
namespace {
using namespace GRuntime;
const std::string Guid="cafef00df00df00d0123456789abcdef";
void Check(bool ok,const std::string& what){if(!ok)throw std::runtime_error(what);}
bool Same(const Mat4d& a,const Mat4d& b){
    return std::equal(std::begin(a.Data),std::end(a.Data),std::begin(b.Data));
}
class Resources final:public IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;
    SkeletonData Human;
    HumanoidAvatarData Avatar;
    Resources(){
        auto add=[&](HumanBone bone,int parent,Vector3 offset){
            const std::string path=std::string("/")+HumanBoneName(bone);
            Human.Nodes.push_back({path,HumanBoneName(bone),parent,{offset}});
            Avatar.Bones.push_back({bone,path,{}});
            Avatar.ReferencePose.push_back(Human.Nodes.back().Transform);
            return int(Human.Nodes.size()-1);
        };
        const auto hips=add(HumanBone::Hips,-1,{0,1,0});
        const auto spine=add(HumanBone::Spine,hips,{0,.4f,0});
        add(HumanBone::Head,spine,{0,.5f,0});
        for(bool right:{false,true}){
            const float s=right?1.f:-1.f;
            auto a=add(right?HumanBone::RightUpperArm:HumanBone::LeftUpperArm,spine,{s*.3f,.3f,0});
            auto b=add(right?HumanBone::RightLowerArm:HumanBone::LeftLowerArm,a,{s*.4f,0,0});
            add(right?HumanBone::RightHand:HumanBone::LeftHand,b,{s*.3f,0,0});
            a=add(right?HumanBone::RightUpperLeg:HumanBone::LeftUpperLeg,hips,{s*.15f,-.1f,0});
            b=add(right?HumanBone::RightLowerLeg:HumanBone::LeftLowerLeg,a,{0,-.5f,.1f});
            add(right?HumanBone::RightFoot:HumanBone::LeftFoot,b,{0,-.4f,-.1f});
        }
        Avatar.Skeleton={Guid,3};
        std::string error;
        Check(BuildHumanAvatarAxes(Human,Avatar,error),error);
    }
    std::uint64_t GetRevision()const override{return Revision;}
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&)override{return false;}
    bool LoadMesh(const ResourceReference&,MeshRenderData&,std::string&)override{return false;}
    bool LoadMaterial(const ResourceReference&,MaterialRenderData&,std::string&)override{return false;}
    bool LoadSkeleton(const ResourceReference& ref,SkeletonData& data,std::string&)override{
        if(ref.LocalID==3)data=Human;
        else data.Nodes={{"/Base","Base",-1,{}},{"/Tip","Tip",0,{{1,0,0}}}};
        return true;
    }
    bool LoadAnimationClip(const ResourceReference& ref,AnimationClipData& data,std::string&)override{
        data={};data.Duration=1;data.SampleRate=1;
        if(ref.LocalID==6){
            for(const auto& node:Human.Nodes)data.Tracks.push_back(node.Path);
            data.Frames={{0,Avatar.ReferencePose},{1,Avatar.ReferencePose}};
        }else{
            data.Tracks={"/Tip"};
            TransformPose a,b;
            a.Position={1,0,0};b.Position={2,0,0};
            b.Rotation={0,0,.6f,.8f};
            data.Frames={{0,{a}},{1,{b}}};
        }
        return true;
    }
    bool LoadHumanoidAvatar(const ResourceReference&,HumanoidAvatarData& data,std::string&)override{data=Avatar;return true;}
    bool LoadAnimatorController(const ResourceReference&,AnimatorControllerData& data,std::string&)override{
        AnimatorLayer layer;layer.Name="Base";layer.IKPass=true;layer.States={{"Hold",{Guid,6}}};
        data={};data.Layers={layer};return true;
    }
};
struct Listener final:IRuntimeListener {
    unsigned Signals=0;
    void OnSceneNodeEvent(const SceneNodeEvent&)override{}
    void OnAnimationEvent(const AnimationNotification&)override{++Signals;}
    void OnAnimatorIK(const AnimatorIKNotification&)override{++Signals;}
    bool OnRootMotion(const RootMotionNotification&)override{++Signals;return false;}
};
BoneHandle Handle(IAnimatorComponent& animator,const std::string& path){
    BoneHandle bone;
    Check(animator.ResolveBoneHandle(path,bone),animator.GetLastError());
    return bone;
}
Mat4d Read(IAnimatorComponent& animator,BoneHandle handle,BoneSampleKind kind,BonePoseSpace space=BonePoseSpace::Local){
    Mat4d m;
    Check(animator.GetBonePose(handle,space,kind,m),animator.GetLastError());
    return m;
}
void Generic(IGRuntime& runtime,IScene& scene,Resources& resources){
    auto* wrapper=scene.CreateGameObject("Rig");
    wrapper->GetTransform()->SetLocalPosition({100000,0,0});
    auto* parent=scene.CreateGameObject("Base",wrapper);
    auto* child=scene.CreateGameObject("Tip",parent);
    auto* tool=scene.CreateGameObject("Socket",child);
    child->GetTransform()->SetLocalPosition({1,0,0});
    tool->GetTransform()->SetLocalPosition({.001,0,0});
    auto* animator=wrapper->AddComponent<IAnimatorComponent>();
    animator->SetSkeleton({Guid,1});
    const std::vector<AnimationNodeBinding> bindings{{"/Tip",child->GetInstanceID()},{"/Base",parent->GetInstanceID()}};
    Check(animator->SetNodeBindings(bindings),"cannot bind mechanical arm");
    const auto base=Handle(*animator,"/Base"),tip=Handle(*animator,"/Tip");
    JointAdjustment x,y;
    x.Bone=base;x.ScaleMultiplier={2,1,.5f};
    y.Bone=tip;y.LengthMultiplier=1.25f;y.PositionOffset={.125f,0,0};y.CompensateParentScale=true;
    std::array edits{y,x};
    Check(animator->PlayClip({Guid,2},.5f)&&animator->SetClipPlaybackPlaying(false),animator->GetLastError());
    const auto raw=child->GetTransform()->GetLocalMatrix();
    Check(animator->ValidateJointAdjustments(edits)&&Same(raw,child->GetTransform()->GetLocalMatrix()),"validation mutated pose");
    Check(animator->ApplyJointAdjustments(edits),animator->GetLastError());
    const auto local=Read(*animator,tip,BoneSampleKind::Logical);
    Check(Same(raw,Read(*animator,tip,BoneSampleKind::Animated))&&Read(*animator,tip,BoneSampleKind::Reference)(0,3)==1,
          "sample, reference and logical poses mixed");
    Check(local(0,3)==1.875&&local(0,0)==raw(0,0)*.5&&local(1,0)==raw(1,0),"clip adjustment or shear lost");
    const auto world=Read(*animator,tip,BoneSampleKind::Presentation,BonePoseSpace::World);
    Check(world(0,3)==100003.75&&Same(world,Read(*animator,tip,BoneSampleKind::Logical,BonePoseSpace::World)),
          "world pose did not preserve precision");
    Check(Same(tool->GetTransform()->GetPresentationWorldMatrix(),world*tool->GetTransform()->GetLocalMatrix()),"attachment detached");
    Check(child->GetTransform()->GetLocalPosition().X==1,"authored position changed");
    for(int repeat=0;repeat<10000;++repeat){
        Check(animator->ApplyJointAdjustments(animator->GetJointAdjustments())&&
              Same(local,child->GetTransform()->GetLocalMatrix()),"self-assignment drifted");
    }
    auto bad=edits;bad[0].ScaleMultiplier.Z=std::numeric_limits<float>::quiet_NaN();
    Check(!animator->ApplyJointAdjustments(bad)&&Same(local,child->GetTransform()->GetLocalMatrix()),"partial invalid batch");
    Check(!animator->ValidateJointAdjustments(std::array{x,x}),"duplicate bone");
    auto* other=scene.CreateGameObject("Other")->AddComponent<IAnimatorComponent>();
    other->SetSkeleton({Guid,1});Check(other->SetNodeBindings(bindings),"second Animator bindings");
    JointAdjustment conflict;conflict.Bone=Handle(*other,"/Tip");
    Check(!other->ApplyJointAdjustments(std::array{conflict})&&!animator->ValidateJointAdjustments(std::array{conflict}),
          "foreign binding or pose owner accepted");
    Check(animator->GetClipPlaybackState().Time==.5f&&!animator->GetClipPlaybackState().Playing,"paused clock changed");
    const auto paused=animator->GetClipPlaybackState();
    Check(animator->SeekClip(.75f)&&child->GetTransform()->GetLocalMatrix()(0,3)==2.125,"seek lost edits");
    Check(animator->RestoreClipPlaybackState(paused)&&Same(local,child->GetTransform()->GetLocalMatrix()),
          "restoring the paused clip compounded adjustments");
    animator->StopClip();
    Check(child->GetTransform()->GetLocalMatrix()(0,3)==1.375,"stop did not retain reference adjustment");
    Check(animator->ClearJointAdjustments()&&!child->GetTransform()->IsAnimationDriven()&&
          !parent->GetTransform()->IsAnimationDriven(),"stopped ownership not released");
    auto* body=child->AddComponent<IRigidbodyComponent>();
    Check(body&&!animator->ApplyJointAdjustments(edits)&&!parent->GetTransform()->IsAnimationDriven(),"dynamic ownership");
    Check(body->SetEnabled(false)&&animator->ApplyJointAdjustments(edits),animator->GetLastError());
    Check(animator->ClearJointAdjustments(),"cannot clear disabled-body adjustment");
    Check(child->SetParent(wrapper,false)&&!animator->ApplyJointAdjustments(edits),"reparented child still used compensation");
    Check(child->SetParent(parent,false),"restore hierarchy");
    ++resources.Revision;
    Mat4d sentinel;sentinel(0,3)=91;
    Check(!animator->GetBonePose(tip,BonePoseSpace::Local,BoneSampleKind::Reference,sentinel)&&
          sentinel(0,3)==91&&animator->GetLastError().starts_with("StaleHandle"),"stale read after reimport");
    const auto updated=Handle(*animator,"/Tip");
    Check(updated!=tip&&!animator->ApplyJointAdjustments(edits),"old generation wrote to new skeleton");
    y.Bone=updated;
    Check(animator->ApplyJointAdjustments(std::array{y}),animator->GetLastError());
    runtime.SetResourceProvider(nullptr);
    runtime.SetResourceProvider(&resources);
    const auto restored=Handle(*animator,"/Tip");
    Check(updated!=restored&&!animator->ApplyJointAdjustments(std::array{y})&&!child->GetTransform()->IsAnimationDriven(),
          "reattached provider reused obsolete binding");
    Check(animator->SetNodeBindings({})&&!animator->GetBonePose(restored,BonePoseSpace::World,BoneSampleKind::Logical,sentinel),
          "removed binding kept its handle");
}

void Human(IScene& scene,const Resources& resources){
    auto* wrapper=scene.CreateGameObject("Human");
    auto* animator=wrapper->AddComponent<IAnimatorComponent>();
    animator->SetSkeleton({Guid,3});animator->SetAvatar({Guid,4});animator->SetController({Guid,5});
    std::vector<IGameObject*> nodes;
    std::vector<AnimationNodeBinding> bindings;
    for(const auto& bone:resources.Human.Nodes){
        auto* node=scene.CreateGameObject(bone.Name,bone.Parent<0?wrapper:nodes[bone.Parent]);
        node->GetTransform()->SetLocalPosition(bone.Transform.Position);
        nodes.push_back(node);bindings.push_back({bone.Path,node->GetInstanceID()});
    }
    Check(animator->SetNodeBindings(bindings)&&animator->Play("Hold",.3f),animator->GetLastError());
    animator->Pause();
    const auto baseline=animator->GetPlaybackState();
    auto get=[&](HumanBone role){return Handle(*animator,std::string("/")+HumanBoneName(role));};
    const auto hand=get(HumanBone::LeftHand);
    JointAdjustment upper,lower;
    upper.Bone=get(HumanBone::LeftUpperArm);upper.ScaleMultiplier={1.3f,.75f,1};
    lower.Bone=get(HumanBone::LeftLowerArm);lower.CompensateParentScale=true;
    lower.LengthMultiplier=1.125f;
    const auto sample=Read(*animator,hand,BoneSampleKind::Animated,BonePoseSpace::World);
    Check(animator->ApplyJointAdjustments(std::array{upper,lower}),animator->GetLastError());
    AnimatorIKGoal goal;goal.Position={-.85f,1.58f,.22f};goal.PositionWeight=1;
    Check(animator->SetIKGoal(AvatarIKGoal::LeftHand,goal),animator->GetLastError());
    auto readHand=[&]{return Read(*animator,hand,BoneSampleKind::Logical,BonePoseSpace::World);};
    const auto solved=readHand();
    Check((solved.Translation()-WorldPoint{goal.Position.X,goal.Position.Y,goal.Position.Z}).Length()<.001,
          "adjusted Human arm missed target");
    Check(Same(sample,Read(*animator,hand,BoneSampleKind::Animated,BonePoseSpace::World)),"IK replaced raw sampled pose");
    lower.PositionOffset={.45f,0,0};
    Check(!animator->ApplyJointAdjustments(std::array{upper,lower})&&Same(solved,readHand()),"zero length published");
    Check(!animator->GetJointDiagnostics().empty()&&animator->GetJointDiagnostics().back().Status==JointSolveStatus::Degenerate,
          "missing failure diagnostic");
    Check(animator->GetPlaybackState().Time==baseline.Time&&animator->GetJointAdjustments().size()==2,"failed edit changed clock or set");
    goal.Position={-25,1,0};
    Check(animator->SetIKGoal(AvatarIKGoal::LeftHand,goal)&&
          animator->GetJointDiagnostics().back().Status==JointSolveStatus::Unreachable,"unreachable goal diagnostics");
    animator->Stop();
    Check(animator->GetJointDiagnostics().empty()&&animator->ClearJointAdjustments(),"stopped Human retained IK");
}
}
int main(int argc,char** argv){
    if(argc!=2)return 2;
    try{
        Resources resources;Listener listener;
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime),"cannot load Runtime");
        runtime->SetResourceProvider(&resources);
        auto* scene=runtime->CreateScene("Synthetic joint checks");
        runtime->RegisterListener(&listener);
        Generic(*runtime,*scene,resources);Human(*scene,resources);
        Check(listener.Signals==0,"joint preview dispatched IK, root motion or animation events");
        runtime->UnregisterListener(&listener);runtime->SetResourceProvider(nullptr);
        std::cout<<"Joint ownership, binding, attachments, sampling and IK passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
