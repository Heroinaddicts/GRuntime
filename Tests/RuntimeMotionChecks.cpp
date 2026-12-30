#include "GRuntimeExport.h"
#include "RuntimeResourceApi.h"
#include "Math/TransformMath.h"
#include <cmath>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <thread>

static const std::string Guid="0123456789abcdef0123456789abcdef";
static void Check(bool value,const std::string& message){if(!value)throw std::runtime_error(message);}
static bool Near(double a,double b){return std::fabs(a-b)<.003f;}
class Resources final : public GRuntime::IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;bool BadMotion=false,BoundaryEvents=false,LongSecondClip=false;
    std::uint64_t GetRevision()const override{return Revision;}
    bool LoadMesh(const GRuntime::ResourceReference&,GRuntime::MeshRenderData&,std::string&)override{return false;}
    bool LoadMaterial(const GRuntime::ResourceReference&,GRuntime::MaterialRenderData&,std::string&)override{return false;}
    bool LoadTexture(const GRuntime::ResourceReference&,GRuntime::TextureRenderData&,std::string&)override{return false;}
    bool LoadSkeleton(const GRuntime::ResourceReference&,GRuntime::SkeletonData& data,std::string&)override {
        data={};data.Nodes={{"/Root","Root",-1,{}},{"/Root/Bone","Bone",0,{{0,1,0},{},{1,1,1}}}};return true;
    }
    bool LoadAnimationClip(const GRuntime::ResourceReference& ref,GRuntime::AnimationClipData& data,std::string&)override {
        data={};data.Duration=LongSecondClip&&ref.LocalID==2?2:1;data.SampleRate=2;data.Tracks={"/Root","/Root/Bone"};data.RootMotionNodePath="/Root";
        const float speed=ref.LocalID==2?3:1;
        for(int i=0;i<3;++i){const float time=i*.5f*data.Duration;GRuntime::Quaternion rotation;
            if(ref.LocalID==3)rotation={0,std::sin(time*GRuntime::Pi/4),0,std::cos(time*GRuntime::Pi/4)};
            const GRuntime::Vector3 position=ref.LocalID==4?GRuntime::Vector3{0,0,time*speed}:GRuntime::Vector3{time*speed,0,0};
            GRuntime::AnimationFrame frame;frame.Time=time;frame.Poses={{position,rotation,{1,1,1}},{{0,1,0},{},{1,1,1}}};
            if(ref.LocalID==5) {
                auto& bone=frame.Poses[1];bone.Rotation={0,std::sin(time*GRuntime::Pi/4),0,std::cos(time*GRuntime::Pi/4)};
                bone.Scale=i==0?GRuntime::Vector3{-1,2,3}:GRuntime::Vector3{};
            }
            data.Frames.push_back(frame);data.RootMotion.push_back({position,rotation});}
        data.Events=BoundaryEvents?std::vector<GRuntime::AnimationEventData>{{0,"Start",""},{1,"End",""}}:std::vector<GRuntime::AnimationEventData>{{.25f,"Foot","left"},{.75f,"Foot","right"}};if(BadMotion)data.RootMotion.pop_back();return true;
    }
    bool LoadAnimatorController(const GRuntime::ResourceReference&,GRuntime::AnimatorControllerData& data,std::string&)override {
        data={};data.Layers.resize(1);data.Layers[0].Name="Base Layer";data.Parameters={{"Speed",GRuntime::AnimatorParameterType::Float,.5},{"Go",GRuntime::AnimatorParameterType::Trigger,0}};
        for(int i=0;i<3;++i){GRuntime::AnimatorState state;state.Name=i==0?"Walk":i==1?"Run":"Turn";state.Clip={Guid,std::uint64_t(i+1)};data.Layers[0].States.push_back(state);}
        GRuntime::AnimatorState forward;forward.Name="Forward";forward.Clip={Guid,4};data.Layers[0].States.push_back(forward);
        GRuntime::AnimatorState cameraPose;cameraPose.Name="CameraPose";cameraPose.Clip={Guid,5};cameraPose.Loop=false;data.Layers[0].States.push_back(cameraPose);
        GRuntime::AnimatorState blend;blend.Name="Blend";blend.BlendParameter="Speed";blend.Motions={{{Guid,1},0,1},{{Guid,2},1,1}};data.Layers[0].States.push_back(blend);
        GRuntime::AnimatorTransition go;go.From=0;go.To=1;go.Duration=.2f;go.Conditions={{"Go",GRuntime::AnimatorCompare::If,0}};data.Layers[0].Transitions.push_back(go);return true;
    }
};
class Listener final : public GRuntime::IRuntimeListener {
public:
    const std::thread::id Thread=std::this_thread::get_id();int Changes=0,RootCalls=0;bool Handled=false;
    std::vector<GRuntime::AnimationNotification> Events;
    std::function<void()> RootAction,EventAction;
    void OnSceneNodeEvent(const GRuntime::SceneNodeEvent& event)override{if(event.Type==GRuntime::SceneNodeEventType::ComponentChanged)++Changes;}
    void OnAnimationEvent(const GRuntime::AnimationNotification& event)override {
        Check(std::this_thread::get_id()==Thread,"Event dispatched on a different thread");Events.push_back(event);if(EventAction){const auto action=EventAction;EventAction={};action();}
    }
    bool OnRootMotion(const GRuntime::RootMotionNotification&)override {
        Check(std::this_thread::get_id()==Thread,"Root motion dispatched on a different thread");++RootCalls;if(RootAction){const auto action=RootAction;RootAction={};action();}return Handled;
    }
};
struct Character {GRuntime::IGameObject* Object;GRuntime::IGameObject* Root;GRuntime::IAnimatorComponent* Animator;};
static Character Make(GRuntime::IScene& scene){
    auto* object=scene.CreateGameObject("Character");object->GetTransform()->SetLocalPosition({10,0,0});
    auto* root=scene.CreateGameObject("Root",object);auto* bone=scene.CreateGameObject("Bone",root);
    auto* animator=object->AddComponent<GRuntime::IAnimatorComponent>();
    animator->SetSkeleton({Guid,10});animator->SetController({Guid,11});animator->SetNodeBindings({{"/Root",root->GetInstanceID()},{"/Root/Bone",bone->GetInstanceID()}});
    return {object,root,animator};
}
static void CheckCameraYaw(GRuntime::ICameraComponent& camera,float radians) {
    const auto world=camera.GetGameObject()->GetTransform()->GetWorldMatrix();
    const GRuntime::Quaternion rotation{0,std::sin(radians*.5f),0,std::cos(radians*.5f)};
    const auto pose=GRuntime::RuntimeMath::ComposeTRSd({world(0,3),world(1,3),world(2,3)},rotation,{1,1,1});
    GRuntime::Mat4d expected,actual;
    Check(GRuntime::RuntimeMath::TryInverseAffine(pose,expected),"Expected camera pose was not invertible");
    for(unsigned column=0;column<4;++column)expected(2,column)=-expected(2,column);
    Check(camera.GetViewMatrix(actual),"Animated negative/zero scale invalidated camera view");
    for(unsigned index=0;index<16;++index)Check(std::fabs(actual.Data[index]-expected.Data[index])<.0005f,
        "Camera reconstructed animation rotation from signed/zero scale instead of its actual quaternion");
}
class PoseObserver final:public GRuntime::IRuntimePropertyObserver {
public:
    unsigned Calls=0;
    void OnRuntimeObjectPropertiesChanged(std::uint64_t,std::uint64_t)override{++Calls;}
};
static void CheckAnimatedCameraScale(GRuntime::IGRuntime& runtime) {
    auto* scene=runtime.CreateScene("Animated camera scale");auto character=Make(*scene);
    auto* bone=character.Root->GetChild(0);auto* cameraObject=scene->CreateGameObject("Camera",bone);
    cameraObject->GetTransform()->SetLocalPosition({.2f,.3f,1});cameraObject->GetTransform()->SetLocalScale({-1,0,3});
    auto* camera=cameraObject->AddComponent<GRuntime::ICameraComponent>();Check(camera,"Cannot create animated camera");
    Check(character.Animator->PlayClip({Guid,5},0,1,false),character.Animator->GetLastError());
    CheckCameraYaw(*camera,0);
    Check(character.Animator->SeekClip(.5f),character.Animator->GetLastError());CheckCameraYaw(*camera,GRuntime::Pi*.25f);
    const auto zeroScaleMatrix=bone->GetTransform()->GetLocalMatrix();
    PoseObserver observer;Check(runtime.RegisterObjectPropertyObserver(bone->GetInstanceID(),&observer),"Cannot observe animated camera parent");
    runtime.Update(0);observer.Calls=0;
    Check(character.Animator->SeekClip(1),character.Animator->GetLastError());CheckCameraYaw(*camera,GRuntime::Pi*.5f);
    const auto rotatedZeroScaleMatrix=bone->GetTransform()->GetLocalMatrix();
    for(unsigned index=0;index<16;++index)Check(zeroScaleMatrix.Data[index]==rotatedZeroScaleMatrix.Data[index],
        "Fixture did not isolate a quaternion change hidden by zero scale");
    runtime.Update(0);Check(observer.Calls>0,"Zero-scale quaternion change failed to notify Runtime property observers");
    runtime.UnregisterObjectPropertyObserver(bone->GetInstanceID(),&observer);character.Animator->StopClip();
    Check(character.Animator->Play("CameraPose"),character.Animator->GetLastError());character.Animator->Pause();
    CheckCameraYaw(*camera,0);
    Check(character.Animator->Seek(.5f),character.Animator->GetLastError());CheckCameraYaw(*camera,GRuntime::Pi*.25f);
    Check(character.Animator->Seek(1),character.Animator->GetLastError());CheckCameraYaw(*camera,GRuntime::Pi*.5f);
    const auto cameraWorld=cameraObject->GetTransform()->GetWorldMatrix();
    Check(camera->LookAt({cameraWorld(0,3),cameraWorld(1,3),cameraWorld(2,3)+2}),
        "Camera LookAt under an animated parent failed");
    CheckCameraYaw(*camera,0);
    character.Animator->Stop();
    auto motion=Make(*scene);auto* motionCamera=motion.Object->AddComponent<GRuntime::ICameraComponent>();
    const float authoredYaw=GRuntime::Pi/6;
    Check(motion.Object->GetTransform()->SetLocalRotation({0,std::sin(authoredYaw*.5f),0,std::cos(authoredYaw*.5f)}),"Cannot author root-motion camera yaw");
    for(const auto scale:{GRuntime::Vector3{-1,2,3},GRuntime::Vector3{}}) {
        motion.Object->GetTransform()->SetLocalScale(scale);
        Check(motion.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject)&&motion.Animator->Play("Turn"),motion.Animator->GetLastError());
        runtime.Update(.5f);CheckCameraYaw(*motionCamera,authoredYaw+GRuntime::Pi*.25f);
        motion.Animator->Stop();CheckCameraYaw(*motionCamera,authoredYaw);
    }
    Check(runtime.DestroyScene(scene),"Cannot clean animated camera fixture");
}
static void CheckDistantRootMotion(GRuntime::IGRuntime& runtime) {
    auto* scene=runtime.CreateScene("Root motion at world offsets");
    for (double metres : {0.,10000.,100000.}) {
        auto character=Make(*scene);
        const GRuntime::Vector3d authored{-metres,metres,-metres};
        character.Object->GetTransform()->SetLocalPosition(authored);
        Check(character.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject) &&
              character.Animator->Play("Walk"),character.Animator->GetLastError());
        Listener listener;
        Check(runtime.RegisterListener(&listener),"Cannot subscribe to distant root motion");
        float step=static_cast<float>(metres);
        const auto submit=[&] { Check(character.Animator->ApplyRootMotionDelta({{step,0,0},{}}),"Solved motion was rejected"); };
        listener.RootAction=submit;
        runtime.Update(.1f);
        step=.0005f;
        listener.RootAction=submit;
        runtime.Update(.1f);
        const auto world=character.Object->GetTransform()->GetWorldMatrix().Translation();
        const double error=std::fabs(world.X-double(step));
        Check(error<1e-8 && world.Y==metres && world.Z==-metres,
              "Accumulated root motion lost 0.5 mm after long travel");
        runtime.UnregisterListener(&listener);
        character.Animator->Stop();
        Check(character.Object->GetTransform()->GetLocalPosition()==authored,"Root motion changed authored double translation");
        Check(scene->DestroyGameObject(character.Object),"Cannot release root-motion character");
        std::cout << "Root travel " << metres << " m, solved delta error " << error << " m\n";
    }
    Check(runtime.DestroyScene(scene),"Cannot release distant root-motion scene");
}
static void CheckListenerReplacement(GRuntime::IGRuntime& runtime) {
    auto* scene=runtime.CreateScene("Animation listener replacement");
    auto c=Make(*scene);
    Check(c.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject)&&c.Animator->Play("Walk"),
          c.Animator->GetLastError());
    runtime.Update(0);
    Listener first,replaced,last;
    Check(runtime.RegisterListener(&first)&&runtime.RegisterListener(&replaced)&&runtime.RegisterListener(&last),
          "Cannot register animation listeners");
    bool registered=false,submitted=false;
    first.EventAction=[&] {
        runtime.UnregisterListener(&replaced);
        registered=runtime.RegisterListener(&replaced);
        throw std::runtime_error("Listener failed after replacing a subscription");
    };
    last.RootAction=[&] { submitted=c.Animator->ApplyRootMotionDelta({{.125f,0,0},{}}); };
    runtime.Update(.8f);
    Check(registered&&first.Events.size()==2&&last.Events.size()==2&&last.Events[0].Payload=="left"&&
          last.Events[1].Payload=="right"&&replaced.Events.empty()&&!replaced.RootCalls&&
          first.RootCalls==1&&last.RootCalls==1&&submitted&&Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),10.125),
          "Re-registration received an old batch, changed marker order or interrupted solved motion");
    runtime.Update(.5f);
    Check(replaced.Events.size()==1&&replaced.Events[0].LoopIndex==1&&replaced.RootCalls==1,
          "Re-registered listener missed the next batch");
    first.EventAction=[&] { c.Animator->Pause(); };
    runtime.Update(.5f);
    Check(!c.Animator->GetPlaybackState().Playing&&last.Events.size()==3&&replaced.Events.size()==1&&
          first.RootCalls==2&&last.RootCalls==2&&replaced.RootCalls==1,
          "Pause inside a marker callback did not cancel the remaining marker and root callbacks");
    runtime.UnregisterListener(&first);runtime.UnregisterListener(&replaced);runtime.UnregisterListener(&last);
    Check(runtime.DestroyScene(scene),"Cannot clean animation listener fixture");
}
int main(int argc,char** argv){
    if(argc!=2)return 2;auto* runtime=Export(argv[1]);if(!runtime)return 3;Resources resources;runtime->SetResourceProvider(&resources);
    try {
        CheckDistantRootMotion(*runtime);
        CheckListenerReplacement(*runtime);
        auto* scene=runtime->CreateScene("Motion");auto c=Make(*scene);Listener listener;runtime->RegisterListener(&listener);
        Check(c.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject),"Cannot enable root motion");
        Check(c.Animator->Play("Walk"),c.Animator->GetLastError());runtime->Update(0);listener.Changes=0;listener.Events.clear();
        runtime->Update(2.4f);
        Check(Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),12.4f)&&Near(c.Root->GetTransform()->GetLocalMatrix()(0,3),0),"Root motion wrapped backwards or was applied twice");
        Check(Near(c.Object->GetTransform()->GetLocalPosition().X,10)&&listener.Changes==0,"Root motion modified authoring state");
        Check(c.Object->GetTransform()->IsAnimationDriven()&&listener.RootCalls==1,"Root motion was not a single runtime overlay");
        Check(listener.Events.size()==5&&listener.Events[4].LoopIndex==2&&listener.Events[0].Payload=="left","Looped event interval detection failed");
        c.Animator->Pause();listener.Events.clear();runtime->Update(1);Check(listener.Events.empty()&&Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),12.4f),"Pause emitted motion or events");
        Check(c.Animator->Seek(.5f),"Seek failed");runtime->Update(0);Check(listener.Events.empty()&&Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),12.4f),"Seek emitted historical movement or markers");
        c.Animator->Stop();Check(Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),10)&&!c.Object->GetTransform()->IsAnimationDriven(),"Stop did not restore source position");
        c.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ExtractOnly);c.Animator->Play("Walk");runtime->Update(.5f);
        Check(Near(c.Animator->GetRootMotionDelta().Translation.X,.5f)&&Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),10)&&Near(c.Root->GetTransform()->GetLocalMatrix()(0,3),0),"ExtractOnly moved the object or failed stripping");
        c.Animator->SetRootMotionMode(GRuntime::RootMotionMode::Disabled);c.Animator->Play("Walk");runtime->Update(.5f);
        Check(Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),10)&&Near(c.Root->GetTransform()->GetLocalMatrix()(0,3),.5f),"Disabled changed original animation");
        c.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject);c.Animator->Play("Walk");listener.Handled=true;runtime->Update(.5f);
        Check(Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),10),"Root motion applied despite listener takeover");listener.Handled=false;
        c.Animator->Stop();c.Animator->Play("Walk");
        Check(!c.Animator->ApplyRootMotionDelta({{.1f,0,0},{}}),"Solved root motion was accepted outside its callback");
        listener.RootAction=[&]{Check(c.Animator->ApplyRootMotionDelta({{.25f,0,0},{}}),"Cannot submit collision-solved delta");Check(!c.Animator->ApplyRootMotionDelta({{.25f,0,0},{}}),"Solved delta was accepted twice");};
        runtime->Update(.5f);Check(Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),10.25f)&&Near(c.Object->GetTransform()->GetLocalPosition().X,10),"Collision solution double-applied original movement or changed authoring TRS");
        c.Animator->Stop();c.Animator->Play("Walk");listener.RootAction=[&]{Check(c.Animator->ApplyRootMotionDelta({{.25f,0,0},{}}),"Cannot submit before pause");c.Animator->Pause();};
        runtime->Update(.5f);Check(Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),10),"Pause inside a callback applied stale solved motion");
        c.Animator->Stop();c.Animator->Play("Turn");runtime->Update(1.5f);
        const auto turned=c.Object->GetTransform()->GetWorldMatrix();Check(Near(turned(0,3),11)&&Near(turned(2,3),-.5f),"Rotation across a loop did not compose SE3 trajectory");
        c.Animator->Stop();c.Animator->Play("Walk");runtime->Update(0);listener.Events.clear();Check(c.Animator->CrossFade("Run",.2f),"Cannot crossfade");runtime->Update(.5f);
        Check(Near(c.Animator->GetRootMotionDelta().Translation.X,1.3f),"Long crossfade step integrated the wrong root velocity");
        int enters=0,exits=0;for(const auto& event:listener.Events){enters+=event.Type==GRuntime::AnimationNotificationType::StateEnter;exits+=event.Type==GRuntime::AnimationNotificationType::StateExit;}
        Check(enters==1&&exits==1&&c.Animator->GetPlaybackState().CurrentState=="Run","State transition notifications failed");
        c.Animator->Stop();c.Animator->SetFloat("Speed",.5f);c.Animator->Play("Blend");runtime->Update(.25f);Check(Near(c.Animator->GetRootMotionDelta().Translation.X,.5f),"1D blend did not blend root motion");
        c.Animator->Stop();
        auto coarse=Make(*scene),fine=Make(*scene);
        for(auto* animator:{coarse.Animator,fine.Animator}){animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject);animator->Play("Walk");animator->CrossFade("Run",1);}
        fine.Animator->Pause();listener.Events.clear();runtime->Update(1);
        Check(Near(coarse.Object->GetTransform()->GetWorldMatrix()(0,3),12),"One-step fade did not integrate average velocity");
        bool lateSource=false;for(const auto& event:listener.Events)if(event.Type==GRuntime::AnimationNotificationType::ClipEvent&&event.ObjectID==coarse.Object->GetInstanceID()&&event.State=="Walk"&&Near(event.Time,.75f))lateSource=Near(event.Weight,.25f);
        Check(lateSource,"Last crossfade segment lost a still-visible source marker");coarse.Animator->Pause();fine.Animator->Resume();
        for(int step=0;step<10;++step)runtime->Update(.1f);
        Check(Near(fine.Object->GetTransform()->GetWorldMatrix()(0,3),12),"Root motion depends on frame count for constant-velocity crossfade");
        coarse.Animator->Stop();fine.Animator->Stop();
        resources.BoundaryEvents=true;++resources.Revision;c.Animator->Play("Walk");runtime->Update(0);listener.Events.clear();runtime->Update(1);
        std::vector<GRuntime::AnimationNotification> boundary;for(const auto& event:listener.Events)if(event.Type==GRuntime::AnimationNotificationType::ClipEvent&&event.ObjectID==c.Object->GetInstanceID())boundary.push_back(event);
        Check(boundary.size()==3&&boundary[0].Name=="Start"&&boundary[0].LoopIndex==0&&boundary[1].Name=="End"&&boundary[1].LoopIndex==0&&boundary[2].Name=="Start"&&boundary[2].LoopIndex==1,"Loop boundary markers were emitted in the wrong cycle order");
        c.Animator->Stop();resources.BoundaryEvents=false;++resources.Revision;
        resources.LongSecondClip=true;++resources.Revision;c.Animator->SetFloat("Speed",.5f);c.Animator->Play("Blend");runtime->Update(.3f);
        const float phaseBefore=c.Animator->GetPlaybackState().NormalizedTime;Check(Near(phaseBefore,.2f),"Unexpected initial unequal-duration blend phase");
        Check(c.Animator->SetFloat("Speed",1)&&Near(c.Animator->GetPlaybackState().NormalizedTime,phaseBefore),"Blend parameter duration change jumped the playback phase");
        listener.Events.clear();runtime->Update(.1f);Check(Near(c.Animator->GetRootMotionDelta().Translation.X,.3f),"Blend parameter change caused root-motion jump");
        for(const auto& event:listener.Events)Check(event.Type!=GRuntime::AnimationNotificationType::ClipEvent,"Blend parameter change replayed already passed markers");
        c.Animator->Stop();resources.LongSecondClip=false;++resources.Revision;

        c.Animator->Play("Walk");listener.RootAction=[&]{c.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ExtractOnly);};runtime->Update(.2f);
        Check(Near(c.Object->GetTransform()->GetWorldMatrix()(0,3),10),"Mode change inside root callback applied stale pending motion");
        c.Animator->Stop();c.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject);
        auto second=Make(*scene);second.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject);second.Animator->Play("Walk");
        const auto secondID=second.Object->GetInstanceID();listener.RootAction=[&]{scene->DestroyGameObject(second.Object);};c.Animator->Stop();runtime->Update(.1f);Check(!runtime->QueryGameObject(secondID),"Root callback deletion did not defer safely");
        c.Animator->Play("Walk");listener.EventAction=[&]{c.Object->RemoveComponent<GRuntime::IAnimatorComponent>();};runtime->Update(.3f);
        Check(!c.Object->GetComponent<GRuntime::IAnimatorComponent>(),"Animation callback removal failed");
        auto burst=Make(*scene);burst.Animator->Play("Walk");runtime->Update(3000);Check(!burst.Animator->GetPlaybackState().Playing&&burst.Animator->GetLastError().find("4096")!=std::string::npos,"Event burst was silently dropped or unbounded");
        runtime->UnregisterListener(&listener);
        Check(runtime->DestroyScene(scene),"Cannot clean animation fixture");
        auto* forwardScene=runtime->CreateScene("Unity forward root motion");
        auto straight=Make(*forwardScene),turnedForward=Make(*forwardScene);
        straight.Object->GetTransform()->SetLocalPosition({0,0,0});
        const float halfTurn=std::sqrt(.5f);
        Check(turnedForward.Object->GetTransform()->SetLocalRotation({0,halfTurn,0,halfTurn}),"Cannot rotate root-motion object +90 Y");
        for(auto* animator:{straight.Animator,turnedForward.Animator})
            Check(animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject)&&animator->Play("Forward"),animator->GetLastError());
        runtime->Update(.5f);
        const auto straightWorld=straight.Object->GetTransform()->GetWorldMatrix();
        const auto turnedWorld=turnedForward.Object->GetTransform()->GetWorldMatrix();
        Check(Near(straightWorld(2,3),.5f)&&Near(straightWorld(0,3),0)&&
              Near(turnedWorld(0,3),10.5f)&&Near(turnedWorld(2,3),0),
              "Local +Z root motion did not become world +Z or +X after a +90 Y object turn");
        Check(Near(straight.Root->GetTransform()->GetLocalMatrix()(2,3),0)&&
              Near(straight.Object->GetTransform()->GetLocalPosition().Z,0),
              "Forward root motion was applied twice or changed authored values");
        straight.Animator->Stop();turnedForward.Animator->Stop();
        Check(runtime->DestroyScene(forwardScene),"Cannot clean forward root-motion fixture");
        CheckAnimatedCameraScale(*runtime);
        // Physics getters expose the latest simulated pose. Accumulated root
        // motion must still compose against authored TRS, or Kinematic movement
        // will be added a second time after every physics write-back.
        auto* motionScene=runtime->CreateScene("Kinematic root motion");
        auto kinematic=Make(*motionScene);
        auto* body=kinematic.Object->AddComponent<GRuntime::IRigidbodyComponent>();
        auto settings=body->GetSettings();settings.MotionType=GRuntime::PhysicsMotionType::Kinematic;
        Check(body->SetSettings(settings),"Cannot configure Kinematic root-motion body");
        Check(kinematic.Animator->SetRootMotionMode(GRuntime::RootMotionMode::ApplyToObject),"Cannot enable Kinematic root motion");
        std::string error;Check(runtime->BeginExecution(error),error);
        Check(kinematic.Animator->Play("Walk"),kinematic.Animator->GetLastError());runtime->Update(0);
        for(int i=0;i<10;++i){runtime->Update(.1f);runtime->FixedUpdate(.1f);}
        Check(Near(kinematic.Object->GetTransform()->GetWorldMatrix()(0,3),11.0f),"Kinematic root motion accumulated the physics result twice");
        Check(Near(kinematic.Object->GetTransform()->GetLocalPosition().X,11.0f),"Gameplay Transform getter did not expose simulated position");
        Check(runtime->EndExecution(error),error);
        kinematic.Animator->Stop();
        Check(Near(kinematic.Object->GetTransform()->GetLocalPosition().X,10.0f),"Kinematic root motion changed the authored baseline");
        runtime->SetResourceProvider(nullptr);delete runtime;
        std::cout<<"Root motion, marker/state notifications and callback lifetime checks passed\n";return 0;
    }catch(const std::exception& exception){std::cerr<<exception.what()<<'\n';delete runtime;return 1;}
}
