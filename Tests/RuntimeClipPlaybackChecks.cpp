#include "GRuntimeExport.h"
#include "AnimatorOperationProbe.h"
#include "RuntimeResourceApi.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <utility>

static const std::string Guid="0123456789abcdef0123456789abcdef";
static void Check(bool value,const std::string& message){if(!value)throw std::runtime_error(message);}
static bool Near(float a,float b){return std::fabs(a-b)<.002f;}
static constexpr int BoneCount=26;
static std::string JointPath(int i){return "/Root#0/Body#0/Character#0/UpperBody#0/Joint#"+std::to_string(i);}
class Resources final:public GRuntime::IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;int ClipLoads=0,ControllerLoads=0;bool InvalidClip=false,Reordered=false;
    std::uint64_t GetRevision()const override{return Revision;}
    bool LoadTexture(const GRuntime::ResourceReference&,GRuntime::TextureRenderData&,std::string&)override{return false;}
    bool LoadMesh(const GRuntime::ResourceReference&,GRuntime::MeshRenderData&,std::string&)override{return false;}
    bool LoadMaterial(const GRuntime::ResourceReference&,GRuntime::MaterialRenderData&,std::string&)override{return false;}
    bool LoadSkeleton(const GRuntime::ResourceReference& ref,GRuntime::SkeletonData& data,std::string&)override{
        data={};
        if(ref.LocalID==30){
            for(int i=0;i<BoneCount;++i)data.Nodes.push_back({JointPath(i),"Bone",i?(i-1)/2:-1,{}});
            return true;
        }
        data.Nodes={{"/bone","Bone",-1,{}}};
        if(ref.LocalID==20||ref.LocalID==21){
            data.Nodes.push_back({"/other","Other",-1,{}});
            data.Nodes.back().Transform.Position.X=9;
            if((ref.LocalID==21)!=Reordered)std::swap(data.Nodes[0],data.Nodes[1]);
        }
        return true;
    }
    bool LoadAnimationClip(const GRuntime::ResourceReference& reference,GRuntime::AnimationClipData& data,std::string& error)override{
        ++ClipLoads;if(reference.LocalID==99){error="Missing Clip";return false;}
        if(reference.LocalID==31||reference.LocalID==32){
            data={};data.Duration=1;data.SampleRate=30;
            for(int i=BoneCount;i--;)data.Tracks.push_back(JointPath(i));
            for(int k=0;k<=30;++k){
                GRuntime::AnimationFrame frame;frame.Time=float(k)/30;
                for(int i=BoneCount;i--;){
                    GRuntime::TransformPose pose;
                    pose.Position={float(i+k),0,0};
                    pose.Rotation={.6f*float(k)/30,0,0,1};
                    frame.Poses.push_back(pose);
                }
                data.Frames.push_back(std::move(frame));
            }
            return true;
        }
        data={};data.Duration=1;data.SampleRate=1;data.Tracks={InvalidClip?"/missing":"/bone"};
        if(reference.LocalID==5)data.Tracks={Reordered?"/bone":"/other"};
        const float offset=float(reference.LocalID-1)*20;
        GRuntime::AnimationFrame a,b;a.Time=0;b.Time=1;a.Poses.resize(1);b.Poses.resize(1);
        a.Poses[0].Position.X=offset;b.Poses[0].Position.X=offset+4;data.Frames={a,b};data.Events={{.25f,"Event","must not dispatch"}};return true;
    }
    bool LoadAnimatorController(const GRuntime::ResourceReference&,GRuntime::AnimatorControllerData& data,std::string&)override{
        ++ControllerLoads;data={};data.Parameters={{"Speed",GRuntime::AnimatorParameterType::Float,0},{"Go",GRuntime::AnimatorParameterType::Trigger,0}};
        GRuntime::AnimatorLayer layer;layer.Name="Base";layer.IKPass=true;layer.States={{"Idle",{Guid,1}},{"Other",{Guid,3}}};
        GRuntime::AnimatorTransition transition;transition.From=-1;transition.To=0;transition.Duration=0;transition.Conditions={{"Speed",GRuntime::AnimatorCompare::Less,1}};layer.Transitions={transition};data.Layers={layer};return true;
    }
};
class Listener final:public GRuntime::IRuntimeListener {
public:
    int Changes=0,Animations=0,IK=0,Root=0;
    void OnSceneNodeEvent(const GRuntime::SceneNodeEvent& event)override{if(event.Type==GRuntime::SceneNodeEventType::ComponentChanged)++Changes;}
    void OnAnimationEvent(const GRuntime::AnimationNotification&)override{++Animations;}
    void OnAnimatorIK(const GRuntime::AnimatorIKNotification&)override{++IK;}
    bool OnRootMotion(const GRuntime::RootMotionNotification&)override{++Root;return false;}
};
struct Character {GRuntime::IGameObject* Root;GRuntime::IGameObject* Bone;GRuntime::IAnimatorComponent* Animator;};
static Character Make(GRuntime::IScene& scene,bool controller){
    Character result;result.Root=scene.CreateGameObject("Model");result.Bone=scene.CreateGameObject("Bone",result.Root);result.Bone->GetTransform()->SetLocalPosition({7,0,0});
    result.Animator=result.Root->AddComponent<GRuntime::IAnimatorComponent>();result.Animator->SetSkeleton({Guid,10});
    if(controller)result.Animator->SetController({Guid,11});
    Check(result.Animator->SetNodeBindings({{"/bone",result.Bone->GetInstanceID()}}),"Cannot bind fixture bone");return result;
}
static float Position(const Character& character){return character.Bone->GetTransform()->GetWorldMatrix()(0,3);}

