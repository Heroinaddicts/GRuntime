#include "GRuntimeExport.h"
#include "Internal/RuntimeScriptBindings.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using namespace GRuntime;
constexpr float fixedStep = 1.f / 60.f;

void Require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
void Close(double value, double reference, double tolerance, const char* operation) {
    if (!std::isfinite(value) || std::abs(value-reference) > tolerance)
        throw std::runtime_error(std::string(operation) + " value=" + std::to_string(value) +
            " expected=" + std::to_string(reference));
}

struct Fixture {
    WorldPoint Anchor;
    IScene* Scene;

    IGameObject* Object(const char* name, Vector3d offset) {
        auto* object = Scene->CreateGameObject(name);
        Require(object,name);
        object->GetTransform()->SetLocalPosition({Anchor.X+offset.X,Anchor.Y+offset.Y,Anchor.Z+offset.Z});
        return object;
    }
    IBoxColliderComponent* Box(const char* name, Vector3d offset, Vector3 dimensions) {
        auto* box = Object(name,offset)->AddComponent<IBoxColliderComponent>();
        Require(box && box->SetShape({dimensions}),name);
        return box;
    }
};

struct Observation {
    double Height = 0;
    double ContactY = 0;
    double MaxRayError = 0;
    double MaxLongRayError = 0;
    double KinematicError = 0;
    double RestingPenetration = 0;
    double MaxPenetration = 0;
    unsigned TriggerEnters = 0, TriggerExits = 0;
};

class ContactScript final : public ScriptBehaviour {
public:
    explicit ContactScript(IGRuntime*) {}
    static inline WorldPoint LastPoint;
    static inline unsigned Count;
    void OnInitialized(IGRuntime*) override {
        Count=0;
        auto* collider=_GameObject->GetComponent<ICapsuleColliderComponent>();
        const auto record=[](const CollisionEvent& event) {
            if(!event.Contacts.empty()) {
                LastPoint=event.Contacts.back().Position;
                ++Count;
            }
        };
        collider->RegisterCollisionEnter(record);
        collider->RegisterCollisionStay(record);
    }
};

