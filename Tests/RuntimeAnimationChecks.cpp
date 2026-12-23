#include "GRuntimeExport.h"
#include "RuntimeResourceApi.h"
#include "RuntimePropertyObserver.h"
#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>

static void Check(bool value,const std::string& message){if(!value)throw std::runtime_error(message);}
static bool Near(float a,float b){return std::fabs(a-b)<.002f;}
static const std::string Guid="0123456789abcdef0123456789abcdef";
class Resources final : public GRuntime::IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;
    std::map<std::uint64_t,std::uint64_t> ResourceRevisions{{1,1},{10,1},{11,1}};
    int SkeletonLoads=0,ClipLoads=0,ControllerLoads=0;
    bool InvalidClip=false,InvalidController=false,InvalidModel=false;
    std::uint64_t GetRevision()const override{return Revision;}
    std::uint64_t GetResourceRevision(const GRuntime::ResourceReference& reference)const override {
        const auto found=ResourceRevisions.find(reference.LocalID);
        return found==ResourceRevisions.end()?1:found->second;
    }
    bool LoadTexture(const GRuntime::ResourceReference&,GRuntime::TextureRenderData&,std::string&)override{return false;}
    bool LoadMaterial(const GRuntime::ResourceReference&,GRuntime::MaterialRenderData&,std::string&)override{return false;}
    bool LoadMesh(const GRuntime::ResourceReference&,GRuntime::MeshRenderData& data,std::string&)override{data={};data.Bones.push_back({"/Root#0/Bone#0",{}});return true;}
    bool LoadSkeleton(const GRuntime::ResourceReference&,GRuntime::SkeletonData& data,std::string&)override{
        ++SkeletonLoads;data={};data.Nodes.push_back({"/Root#0","Root",-1,{}});data.Nodes.push_back({"/Root#0/Bone#0","Bone",0,{}});return true;
    }
    bool LoadAnimationClip(const GRuntime::ResourceReference& ref,GRuntime::AnimationClipData& data,std::string&)override{
        ++ClipLoads;data={};data.Duration=1;data.SampleRate=1;data.Tracks={"/Root#0","/Root#0/Bone#0"};
        GRuntime::AnimationFrame a,b;a.Time=0;b.Time=1;a.Poses.resize(2);b.Poses.resize(2);
        a.Poses[1].Position.X=float(ref.LocalID-1)*10;b.Poses[1].Position.X=float(ref.LocalID)*10;
        // Equivalent q/-q samples must interpolate without a spin or zero quaternion.
        b.Poses[1].Rotation={0,0,0,-1};data.Frames={a,b};if(InvalidClip)data.Frames[1].Time=-1;return true;
    }
    bool LoadAnimatorController(const GRuntime::ResourceReference&,GRuntime::AnimatorControllerData& data,std::string&)override{
        ++ControllerLoads;data={};data.Layers.resize(1);data.Layers[0].Name="Base Layer";data.Parameters={{"Speed",GRuntime::AnimatorParameterType::Float,0},{"Go",GRuntime::AnimatorParameterType::Trigger,0},{"Flag",GRuntime::AnimatorParameterType::Bool,0},{"Index",GRuntime::AnimatorParameterType::Int,0}};
        for(int i=0;i<3;++i){GRuntime::AnimatorState state;state.Name=i==0?"Idle":i==1?"Run":"Jump";state.Clip={Guid,std::uint64_t(i+1)};data.Layers[0].States.push_back(state);}
        GRuntime::AnimatorTransition run;run.From=0;run.To=1;run.Duration=.2f;run.Conditions.push_back({"Speed",GRuntime::AnimatorCompare::Greater,.5});data.Layers[0].Transitions.push_back(run);
        GRuntime::AnimatorTransition jump;jump.From=-1;jump.To=2;jump.Duration=0;jump.Conditions.push_back({"Go",GRuntime::AnimatorCompare::If,0});data.Layers[0].Transitions.push_back(jump);
        GRuntime::AnimatorTransition exit;exit.From=2;exit.To=0;exit.HasExitTime=true;exit.ExitTime=.75f;exit.Duration=0;data.Layers[0].Transitions.push_back(exit);
        GRuntime::AnimatorState blend;blend.Name="Blend";blend.BlendParameter="Speed";blend.Motions={{{Guid,1},0,1},{{Guid,2},1,1}};data.Layers[0].States.push_back(blend);
        if(InvalidController)data.Layers[0].Transitions[0].To=999;return true;
    }
    bool LoadModel(const GRuntime::ResourceReference&,GRuntime::ModelData& data,std::string&)override{
        data={};data.Skeleton={Guid,10};data.Animations={{Guid,1}};
        GRuntime::ModelNode child;child.Path="/Root#0/Bone#0";child.Name="Bone";child.Parent=1;child.Mesh={Guid,20};
        GRuntime::ModelNode parent;parent.Path="/Root#0";parent.Name="Root";parent.Parent=InvalidModel?0:-1;
        data.Nodes={child,parent};return true;
    }
};
class Events final : public GRuntime::IRuntimeListener {
public:int Changes=0;void OnSceneNodeEvent(const GRuntime::SceneNodeEvent& e)override{if(e.Type==GRuntime::SceneNodeEventType::ComponentChanged)++Changes;}
};
class PlaybackObserver final : public GRuntime::IRuntimeDetailedPropertyObserver {
public:
    unsigned Changes=0;
    void OnRuntimeObjectPropertiesChanged(std::uint64_t,std::uint64_t,GRuntime::RuntimePropertyChange changes) override {
        if(GRuntime::HasRuntimePropertyChange(changes,GRuntime::RuntimePropertyChange::AnimationPlayback))++Changes;
    }
};
class PoseObserver final : public GRuntime::IRuntimePropertyObserver {
public:
    unsigned Changes=0;
    void OnRuntimeObjectPropertiesChanged(std::uint64_t,std::uint64_t) override {++Changes;}
};
struct Character{GRuntime::IGameObject* Root;GRuntime::IGameObject* Bone;GRuntime::IAnimatorComponent* Animator;};
static Character Create(GRuntime::IScene& scene){
    Character c;c.Root=scene.CreateGameObject("Character");auto* importedRoot=scene.CreateGameObject("Root",c.Root);c.Bone=scene.CreateGameObject("Bone",importedRoot);
    c.Animator=c.Root->AddComponent<GRuntime::IAnimatorComponent>();Check(c.Animator,"Animator factory is unavailable");
    c.Animator->SetSkeleton({Guid,10});c.Animator->SetController({Guid,11});Check(c.Animator->SetNodeBindings({{"/Root#0",importedRoot->GetInstanceID()},{"/Root#0/Bone#0",c.Bone->GetInstanceID()}}),"Explicit skeleton binding failed");return c;
}

