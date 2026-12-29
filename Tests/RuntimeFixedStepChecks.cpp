#include "GRuntimeExport.h"
#include "Internal/RuntimeScriptBindings.h"
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace GRuntime;
constexpr float Dt=1.f/60.f;
void Check(bool value,const std::string& error) {if(!value)throw std::runtime_error(error);}
bool Near(double a,double b) {return std::abs(a-b)<.0002;}
std::string Order;
bool FailScript=false,FailModule=false;
class Probe final : public ScriptBehaviour {
public:
    explicit Probe(IGRuntime*) {}
    void EarlyUpdate(IGRuntime*,float) override {Order+='E';}
    void FixedUpdate(IGRuntime*,float) override {
        Order+='F';
        if(FailScript)throw std::runtime_error("script fault");
    }
    void Update(IGRuntime*,float) override {Order+='U';}
    void LateUpdate(IGRuntime*,float) override {Order+='L';}
};
class Module final : public IModule {
    bool Initialize(IGRuntime*) override {return true;}
    bool Launch(IGRuntime*) override {return true;}
    void FixedUpdate(IGRuntime*,float) override {
        Order+='M';
        if(FailModule)throw std::runtime_error("module fault");
    }
};
struct Listener final : IFixedStepListener {
    std::vector<FixedStepEvent> Before,After;
    std::function<void()> OnBefore,OnAfter;
    void OnBeforeFixedStep(const FixedStepEvent& event) override {
        Before.push_back(event);
        if(OnBefore)OnBefore();
    }
    void OnAfterFixedStep(const FixedStepEvent& event) override {
        After.push_back(event);
        if(OnAfter)OnAfter();
    }
};
struct Errors final : IRuntimeListener {
    std::vector<std::string> Messages;
    void OnSceneNodeEvent(const SceneNodeEvent& event) override {
        if(event.Type==SceneNodeEventType::OperationFailed&&event.ComponentType=="GRuntime.FixedStep")
            Messages.push_back(event.Error);
    }
};
void CheckSubscriptions(IGRuntime& runtime,IFixedStepRuntime& steps) {
    std::string error;
    Listener first,readded,late,observer;
    auto removed=std::make_unique<Listener>();
    Check(!steps.RegisterFixedStepListener(nullptr)&&steps.RegisterFixedStepListener(&first)&&
          !steps.RegisterFixedStepListener(&first)&&steps.RegisterFixedStepListener(removed.get())&&
          steps.RegisterFixedStepListener(&readded)&&steps.RegisterFixedStepListener(&observer),"Bad registration rules");
    bool rejected=false;
    std::thread other([&]{
        rejected=!steps.RegisterFixedStepListener(&late);
        steps.UnregisterFixedStepListener(&first);
        runtime.FixedUpdate(Dt);runtime.AdvanceFrame(Dt,1,Dt);
    });
    other.join();
    Check(rejected&&first.Before.empty()&&observer.Before.empty(),"Worker dispatched or registered callbacks");
    bool added=false;
    first.OnBefore=[&]{
        steps.UnregisterFixedStepListener(removed.get());
        removed.reset();
        steps.UnregisterFixedStepListener(&first);
        steps.UnregisterFixedStepListener(&readded);
        added=steps.RegisterFixedStepListener(&readded)&&steps.RegisterFixedStepListener(&late);
    };
    runtime.FixedUpdate(Dt);
    Check(added&&first.Before.size()==1&&first.After.empty()&&readded.Before.empty()&&readded.After.empty()&&
          late.Before.empty()&&late.After.empty()&&observer.After.size()==1&&!observer.After.back().Success,
          "Subscription cutoff, removal or skipped physics result was incorrect");
    Check(runtime.BeginExecution(error),error);
    observer.OnAfter=[&]{steps.UnregisterFixedStepListener(&readded);};
    runtime.AdvanceFrame(2*Dt,2,Dt);
    Check(readded.Before.size()==1&&readded.After.empty()&&late.Before.size()==2&&late.After.size()==2&&
          late.After.back().Success&&late.After.back().Step==observer.Before.front().Step+2,
          "Removal during After or next-step delivery failed");
    Errors errors;
    Check(runtime.RegisterListener(&errors),"Cannot observe diagnostics");
    observer.OnBefore=[&]{runtime.BeginConstruction(error);throw std::runtime_error("before failed");};
    observer.OnAfter=[] {throw 17;};
    runtime.FixedUpdate(Dt);
    Check(!runtime.EndConstruction(error)&&!late.After.back().Success&&errors.Messages.size()==3&&
          errors.Messages.front().find("before failed")!=std::string::npos,
          "Failed Before listener leaked state or suppressed completion");
    observer.OnBefore={};
    runtime.FixedUpdate(Dt);
    Check(late.After.back().Success&&observer.After.back().Success&&errors.Messages.size()==4,
          "An After exception changed an already published result or blocked another listener");
    runtime.UnregisterListener(&errors);
    steps.UnregisterFixedStepListener(&observer);steps.UnregisterFixedStepListener(&late);
    steps.UnregisterFixedStepListener(&late);steps.UnregisterFixedStepListener(nullptr);
    Check(runtime.EndExecution(error),error);
}
void CheckContactBoundary(IGRuntime& runtime,IFixedStepRuntime& steps) {
    std::string error;
    auto* scene=runtime.CreateScene("Contact ordering");
    auto* zone=scene->CreateGameObject("Sensor")->AddComponent<IBoxColliderComponent>();
    auto settings=zone->GetColliderSettings();settings.IsTrigger=true;
    auto* mover=scene->CreateGameObject("Mover");
    mover->GetTransform()->SetLocalPosition({6,0,0});
    auto* body=mover->AddComponent<IRigidbodyComponent>();
    Check(zone->SetShape({{4,4,4}})&&zone->SetColliderSettings(settings)&&
          body->SetMotionType(PhysicsMotionType::Kinematic)&&mover->AddComponent<ISphereColliderComponent>(),
          "Cannot create contact fixture");
    Listener listener;
    std::uint64_t contactStep=0;
    bool closed=false;
    zone->RegisterTriggerEnter([&](const auto&){
        contactStep=listener.Before.back().Step;
        throw std::runtime_error("trigger callback failed");
    });
    listener.OnAfter=[&]{
        const auto& event=listener.After.back();
        if(contactStep==event.Step)closed=!event.Success;
    };
    Check(steps.RegisterFixedStepListener(&listener)&&runtime.BeginExecution(error),error);
    Check(body->MoveKinematic({0,0,0},{}),"Cannot move into sensor");
    runtime.AdvanceFrame(4*Dt,4,Dt);
    Check(contactStep&&closed&&listener.After.size()==4&&listener.After.back().Success,
          "After ran before contact notifications or lost the failing step");
    steps.UnregisterFixedStepListener(&listener);
    Check(runtime.EndExecution(error)&&runtime.DestroyScene(scene),"Cannot release sensor");
}
struct PhysicsDiagnostics final : IRuntimeListener {
    std::vector<SceneNodeEvent> Failures;
    void OnSceneNodeEvent(const SceneNodeEvent& event) override {
        if(event.Type==SceneNodeEventType::OperationFailed&&event.ComponentType=="GRuntime.Physics")
            Failures.push_back(event);
    }
};
void CheckPartialStep(IGRuntime& runtime,IFixedStepRuntime& steps) {
    PhysicsDiagnostics diagnostics;
    std::string error;
    auto* first=runtime.CreateScene("Completed");
    auto* second=runtime.CreateScene("Invalid material");
    auto* last=runtime.CreateScene("Unvisited");
    auto* sensor=first->CreateGameObject("Trigger")->AddComponent<IBoxColliderComponent>();
    auto trigger=sensor->GetColliderSettings();
    trigger.IsTrigger=true;
    Check(sensor->SetShape({{4,4,4}})&&sensor->SetColliderSettings(trigger),"Cannot configure sensor");
    const auto mover=[](IScene* scene) {
        auto* node=scene->CreateGameObject("Mover");
        auto* body=node->AddComponent<IRigidbodyComponent>();
        Check(body&&body->SetGravityFactor(0)&&body->SetLinearDamping(0)&&
              body->SetLinearVelocity({0,0,7.5f})&&node->AddComponent<ISphereColliderComponent>(),
              "Cannot configure moving body");
        return node->GetTransform();
    };
    auto* moved=mover(first);
    auto* untouched=mover(last);
    auto* invalid=second->CreateGameObject("Collider")->AddComponent<IBoxColliderComponent>();
    const auto valid=invalid->GetColliderSettings();
    Listener listener;
    unsigned enters=0,stays=0;
    bool afterPublication=false;
    sensor->RegisterTriggerEnter([&](const auto&){
        ++enters;
        // Early dispatch would repair the next world before its synchronization.
        afterPublication=Near(moved->GetWorldMatrix()(2,3),.125)&&listener.After.empty()&&
                         invalid->SetColliderSettings(valid);
    });
    sensor->RegisterTriggerStay([&](const auto&){++stays;});
    Check(runtime.RegisterListener(&diagnostics)&&steps.RegisterFixedStepListener(&listener)&&
          runtime.BeginExecution(error),error);
    auto settings=invalid->GetColliderSettings();
    settings.Material={"0123456789abcdef0123456789abcdef",1};
    Check(invalid->SetColliderSettings(settings),"Cannot inject second-world failure");
    runtime.AdvanceFrame(2*Dt,2,Dt);
    Check(listener.After.size()==2&&!listener.After[0].Success&&!listener.After[1].Success&&
          enters==1&&!stays&&afterPublication&&Near(moved->GetWorldMatrix()(2,3),.125)&&
          Near(untouched->GetWorldMatrix()(2,3),0),"Partial step lost contacts, retried or advanced a later world");
    Check(diagnostics.Failures.size()==1&&diagnostics.Failures.front().SceneID==second->GetInstanceID(),
          "Expected one diagnostic attributed to the failing world");
    const auto& detail=diagnostics.Failures.front().Error;
    Check(detail.find("synchronize")!=std::string::npos&&detail.find("material")!=std::string::npos&&
          detail.find("scene "+std::to_string(first->GetInstanceID())+" poses published, contacts dispatched=1")!=std::string::npos&&
          detail.find("EndExecution")!=std::string::npos,"Incomplete partial-step report: "+detail);
    Check(!runtime.SynchronizePhysics(error)&&error==detail,"Synchronization bypassed the failed session");
    PhysicsRaycastHit hit;
    Check(!runtime.Raycast(first,{{0,4,0},{0,-1,0}},10,hit,{},error)&&error==detail,
          "A query resynchronized a partially advanced session");
    runtime.FixedUpdate(Dt);
    Check(!listener.After.back().Success&&Near(moved->GetWorldMatrix()(2,3),.125)&&enters==1&&!stays,
          "A repaired input silently resumed an incomplete step");
    Check(runtime.EndExecution(error),error);
    Check(moved->GetGameObject()->GetComponent<IRigidbodyComponent>()->SetLinearVelocity({0,0,7.5f}),
          "Cannot wake the restored mover");
    Check(runtime.BeginExecution(error),error);
    runtime.FixedUpdate(Dt);
    Check(listener.After.back().Success&&enters==2&&!stays,"Restart lost or replayed a contact transition");
    steps.UnregisterFixedStepListener(&listener);
    runtime.UnregisterListener(&diagnostics);
    Check(runtime.EndExecution(error)&&runtime.DestroyScene(first)&&runtime.DestroyScene(second)&&
          runtime.DestroyScene(last),"Cannot release partial-step fixture");
}
void CheckPublicationFailure(IGRuntime& runtime,IFixedStepRuntime& steps) {
    Listener listener;
    PhysicsDiagnostics diagnostics;
    std::string error;
    auto* scene=runtime.CreateScene("Pose publication");
    auto* good=scene->CreateGameObject("Published first");
    auto* moving=good->AddComponent<IRigidbodyComponent>();
    Check(moving&&moving->SetInterpolate(true)&&moving->SetGravityFactor(0)&&moving->SetLinearDamping(0)&&
          moving->SetLinearVelocity({0,0,7.5f})&&good->AddComponent<IBoxColliderComponent>(),
          "Cannot create the first rigid body");
    auto* parent=scene->CreateGameObject("Scaled parent");
    parent->GetTransform()->SetLocalScale({2,1,1});
    auto* child=scene->CreateGameObject("Rotated child",parent);
    child->GetTransform()->SetLocalPosition({5,0,0});
    auto* kinematic=child->AddComponent<IRigidbodyComponent>();
    Check(kinematic&&kinematic->SetMotionType(PhysicsMotionType::Kinematic)&&
          child->AddComponent<IBoxColliderComponent>(),"Cannot create the child rigid body");
    Check(steps.RegisterFixedStepListener(&listener)&&runtime.RegisterListener(&diagnostics)&&
          runtime.BeginExecution(error),error);
    // A 45-degree world rotation through nonuniform parent scale produces local shear.
    Check(kinematic->Teleport({10,0,0},{0,0,.38268343f,.92387953f}),"Cannot queue the rotated pose");
    runtime.AdvanceFrame(2*Dt,2,Dt,0.f);
    Check(listener.After.size()==2&&!listener.After[0].Success&&!listener.After[1].Success&&
          Near(good->GetTransform()->GetWorldMatrix()(2,3),.125)&&
          Near(good->GetTransform()->GetPresentationWorldMatrix()(2,3),.125),
          "A partial pose publication was silently replayed or hidden");
    Check(diagnostics.Failures.size()==1&&diagnostics.Failures.front().SceneID==scene->GetInstanceID(),
          "A publication failure must name the affected scene");
    const auto& detail=diagnostics.Failures.front().Error;
    Check(detail.find("publish transforms")!=std::string::npos&&
          detail.find("object "+std::to_string(child->GetInstanceID()))!=std::string::npos&&
          detail.find("published objects=["+std::to_string(good->GetInstanceID())+"]")!=std::string::npos&&
          detail.find("contacts withheld=")!=std::string::npos&&detail.find("EndExecution")!=std::string::npos,
          "Incomplete publication diagnostic: "+detail);
    steps.UnregisterFixedStepListener(&listener);
    runtime.UnregisterListener(&diagnostics);
    Check(runtime.EndExecution(error)&&runtime.DestroyScene(scene),"Cannot release publication fixture");
}
void CheckOrderAndPhysics(IGRuntime& runtime,IFixedStepRuntime& steps) {
    Internal::RegisterScriptClass<Probe>("fixed-step-probe","Probe",__FILE__,{"fixed-source",1});
    const auto registration=Internal::ScriptModuleTypes().back();
    GameModuleRegistration module{"StepProbe","step-module",__FILE__,
        [](IGRuntime*)->IModule* {return new Module;},[](IModule* value){delete value;}};
    std::string error;
    Check(runtime.ReplaceGameLogicTypes({}, {registration}, {module},error),error);
    auto* scene=runtime.CreateScene("Simulation");
    auto* object=scene->CreateGameObject("Moving body");
    auto* transform=object->GetTransform();
    auto* body=object->AddComponent<IRigidbodyComponent>();
    auto* collider=object->AddComponent<IBoxColliderComponent>();
    Check(body&&collider&&body->SetInterpolate(true)&&body->SetGravityFactor(0)&&
          body->SetLinearDamping(0)&&body->SetLinearVelocity({0,0,7.5f}),"Cannot configure the physics fixture");
    auto* script=runtime.AddScriptComponent(object,registration.Info.TypeID,registration.Source,0,error);
    Listener listener;
    Check(script&&steps.RegisterFixedStepListener(&listener)&&runtime.BeginExecution(error),error);
    std::vector<double> before,after,display;
    bool guarded=true;
    listener.OnBefore=[&]{
        Order+='B';guarded&=runtime.IsExecuting();before.push_back(transform->GetWorldMatrix()(2,3));
        runtime.FixedUpdate(Dt);
    };
    listener.OnAfter=[&]{
        Order+='A';guarded&=runtime.IsExecuting();after.push_back(transform->GetWorldMatrix()(2,3));
        display.push_back(transform->GetPresentationWorldMatrix()(2,3));
        runtime.AdvanceFrame(Dt,1,Dt);
    };
    runtime.AdvanceFrame(Dt,0,Dt);runtime.Update(Dt);
    runtime.FixedUpdate(0);runtime.FixedUpdate(-Dt);runtime.AdvanceFrame(Dt,1,0);
    runtime.AdvanceFrame(Dt,1,Dt,std::numeric_limits<float>::quiet_NaN());
    Check(runtime.BeginConstruction(error),error);runtime.FixedUpdate(Dt);Check(runtime.EndConstruction(error),error);
    Check(listener.Before.empty()&&listener.After.empty()&&Order=="EULEUL","Zero, invalid or blocked step dispatched events");
    Order.clear();
    runtime.AdvanceFrame(Dt*2,2,Dt,0.f);
    Check(guarded&&Order=="EBMFABMFAUL"&&listener.Before.size()==2&&listener.After.size()==2,
          "Frame order mismatch: "+Order);
    Check(Near(before[0],0)&&Near(after[0],.125)&&Near(before[1],.125)&&Near(after[1],.25)&&
          Near(display[1],.25)&&Near(transform->GetPresentationWorldMatrix()(2,3),.125),
          "After did not observe the authoritative poses before interpolation");
    Order.clear();runtime.FixedUpdate(Dt*.5f);runtime.AdvanceFrame(Dt,1,Dt);
    Check(Order=="BMFAEBMFAUL"&&listener.Before.size()==4&&listener.After.size()==4&&Near(after[2],.3125),
          "Explicit FixedUpdate and AdvanceFrame diverged: "+Order);
    for(std::size_t i=0;i<4;++i) {
        const auto& a=listener.Before[i];const auto& b=listener.After[i];
        Check(a.Step==i+1&&b.Step==a.Step&&a.DeltaSeconds==(i==2?Dt*.5f:Dt)&&b.DeltaSeconds==a.DeltaSeconds&&
              !a.Success&&b.Success,"Wrong event payload or step number");
    }
    auto settings=collider->GetColliderSettings();
    settings.Material={"0123456789abcdef0123456789abcdef",1};
    Check(collider->SetColliderSettings(settings),"Cannot force unresolved physics material");
    runtime.AdvanceFrame(Dt*2,2,Dt);
    Check(listener.After.size()==6&&!listener.After[4].Success&&!listener.After[5].Success,
          "A repeated physics error was reported as success");
    settings.Material={};Check(collider->SetColliderSettings(settings),"Cannot recover material");
    runtime.FixedUpdate(Dt);Check(listener.After.back().Success,"Recovered physics step still failed");
    FailScript=true;runtime.FixedUpdate(Dt);FailScript=false;
    Check(!listener.After.back().Success&&!script->GetScriptError().empty(),"Caught script exception reported success");
    FailModule=true;runtime.FixedUpdate(Dt);FailModule=false;
    Check(!listener.After.back().Success,"Caught module exception reported success");
    Check(runtime.EndExecution(error)&&runtime.BeginExecution(error),error);
    runtime.FixedUpdate(Dt);
    Check(listener.After.size()==10&&listener.After.back().Step==10&&listener.After.back().Success,
          "Restart reset step IDs, removed listeners or carried a fault across attempts");
    steps.UnregisterFixedStepListener(&listener);
    Check(runtime.EndExecution(error)&&runtime.DestroyScene(scene),"Cannot stop physics fixture");
}
}
int main(int argc,char** argv) {
    try {
        Check(argc==2,"Runtime directory required");
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
        Check(runtime!=nullptr,"Cannot load Runtime");
        auto* steps=dynamic_cast<GRuntime::IFixedStepRuntime*>(runtime.get());
        Check(steps,"Missing fixed-step Runtime extension");
        CheckOrderAndPhysics(*runtime,*steps);
        CheckContactBoundary(*runtime,*steps);
        CheckPartialStep(*runtime,*steps);
        CheckPublicationFailure(*runtime,*steps);
        CheckSubscriptions(*runtime,*steps);
        std::cout<<"PASS fixed-step events, script and physics order, failure and lifetime\n";
        return 0;
    }catch(const std::exception& exception){std::cerr<<"FAIL "<<exception.what()<<'\n';return 1;}
}