Observation Run(IGRuntime& runtime, WorldPoint anchor) {
    std::string error;
    Fixture f{anchor,runtime.CreateScene("World physics precision")};
    Require(f.Scene,"Create scene");
    Observation observed;
    constexpr double planeHeight = .0005;
    auto* ground = f.Box("Ground",{0,planeHeight-.5,0},{100,1,100});
    auto* capsule = f.Object("Drop from 100 metres",{0,planeHeight+100,0});
    auto* capsuleBody = capsule->AddComponent<IRigidbodyComponent>();
    auto* capsuleCollider = capsule->AddComponent<ICapsuleColliderComponent>();
    Require(capsuleBody && capsuleCollider,"Create capsule");
    Require(runtime.AddScriptComponent(capsule,"world-contact",{"precision",1},0,error),error);
    unsigned groundEvents = 0;
    const auto groundID = ground->GetComponentInstanceID();
    const auto observeContact = [&](const CollisionEvent& event) {
        if (event.Other.ComponentID != groundID) return;
        for (const auto& point : event.Contacts) {
            ++groundEvents;
            observed.ContactY = point.Position.Y - anchor.Y;
            observed.MaxPenetration = std::max(observed.MaxPenetration,-double(point.Separation));
        }
    };
    capsuleCollider->RegisterCollisionEnter(observeContact);
    capsuleCollider->RegisterCollisionStay(observeContact);

    auto* trigger = f.Box("Trigger",{20,6,0},{2,2,2});
    auto triggerSettings=trigger->GetColliderSettings();
    triggerSettings.IsTrigger=true;
    Require(trigger->SetColliderSettings(triggerSettings),"Configure trigger");
    auto* moving=f.Object("Kinematic",{24,6,0});
    auto* kinematic=moving->AddComponent<IRigidbodyComponent>();
    Require(kinematic && kinematic->SetMotionType(PhysicsMotionType::Kinematic) &&
        kinematic->SetInterpolate(true),"Configure kinematic");
    auto* child=f.Scene->CreateGameObject("Offset compound collider",moving);
    Require(child,"Compound child");
    child->GetTransform()->SetLocalPosition({0,.1255,0});
    auto* childCollider=child->AddComponent<ISphereColliderComponent>();
    Require(childCollider,"Compound sphere");
    const auto childID=childCollider->GetComponentInstanceID();
    trigger->RegisterTriggerEnter([&](const TriggerEvent& event) {
        if(event.Other.ComponentID==childID) ++observed.TriggerEnters;
    });
    trigger->RegisterTriggerExit([&](const TriggerEvent& event) {
        if(event.Other.ComponentID==childID) ++observed.TriggerExits;
    });
    auto* projectile=f.Object("CCD sphere",{-5,12,10});
    auto* projectileBody=projectile->AddComponent<IRigidbodyComponent>();
    auto* projectileCollider=projectile->AddComponent<ISphereColliderComponent>();
    Require(projectileCollider && projectileCollider->SetShape({.1f}) && projectileBody &&
        projectileBody->SetContinuous(true) && projectileBody->SetGravityFactor(0) &&
        projectileBody->SetLinearDamping(0) && projectileBody->SetLinearVelocity({400,0,0}),
        "Configure CCD sphere");
    f.Box("Thin wall",{0,12,10},{.04f,4,4});
    auto* visual=f.Object("Dynamic interpolation",{0,30,.0005});
    auto* visualBody=visual->AddComponent<IRigidbodyComponent>();
    Require(visualBody && visualBody->SetInterpolate(true) && visualBody->SetGravityFactor(0) &&
        visualBody->SetLinearDamping(0) && visualBody->SetLinearVelocity({0,0,.06f}),"Interpolated dynamic body");

    PhysicsRaycastHit hit;
    const auto planeRay = [&](double height, double tolerance) {
        const double top=anchor.Y+planeHeight;
        const WorldRay ray{{anchor.X+8.0005,top+height,anchor.Z-3.0005},{0,-1,0}};
        Require(runtime.Raycast(f.Scene,ray,height+1,hit,{},error),"Ground ray " + error);
        Require(hit.Collider.ComponentID==groundID,"Ground ray hit a different collider");
        const double maxError = std::max({std::abs(hit.Position.X-ray.Origin.X),
            std::abs(hit.Position.Y-top),std::abs(hit.Position.Z-ray.Origin.Z),std::abs(hit.Distance-height)});
        Close(maxError,0.,tolerance,"Ground query");
        return maxError;
    };
    observed.MaxRayError = planeRay(1.9995,.0001);
    for (const double height : {511.9995,512.,512.0005,10000.,100000.})
        observed.MaxLongRayError=std::max(observed.MaxLongRayError,planeRay(height,.01));
    for (const double length : {10000.,100000.}) {
        const WorldPoint target{anchor.X+8.0005,anchor.Y+planeHeight,anchor.Z-3.0005};
        // The 3-4-5 slope hits the plane at target after exactly length metres.
        const WorldRay ray{{target.X-.6*length,target.Y+.8*length,target.Z},{3,-4,0}};
        Require(runtime.Raycast(f.Scene,ray,length+1,hit,{},error) && hit.Collider.ComponentID==groundID,
                "Oblique long ray missed ground");
        const double maxError=std::max((hit.Position-target).Length(),std::abs(hit.Distance-length));
        Close(maxError,0.,.01,"Oblique long ray");
        observed.MaxLongRayError=std::max(observed.MaxLongRayError,maxError);
    }
    auto* groundTransform=ground->GetGameObject()->GetTransform();
    const auto originalGround=groundTransform->GetLocalPosition();
    groundTransform->SetLocalPosition(originalGround+Vector3d{0,.0005,0});
    Require(runtime.Raycast(f.Scene,{{anchor.X+8,anchor.Y+2,anchor.Z},{0,-1,0}},4,hit,{},error),error);
    Close(hit.Position.Y,anchor.Y+planeHeight+.0005,.0001,"Submillimetre static edit");
    groundTransform->SetLocalPosition(originalGround);

    Require(runtime.BeginExecution(error),error);
    const WorldPoint target{anchor.X+20.0005,anchor.Y+6,anchor.Z};
    Require(kinematic->MoveKinematic(target,{}),"Queue kinematic target");
    // A query against the old compound location must not consume a queued move.
    Require(runtime.Raycast(f.Scene,{{anchor.X+24,anchor.Y+7.5,anchor.Z},{0,-1,0}},2,hit,{},error) &&
            hit.Collider.ComponentID==childID,"Pre-step query moved the kinematic");
    Close(hit.Position.Y,anchor.Y+6.6255,.0001,"Compound collider offset");
    runtime.AdvanceFrame(fixedStep,1,fixedStep,.5f);
    observed.KinematicError=(moving->GetTransform()->GetWorldMatrix().Translation()-target).Length();
    Close(observed.KinematicError,0.,.0001,"Kinematic endpoint");
    Close(moving->GetTransform()->GetPresentationWorldMatrix()(0,3),anchor.X+22.00025,.0001,"Interpolated endpoint");
    Close(visual->GetTransform()->GetWorldMatrix()(2,3),anchor.Z+.0015,.0001,"Dynamic step");
    Close(visual->GetTransform()->GetPresentationWorldMatrix()(2,3),anchor.Z+.001,.0001,"Interpolated dynamic step");
    for(unsigned step=1;step<600;++step) {
        // Wait several steps so even a resting overlap has an Enter/Exit pair.
        if(step==5)
            Require(kinematic->MoveKinematic({anchor.X+24,anchor.Y+6,anchor.Z},{}),"Leave trigger");
        runtime.FixedUpdate(fixedStep);
    }
    observed.Height=capsule->GetTransform()->GetWorldMatrix()(1,3)-anchor.Y;
    // The Y-aligned capsule has total height 2 m. Compare the bottom of the
    // settled capsule with the authored ground plane, separately from impact.
    observed.RestingPenetration=std::max(0.,planeHeight+1.-observed.Height);
    Require(groundEvents && capsuleBody->IsSleeping(),"Drop did not contact the ground and settle");
    Require(ContactScript::Count>0,"Native script received no contact");
    Close(ContactScript::LastPoint.Y-anchor.Y,observed.ContactY,.00001,"Script contact");
    Close(observed.Height,planeHeight+1.,.03,"Settled capsule");
    Require(observed.TriggerEnters==1 && observed.TriggerExits==1,"Trigger transition count");
    Require(projectile->GetTransform()->GetWorldMatrix()(0,3) < anchor.X,"CCD sphere passed through thin wall");
    capsuleBody->WakeUp();
    Require(capsuleBody->AddImpulse({0,2,0}),"Queue wake impulse");
    runtime.FixedUpdate(fixedStep);
    Require(!capsuleBody->IsSleeping() && capsuleBody->GetLinearVelocity().Y>0,"Wake impulse was lost");
    const WorldPoint teleport{anchor.X+.0005,anchor.Y+3.0005,anchor.Z-.0005};
    Require(capsuleBody->SetGravityFactor(0) && capsuleBody->Teleport(teleport,{}),"Queue teleport");
    Require(!capsuleBody->Teleport({std::numeric_limits<double>::quiet_NaN(),0,0},{}),"Accepted nonfinite teleport");
    runtime.FixedUpdate(fixedStep);
    const auto actual=capsule->GetTransform()->GetWorldMatrix().Translation();
    Close((actual-teleport).Length(),0.,.0001,"Teleport");
    Require(runtime.EndExecution(error) && runtime.DestroyScene(f.Scene),error);
    return observed;
}
}