static void CheckBindingLifecycle(GRuntime::IGRuntime& runtime) {
    using namespace GRuntime;
    auto* scene=runtime.CreateScene("External animation bindings");
    auto* foreign=runtime.CreateScene("Other animation scene");
    auto* firstBone=scene->CreateGameObject("Old external bone");
    auto* boneParent=scene->CreateGameObject("External bone parent");
    auto* secondBone=scene->CreateGameObject("New external bone",boneParent);
    auto* first=scene->CreateGameObject("First animator");
    auto* second=scene->CreateGameObject("Second animator");
    auto* firstAnimator=first->AddComponent<IAnimatorComponent>();
    auto* secondAnimator=second->AddComponent<IAnimatorComponent>();
    auto* mesh=scene->CreateGameObject("External skinned renderer")->AddComponent<ISkinnedMeshRendererComponent>();
    Check(firstAnimator&&secondAnimator&&mesh,"Unable to create reverse binding fixtures");
    Check(firstAnimator->SetNodeBindings({{"/bone",firstBone->GetInstanceID()}})&&
          firstAnimator->SetNodeBindings({{"/bone",secondBone->GetInstanceID()}})&&
          secondAnimator->SetNodeBindings({{"/bone",secondBone->GetInstanceID()}}),
          "Cannot remap or share an external bone");
    auto* foreignBone=foreign->CreateGameObject("Foreign bone");
    Check(!secondAnimator->SetNodeBindings({{"/bone",foreignBone->GetInstanceID()}}),
          "A cross-scene animation binding was accepted");
    Check(mesh->SetAnimatorObjectID(first->GetInstanceID())&&mesh->SetAnimatorObjectID(second->GetInstanceID()),
          "Cannot retarget an external skinned renderer");
    Check(scene->DestroyGameObject(firstBone)&&first->RemoveComponent<IAnimatorComponent>(),
          "Cannot remove replaced binding targets");
    std::uint64_t resolved=0;
    Check(secondAnimator->ResolveBone("/bone",resolved)&&resolved==secondBone->GetInstanceID()&&
          mesh->GetAnimatorObjectID()==second->GetInstanceID(),"Removing replaced bindings affected their current targets");
    Check(boneParent->SetParent(nullptr,false)&&!secondAnimator->ResolveBone("/bone",resolved),
          "Detached external bone still resolved");
    Check(scene->AddChild(boneParent,false)&&secondAnimator->ResolveBone("/bone",resolved),
          "Reattaching external bone lost its binding");
    Check(scene->DestroyGameObject(boneParent)&&secondAnimator->GetNodeBindings().front().ObjectID==0,
          "Removing a bound subtree did not clear its external owner");
    Check(scene->DestroyGameObject(second)&&mesh->GetAnimatorObjectID()==0,
          "Removing the current external animator did not clear its skinned renderer");

    auto* detachedAnimator=runtime.CreateGameObject("Detached animator");
    auto* detachedMesh=runtime.CreateGameObject("Detached skin");
    auto* detachedSkin=detachedMesh->AddComponent<ISkinnedMeshRendererComponent>();
    const auto detachedAnimatorID=detachedAnimator->GetInstanceID();
    Check(detachedAnimator->AddComponent<IAnimatorComponent>()&&
          detachedSkin->SetAnimatorObjectID(detachedAnimatorID)&&
          scene->AddChild(detachedAnimator,false)&&foreign->AddChild(detachedMesh,false),
          "Cannot stage the temporarily inaccessible animation owner");
    std::string error;
    Check(runtime.ParkAuthoringScenes({foreign->GetInstanceID()},error)&&
          detachedAnimator->RemoveComponent<IAnimatorComponent>()&&
          runtime.RestoreAuthoringScenes(error),error);
    Check(detachedSkin->GetAnimatorObjectID()==detachedAnimatorID&&
          detachedMesh->SetParent(nullptr,false)&&scene->AddChild(detachedMesh,false)&&
          detachedAnimator->AddComponent<IAnimatorComponent>()&&
          detachedAnimator->RemoveComponent<IAnimatorComponent>()&&detachedSkin->GetAnimatorObjectID()==0,
          "A temporarily inaccessible skin lost its removal tracking");
    Check(runtime.DestroyScene(scene)&&runtime.DestroyScene(foreign),"Cannot retire animation binding fixtures");
}