static void CheckTrackBindings(GRuntime::IGRuntime& runtime,Resources& resources,GRuntime::IScene& scene){
    // A sparse Clip can be shared even when two skeletons order their paths differently.
    auto a=Make(scene,false),b=Make(scene,false);
    auto* otherA=scene.CreateGameObject("Other",a.Root);
    auto* otherB=scene.CreateGameObject("Other",b.Root);
    a.Animator->SetSkeleton({Guid,20});
    b.Animator->SetSkeleton({Guid,21});
    for(auto [actor,other]:{std::pair{a,otherA},std::pair{b,otherB}}){
        Check(actor.Animator->SetNodeBindings({{"/other",other->GetInstanceID()},{"/bone",actor.Bone->GetInstanceID()}}),
              "Cannot bind reordered bones");
        Check(actor.Animator->PlayClip({Guid,2},.25f),"Cannot start sparse Clip");
    }
    runtime.Update(.25f);
    Check(Near(Position(a),22)&&Near(Position(b),22)&&Near(otherA->GetTransform()->GetWorldMatrix()(0,3),9)&&
          Near(otherB->GetTransform()->GetWorldMatrix()(0,3),9),"Shared sparse Clip lost track order or bind pose");
    Check(otherA->SetParent(nullptr,false)&&!a.Animator->SeekClip(.75f)&&Near(Position(a),22),
          "Detached last bone allowed partial pose writes");
    Check(a.Root->AddChild(otherA,false)&&a.Animator->SeekClip(.75f)&&Near(Position(a),23),
          "Reattached bone could not resume direct playback");
    Check(a.Animator->PlayClip({Guid,5},.25f)&&Near(Position(a),0)&&Near(otherA->GetTransform()->GetWorldMatrix()(0,3),81),
          "Changing Clip reused the previous track layout");
    resources.Reordered=true;++resources.Revision;
    runtime.Update(.25f);
    Check(Near(Position(a),82)&&Near(otherA->GetTransform()->GetWorldMatrix()(0,3),9)&&Near(Position(b),23),
          "Reimport retained a stale Clip or skeleton layout");
}

// Explicit benchmark only. No machine-dependent timing threshold in CTest.
static void MeasureCrowd(GRuntime::IGRuntime& runtime,GRuntime::IScene& scene){
    constexpr int actors=500;
    std::vector<GRuntime::IGameObject*> tails;
    for(int j=0;j<actors;++j){
        auto* root=scene.CreateGameObject("Actor");
        auto* animator=root->AddComponent<GRuntime::IAnimatorComponent>();
        animator->SetSkeleton({Guid,30});
        std::vector<GRuntime::AnimationNodeBinding> bindings;
        std::vector<GRuntime::IGameObject*> nodes;
        for(int i=0;i<BoneCount;++i){
            auto* node=scene.CreateGameObject("Bone",i?nodes[(i-1)/2]:root);
            nodes.push_back(node);
            bindings.push_back({JointPath(i),node->GetInstanceID()});
        }
        tails.push_back(nodes.back());
        Check(animator->SetNodeBindings(bindings)&&animator->PlayClip({Guid,std::uint64_t(31+j%2)},float(j)/actors,1,true),
              "Cannot initialize independent direct playback");
    }
    std::vector<double> elapsed;
    double checksum=0;
    for(int frame=-15;frame<100;++frame){
        const auto start=std::chrono::steady_clock::now();
        runtime.Update(1.f/60);
        const auto end=std::chrono::steady_clock::now();
        if(frame>=0)elapsed.push_back(std::chrono::duration<double,std::milli>(end-start).count());
        for(auto* tail:tails)checksum+=tail->GetTransform()->GetWorldMatrix()(0,3);
    }
    std::sort(elapsed.begin(),elapsed.end());
    std::cout<<"Update ms mean "<<std::accumulate(elapsed.begin(),elapsed.end(),0.)/elapsed.size()
             <<" p50 "<<elapsed[49]<<" p95 "<<elapsed[94]<<" pose sum "<<std::fixed<<checksum<<'\n';
}