int main(int argc,char** argv) {
    if(argc!=2)return 2;
    try {
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
        Require(bool(runtime),"Load matching Runtime SDK");
        GRuntime::Internal::RegisterScriptClass<ContactScript>("world-contact","ContactScript",
            __FILE__,{"precision",1},{});
        std::string error;
        Require(runtime->RegisterScriptType(GRuntime::Internal::ScriptModuleTypes().back(),error),error);
        Observation origin;
        const std::array<GRuntime::WorldPoint,5> anchors{{
            {},{0,10000,0},{-10000,10000,10000},{0,100000,0},{-100000,100000,100000}}};
        for(std::size_t i=0;i<anchors.size();++i) {
            const auto result=Run(*runtime,anchors[i]);
            if(!i) origin=result;
            Close(result.Height,origin.Height,.002,"Translated resting height");
            Close(result.ContactY,origin.ContactY,.002,"Translated contact point");
            Close(result.RestingPenetration,origin.RestingPenetration,.002,"Translated resting penetration");
            Close(result.MaxPenetration,origin.MaxPenetration,.002,"Translated penetration");
            std::cout<<std::setprecision(10)<<"anchor=("<<anchors[i].X<<','<<anchors[i].Y<<','<<anchors[i].Z
                <<") fixedSteps=600 shortErrorMm="<<1000*result.MaxRayError
                <<" longErrorMm="<<1000*result.MaxLongRayError<<" kinematicMm="<<1000*result.KinematicError
                <<" restHeightM="<<result.Height<<" restDeltaMm="<<1000*(result.Height-origin.Height)
                <<" contactDeltaMm="<<1000*(result.ContactY-origin.ContactY)
                <<" restPenetrationMm="<<1000*result.RestingPenetration
                <<" impactMaxMm="<<1000*result.MaxPenetration<<" trigger="<<result.TriggerEnters<<'/'<<result.TriggerExits<<'\n';
        }
    } catch(const std::exception& exception) {
        std::cerr<<"FAIL "<<exception.what()<<'\n';
        return 1;
    }
    return 0;
}