int main(int argc,char** argv){
    if(argc!=2)return 2;
    auto* runtime=Export(argv[1]);if(!runtime)return 3;
    Resources resources;runtime->SetResourceProvider(&resources);
    try{
        auto* scene=runtime->CreateScene("Animation");auto first=Create(*scene),second=Create(*scene);
        PoseObserver observer;
        Check(runtime->RegisterObjectPropertyObserver(first.Bone->GetInstanceID(),&observer),"Cannot observe animated bone properties");
        Check(first.Animator->Play("Idle",.5f),first.Animator->GetLastError());
        Check(second.Animator->Play("Idle",.2f),second.Animator->GetLastError());
        Check(Near(first.Bone->GetTransform()->GetWorldMatrix()(0,3),5),"Pose interpolation is incorrect");
        Check(Near(second.Bone->GetTransform()->GetWorldMatrix()(0,3),2),"Characters share playback state");
        Check(Near(first.Bone->GetTransform()->GetLocalPosition().X,0),"Animation overwrote authoring TRS");
        Check(resources.SkeletonLoads==1&&resources.ControllerLoads==1,"Immutable resources were not shared");
        Events events;runtime->RegisterListener(&events);runtime->Update(0);events.Changes=0;
        Check(observer.Changes==1,"Animated pose did not push selected-object changes");observer.Changes=0;
        first.Animator->Pause();runtime->Update(.1f);
        Check(Near(first.Bone->GetTransform()->GetWorldMatrix()(0,3),5)&&Near(second.Bone->GetTransform()->GetWorldMatrix()(0,3),3),"Pause or instance isolation failed");
        Check(events.Changes==0,"Animation evaluation emitted authoring change events");
        Check(observer.Changes==0,"Unchanged paused bone emitted live property changes");
        Check(!first.Animator->SetBool("Speed",true),"Parameter type mismatch was accepted");
        Check(first.Animator->SetInt("Index",2)&&first.Animator->SetBool("Flag",true),"Typed parameters failed");
        const auto beforeImport=first.Animator->GetPlaybackState();
        const int skeletonLoads=resources.SkeletonLoads,clipLoads=resources.ClipLoads,controllerLoads=resources.ControllerLoads;
        ++resources.Revision;runtime->Update(0);
        double retainedFlag=0;
        Check(resources.SkeletonLoads==skeletonLoads&&resources.ClipLoads==clipLoads&&resources.ControllerLoads==controllerLoads&&
              first.Animator->GetParameter("Flag",retainedFlag)&&retainedFlag==1&&
              first.Animator->GetPlaybackState().Playing==beforeImport.Playing&&
              Near(first.Animator->GetPlaybackState().Time,beforeImport.Time),
              "Unrelated resource import reloaded animations or reset playback/parameters");
        Check(first.Animator->CrossFade("Run",.2f),first.Animator->GetLastError());runtime->Update(.1f);
        const auto transition=first.Animator->GetPlaybackState();
        Check(transition.ReplaySequence>beforeImport.ReplaySequence&&transition.Playing&&
              transition.NextState=="Run"&&Near(transition.NextTime,.1f)&&Near(transition.NextNormalizedTime,.1f)&&
              Near(transition.TransitionElapsed,.1f)&&Near(transition.TransitionSeconds,.2f)&&
              Near(transition.TransitionWeight,.5f)&&transition.Loop&&Near(transition.LayerWeight,1),
              "Transition readback lost replay identity, timing or layer configuration");
        Check(Near(first.Bone->GetTransform()->GetWorldMatrix()(0,3),8.5f),"CrossFade did not sample both advancing clips");
        Check(observer.Changes==1,"CrossFade pose change did not notify the selected bone");
        runtime->UnregisterObjectPropertyObserver(first.Bone->GetInstanceID(),&observer);
        Check(first.Animator->CrossFade("Jump",.2f),first.Animator->GetLastError());runtime->Update(0);
        Check(Near(first.Bone->GetTransform()->GetWorldMatrix()(0,3),8.5f),"Interrupted crossfade discarded the mixed pose");
        runtime->Update(.2f);Check(first.Animator->GetPlaybackState().CurrentState=="Jump","CrossFade completion failed");
        PlaybackObserver playback;
        Check(runtime->RegisterObjectPropertyObserver(first.Root->GetInstanceID(),&playback),"Cannot observe playback");
        Check(first.Animator->Play("Idle"),"Cannot restart Idle");
        const auto initial=first.Animator->GetPlaybackState();
        Check(first.Animator->Play("Idle")&&first.Animator->GetPlaybackState().ReplaySequence>initial.ReplaySequence,
              "Same-state Play did not advance replay sequence");
        Check(first.Animator->SetTrigger("Go"),"Cannot set Trigger");runtime->ProcessPendingEvents();
        playback.Changes=0;runtime->Update(.01f);
        Check(playback.Changes==1,"Automatic transition did not notify the subscribed Animator");
        runtime->UnregisterObjectPropertyObserver(first.Root->GetInstanceID(),&playback);
        Check(first.Animator->GetPlaybackState().CurrentState=="Jump","AnyState trigger transition failed");double parameter=1;Check(first.Animator->GetParameter("Go",parameter)&&parameter==0,"Trigger was not consumed");
        const auto automatic=first.Animator->GetPlaybackState();
        auto malformed=automatic;malformed.Parameters.at(0).Name="missing";
        Check(!first.Animator->RestorePlaybackState(malformed)&&
              first.Animator->GetPlaybackState().ReplaySequence==automatic.ReplaySequence,
              "Invalid playback state mutated the active clock");
        Check(automatic.ReplaySequence>transition.ReplaySequence&&
              first.Animator->RestorePlaybackState(transition)&&
              first.Animator->GetPlaybackState().ReplaySequence==transition.ReplaySequence&&
              Near(first.Animator->GetPlaybackState().NextTime,.1f)&&
              first.Animator->RestorePlaybackState(automatic),"Transition round trip failed");
        runtime->Update(3.3f);Check(first.Animator->GetPlaybackState().CurrentState=="Idle","ExitTime skipped a threshold across several loops");
        Check(first.Animator->SetFloat("Speed",.5f)&&first.Animator->Play("Blend",.5f),"Cannot play 1D BlendTree");
        Check(Near(first.Bone->GetTransform()->GetWorldMatrix()(0,3),10),"1D BlendTree pose blend failed");
        first.Bone->GetTransform()->SetLocalPosition({7,0,0});first.Animator->Stop();Check(Near(first.Bone->GetTransform()->GetWorldMatrix()(0,3),7),"Stop did not restore authoring pose");
        first.Animator->Pause();Check(first.Animator->Play("Idle"),"Cannot play before hot reload");++resources.ResourceRevisions[10];++resources.Revision;runtime->Update(.1f);Check(resources.SkeletonLoads==2&&resources.ControllerLoads==1,"Skeleton hot reload invalidated unrelated Controller data or reused the old Skeleton");
        Check(scene->DestroyGameObject(first.Bone),"Cannot remove a bound bone");runtime->Update(.1f);Check(!first.Animator->GetPlaybackState().Playing&&!first.Animator->GetLastError().empty(),"Deleted bone did not stop safely");
        std::string error;auto* instance=runtime->InstantiateModel(scene,{Guid,40},nullptr,error);Check(instance,error);
        auto* animator=instance->GetComponent<GRuntime::IAnimatorComponent>();Check(animator&&animator->GetNodeBindings().size()==2,"Model did not create a bound Animator");
        auto* node=instance->FindChild("Root")->FindChild("Bone");auto* geometry=node->GetChild(0);Check(geometry->GetComponent<GRuntime::ISkinnedMeshRendererComponent>(),"Model did not create a skinned mesh renderer");
        Check(animator->Play("Default",.5f),animator->GetLastError());
        std::vector<GRuntime::Mat4> matrices;Check(geometry->GetComponent<GRuntime::ISkinnedMeshRendererComponent>()->GetSkinMatrices({{"/Root#0/Bone#0",{}}},matrices,error),error);
        Check(Near(matrices[0](0,3),0),"Mesh-local bone palette contains object transform twice");
        const auto count=scene->GetChildCount();resources.InvalidModel=true;Check(!runtime->InstantiateModel(scene,{Guid,40},nullptr,error)&&scene->GetChildCount()==count,"Invalid model partially mutated the scene");
        resources.InvalidClip=true;++resources.ResourceRevisions[1];++resources.Revision;Check(!second.Animator->Play("Idle")&&!second.Animator->GetLastError().empty(),"Malformed changed Clip was accepted");
        CheckBindingLifecycle(*runtime);
        runtime->UnregisterListener(&events);runtime->SetResourceProvider(nullptr);delete runtime;runtime=nullptr;
        std::cout<<"Runtime animation, model instantiation and isolation checks passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';delete runtime;return 1;}
}