int main(int argc,char** argv){
    const bool measure=argc==3&&std::string(argv[2])=="--measure-crowd";
    if(argc!=2&&!measure)return 2;auto* runtime=Export(argv[1]);if(!runtime)return 3;
    try{
        Resources resources;runtime->SetResourceProvider(&resources);auto* scene=runtime->CreateScene("Direct clip");
        if(measure){
            MeasureCrowd(*runtime,*scene);
            runtime->SetResourceProvider(nullptr);delete runtime;return 0;
        }
        auto model=Make(*scene,true);auto* animator=model.Animator;
        Check(animator->Play("Idle",.5f)&&animator->SetTrigger("Go"),animator->GetLastError());runtime->Update(0);animator->Pause();
        const auto original=animator->GetPlaybackState();const auto controller=animator->GetController(),defaultClip=animator->GetDefaultClip();
        Listener listener;runtime->RegisterListener(&listener);
        using Kind=GRuntime::AnimatorOperationKind;
        Test::AnimatorOperationProbe probe;
        std::vector<GRuntime::AnimationClipPlaybackState> results;
        probe.Read=[&](const auto&){results.push_back(animator->GetClipPlaybackState());};
        Check(runtime->RegisterAnimatorOperationObserver(&probe),"Cannot observe direct clips");
        Check(animator->PlayClip({Guid,2},.25f),animator->GetLastError());runtime->Update(.25f);
        const auto snapshot=animator->GetClipPlaybackState();
        Check(animator->PlayClip({Guid,2},.25f)&&probe.Calls.size()==2&&results.size()==2&&
              probe.Calls[0].Kind==Kind::PlayClip&&probe.Calls[1].Kind==Kind::PlayClip&&
              probe.Calls[0].Clip==snapshot.Clip&&Near(probe.Calls[1].Seconds,.25f)&&
              Near(results[0].Time,.25f)&&Near(results[1].Time,.25f)&&
              animator->RestoreClipPlaybackState({})&&!animator->GetClipPlaybackState().Active&&
              animator->RestoreClipPlaybackState(snapshot)&&probe.Calls.size()==2,
              "Repeated clip starts or silent clip restoration lost");
        Check(Near(Position(model),22),"AnyState transition overrode direct Clip");
        auto playback=animator->GetClipPlaybackState();Check(playback.Active&&playback.Playing&&Near(playback.Time,.5f),"Direct Clip clock did not advance");
        const auto frozen=animator->GetPlaybackState();double parameter=0;
        Check(frozen.CurrentState==original.CurrentState&&Near(frozen.Time,original.Time),"Direct Clip changed Controller state/clock");
        Check(animator->GetParameter("Speed",parameter)&&parameter==0&&animator->GetParameter("Go",parameter)&&parameter==1,"Direct Clip changed parameters or consumed trigger");
        Check(animator->SetClipPlaybackPlaying(false)&&animator->SeekClip(.8f),animator->GetLastError());runtime->Update(.5f);
        Check(Near(Position(model),23.2f)&&Near(animator->GetClipPlaybackState().Time,.8f),"Pause or seek failed");
        Check(!animator->PlayClip({Guid,99})&&!animator->PlayClip({Guid,3},-1)&&!animator->SeekClip(-1),"Invalid Clip input accepted");
        Check(Near(Position(model),23.2f)&&animator->GetClipPlaybackState().Clip.LocalID==2,"Failed switch destroyed valid Clip preview");
        Check(animator->PlayClip({Guid,3},.9f,2,false),animator->GetLastError());runtime->Update(.2f);
        Check(Near(Position(model),44)&&!animator->GetClipPlaybackState().Playing&&Near(animator->GetClipPlaybackState().Time,1),"Non-loop endpoint/speed failed");
        Check(animator->PlayClip({Guid,2},.9f,2,true),animator->GetLastError());runtime->Update(.2f);Check(Near(Position(model),21.2f),"Loop wrap/speed failed");
        Check(animator->GetController()==controller&&animator->GetDefaultClip()==defaultClip&&animator->GetLoop()&&Near(animator->GetSpeed(),1),"Direct Clip changed authored settings");
        Check(listener.Changes==0&&listener.Animations==0&&listener.IK==0&&listener.Root==0,"Direct Clip emitted authoring/gameplay callbacks");
        animator->StopClip();runtime->Update(.5f);Check(!animator->GetClipPlaybackState().Active&&Near(Position(model),7),"StopClip failed to restore authoring pose and freeze Controller");
        Check(probe.Calls.size()==7&&probe.Calls[2].Kind==Kind::SetClipPlaybackPlaying&&!probe.Calls[2].Playing&&
              probe.Calls[3].Kind==Kind::SeekClip&&Near(probe.Calls[3].Seconds,.8f)&&
              !probe.Calls[4].Loop&&Near(probe.Calls[4].Speed,2)&&probe.Calls[5].Loop&&
              probe.Calls[6].Kind==Kind::StopClip&&!results.back().Active,
              "Invalid call, natural end or loop generated a spurious operation");
        animator->Resume();runtime->Update(0);Check(!animator->GetClipPlaybackState().Active&&Near(Position(model),2),"Controller cannot resume after Clip playback");animator->Stop();
        Check(animator->PlayClip({Guid,2},1.25f)&&Near(probe.Calls.back().Seconds,1.25f)&&
              Near(results.back().Time,.25f)&&animator->Play("Idle")&&probe.Calls.size()==11&&
              probe.Calls.back().Kind==Kind::Play&&!results.back().Active,
              "Switching playback modes reported internal calls or lost raw clip time");
        runtime->UnregisterAnimatorOperationObserver(&probe);
        const int controllerLoads=resources.ControllerLoads;auto standalone=Make(*scene,false);
        Check(standalone.Animator->PlayClip({Guid,2},.25f),standalone.Animator->GetLastError());runtime->Update(.25f);
        Check(Near(Position(standalone),22)&&resources.ControllerLoads==controllerLoads,"Clip-only playback required Controller or DefaultClip");
        const int clipLoads=resources.ClipLoads;++resources.Revision;runtime->Update(.1f);
        Check(standalone.Animator->GetClipPlaybackState().Active&&resources.ClipLoads>clipLoads,"Hot reload did not revalidate direct Clip resources");
        Check(animator->Play("Idle"),animator->GetLastError());Check(animator->PlayClip({Guid,2}),animator->GetLastError());
        ++resources.Revision;runtime->Update(.1f);animator->Stop();Check(!animator->GetClipPlaybackState().Active&&Near(Position(model),7),"Stop after direct resource reload retained stale Controller/pose data");
        standalone.Animator->SetDefaultClip({Guid,1});Check(!standalone.Animator->GetClipPlaybackState().Active&&!standalone.Bone->GetTransform()->IsAnimationDriven(),"Configuration replacement retained temporary pose");
        Check(standalone.Animator->PlayClip({Guid,2}),standalone.Animator->GetLastError());Check(scene->DestroyGameObject(standalone.Bone),"Cannot delete fixture bone");runtime->Update(.1f);
        Check(!standalone.Animator->GetClipPlaybackState().Active,"Deleting a bound bone did not stop direct playback");
        Check(animator->PlayClip({Guid,2}),animator->GetLastError());resources.InvalidClip=true;++resources.Revision;runtime->Update(.1f);
        Check(!animator->GetClipPlaybackState().Active&&!animator->GetLastError().empty()&&Near(Position(model),7),"Invalid reimport left a stale direct pose");
        resources.InvalidClip=false;++resources.Revision;
        auto* background=runtime->CreateScene("Suspended animation");auto suspendedModel=Make(*background,false);auto active=Make(*scene,false);
        Check(suspendedModel.Animator->PlayClip({Guid,2},.1f)&&active.Animator->PlayClip({Guid,2},.1f),"Cannot prepare scene-isolated animation");
        const float frozenPosition=Position(suspendedModel);background->SetSimulationEnabled(false);runtime->Update(.25f);
        Check(Near(suspendedModel.Animator->GetClipPlaybackState().Time,.1f)&&Near(Position(suspendedModel),frozenPosition)&&
              Near(active.Animator->GetClipPlaybackState().Time,.35f)&&background->IsActiveInHierarchy()&&suspendedModel.Root->IsActiveInHierarchy(),
            "Animation preview advanced the disabled background scene or hid its rendered objects");
        background->SetSimulationEnabled(true);runtime->Update(.1f);
        Check(Near(suspendedModel.Animator->GetClipPlaybackState().Time,.2f),"Resuming scene simulation did not resume its animator");
        CheckTrackBindings(*runtime,resources,*scene);
        runtime->UnregisterListener(&listener);runtime->SetResourceProvider(nullptr);delete runtime;std::cout<<"Direct Clip playback isolation, switching, seeking and lifecycle checks passed\n";return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';delete runtime;return 1;}
}
