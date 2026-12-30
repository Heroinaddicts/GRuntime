#include "GRuntime.h"
#include "Scene.h"
#include "Components/TransformComponent.h"
#include "RuntimeMath.h"
#include "Api/Internal/RuntimeScriptBindings.h"
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace GRuntime;
namespace {
void Check(bool condition,const std::string& error){if(!condition)throw std::runtime_error(error);}
void SparseNodeOrder(Runtime& runtime) {
    auto* scene=runtime.CreateScene("Sparse index");
    auto* first=runtime.Find(scene->CreateGameObject("First"));
    auto* second=runtime.Find(scene->CreateGameObject("Second"));
    const auto last=std::numeric_limits<std::uint64_t>::max();
    RuntimeNodeIndex nodes;
    nodes.insert(last,second);
    nodes.insert(32,first);
    nodes.insert(31,first);
    nodes.insert(31,second);
    nodes.insert(1,second);
    nodes.insert(63,second);
    nodes.insert(64,first);
    Check(nodes.size()==6&&nodes.find(31)==first&&nodes.find(last)==second&&
          !nodes.find(0)&&!nodes.find(last-1),"ID page alias or duplicate insertion");
    std::vector<std::uint64_t> visited;
    for(const auto& [id,node]:nodes) {
        Check(node==nodes.find(id),"Wrong node during ordered traversal");
        visited.push_back(id);
        if(id==1) {
            nodes.erase(31);
            nodes.erase(64);
            nodes.insert(30,first);
        }
    }
    Check(visited==std::vector<std::uint64_t>{1,30,32,63,last},"Sparse node traversal order changed");
    for(auto id:visited) {
        Check(nodes.first()==nodes.find(id),"Teardown order changed");
        nodes.erase(id);
        nodes.erase(id);
    }
    Check(nodes.size()==0&&!nodes.first()&&nodes.begin()==nodes.end(),"Retired page remained reachable");
    Check(runtime.DestroyScene(scene),"Cannot retire sparse index test");
}
void Matrix(const Mat4d& actual,const Mat4d& expected,const char* message) {
    for(unsigned index=0;index<16;++index)
        Check(std::fabs(actual.Data[index]-expected.Data[index])<.0003f,message);
}
Mat4d Translate(double x,double y=0,double z=0){Mat4d matrix;matrix(0,3)=x;matrix(1,3)=y;matrix(2,3)=z;return matrix;}
void Position(const Mat4d& matrix,double x,const char* message){Check(std::fabs(matrix(0,3)-x)<.0003f,message);}

void WorldPrecision(Runtime& runtime) {
    auto* scene=runtime.CreateScene("Millimetre hierarchy");
    for (double metres : {0.,10000.,100000.}) {
        const Vector3d offset{-metres,metres,-metres};
        auto* parent=scene->CreateGameObject("Rotated parent");
        auto* other=scene->CreateGameObject("Reparent target");
        auto* child=scene->CreateGameObject("Camera",parent);
        const auto createParent=[&](IGameObject* object,Vector3d position) {
            object->GetTransform()->SetLocalPosition(position);
            object->GetTransform()->SetLocalScale({2,3,4});
            Check(object->GetTransform()->SetLocalRotation({0,0,.70710677f,.70710677f}),"Parent rotation failed");
        };
        createParent(parent,offset);
        createParent(other,offset+Vector3d{3,2,1});
        auto* transform=child->GetTransform();
        constexpr double step=.0005;
        transform->SetLocalPosition({step,step,step});
        const WorldPoint expected=WorldPoint{}+offset+Vector3d{-3*step,2*step,4*step};
        const double hierarchyError=(transform->GetWorldMatrix().Translation()-expected).Length();
        Check(hierarchyError<1e-8,"World cache rounded a small local motion");
        auto* body=dynamic_cast<TransformComponent*>(parent->GetTransform());
        Check(body,"Missing native presentation transform");
        auto displayed=body->GetWorldMatrix();
        displayed(1,3)+=step;
        body->SetPresentationPhysicsPose(&displayed,body->GetLocalRotation());
        auto shown=expected+Vector3d{0,step,0};
        Check((transform->GetPresentationWorldMatrix().Translation()-shown).Length()<1e-8,
              "Presentation cache discarded ancestor interpolation");
        displayed(1,3)+=step;
        body->SetPresentationPhysicsPose(&displayed,body->GetLocalRotation());
        shown=shown+Vector3d{0,step,0};
        const double interpolationError=(transform->GetPresentationWorldMatrix().Translation()-shown).Length();
        Check(interpolationError<1e-8 &&
              (transform->GetWorldMatrix().Translation()-expected).Length()<1e-8,"Presentation cache reused the wrong epoch");
        body->SetPresentationPhysicsPose(nullptr);
        Check((transform->GetPresentationWorldMatrix().Translation()-expected).Length()<1e-8,"Cleared interpolation kept old pose");
        Check(child->SetParent(other,true),"Keep-world reparent rejected a representable local TRS");
        const double reparentError=(transform->GetWorldMatrix().Translation()-expected).Length();
        Check(reparentError<1e-8,"Keep-world reparent rounded translation");
        auto* camera=child->AddComponent<ICameraComponent>();
        const WorldPoint target=expected+Vector3d{step,0,0};
        Mat4d view;
        Check(camera->LookAt(target) && camera->GetViewMatrix(view),"Camera could not aim at the submillimetre target");
        const double viewError=(view.TransformPoint(target)-WorldPoint{0,0,-step}).Length();
        Check(viewError<1e-8,"Camera narrowed its world translation");
        const auto source=transform->GetLocalPosition();
        transform->SetLocalPosition({std::numeric_limits<double>::infinity(),0,0});
        Check(transform->GetLocalPosition()==source,"Nonfinite edit changed the authoring pose");
        std::cout << "Offset " << metres << " m, error (metres): hierarchy " << hierarchyError
                  << ", interpolated " << interpolationError << ", reparent " << reparentError
                  << ", camera " << viewError << '\n';
    }
    Check(runtime.DestroyScene(scene),"Cannot release precision fixture");
}

void PhysicsTranslations(Runtime& runtime,TransformComponent& pose) {
    const auto authored=pose.GetLocalMatrix();
    const auto revision=pose.GetAuthoringRevision();
    auto* node=pose.GetGameObject();
    auto* parent=node->Parent()->GetTransform();
    const auto parentPosition=parent->GetLocalPosition();
    for(const auto scale:{Vector3{-2,3,4},Vector3{0,-1,3},Vector3{0,0,0}}) {
        auto local=RuntimeMath::ComposeTRSd({1,2,3},{1,2,3,4},scale);
        Check(pose.SetPhysicsPose(local,true),"Initial physics TRS rejected");
        const auto epoch=runtime.GetTransformEpoch();
        for(const double invalid:{std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}) {
            auto bad=local;bad(1,3)=invalid;
            Check(!pose.SetPhysicsPose(bad,false),"Accepted nonfinite physics translation");
        }
        auto bad=local;bad(3,3)=0;
        Check(!pose.SetPhysicsPose(bad,false),"Accepted non-affine physics translation");
        bad={};bad(0,1)=.25;
        Check(!pose.SetPhysicsPose(bad,false),"Accepted physics shear");
        Check(runtime.GetTransformEpoch()==epoch&&!pose.CanSetEvaluatedPose(1)&&pose.GetLocalPosition()==Vector3d{1,2,3},
              "Rejected physics pose changed ownership, position or cache");

        local(0,3)=1e12+.001;local(1,3)=-0.;local(2,3)=-.0005;
        Vector3d position;Quaternion rotation;Vector3 decomposed;
        Check(RuntimeMath::TryDecomposeTRS(local,position,rotation,decomposed)&&pose.SetPhysicsPose(local,true),
              "Valid physics translation rejected after failure");
        const auto actual=pose.GetLocalRotation();
        const auto matrix=pose.GetLocalMatrix();
        Check(pose.GetLocalPosition()==position&&std::signbit(pose.GetLocalPosition().Y)&&
              actual.X==rotation.X&&actual.Y==rotation.Y&&actual.Z==rotation.Z&&actual.W==rotation.W&&
              !std::memcmp(matrix.Data,local.Data,sizeof(local.Data)),"Physics translation diverged from full decomposition");
        Matrix(pose.GetWorldMatrix(),parent->GetWorldMatrix()*local,"Stale translated world pose");
        node->SetActive(false);node->SetActive(true);
        parent->SetLocalPosition(parentPosition+Vector3d{2,3,4});
        local(0,3)=5;
        Check(pose.SetPhysicsPose(local,true),"Cannot translate reactivated child");
        Matrix(pose.GetWorldMatrix(),parent->GetWorldMatrix()*local,"Translated pose retained old parent matrix");
        parent->SetLocalPosition(parentPosition);
        pose.ClearPhysicsPose();
        Matrix(pose.GetLocalMatrix(),authored,"Physics translation replaced authored pose");
    }
    Mat4d identity;
    Check(pose.SetPhysicsPose(identity,true),"Cannot publish identity after clearing physics");
    const auto epoch=runtime.GetTransformEpoch();
    identity(2,1)=-0.;identity(0,3)=-0.;
    Check(pose.SetPhysicsPose(identity,true)&&std::signbit(pose.GetLocalRotation().X)&&
          std::signbit(pose.GetLocalPosition().X)&&runtime.GetTransformEpoch()==epoch,
          "Signed zero changed cache invalidation or lost decomposed signs");
    Check(pose.SetPhysicsPose(identity,false)&&pose.CanSetEvaluatedPose(1)&&runtime.GetTransformEpoch()!=epoch,
          "Identical matrix hid a change of physics ownership");
    pose.ClearPhysicsPose();
    Check(pose.GetAuthoringRevision()==revision,"Physics translation changed authored revision");
}

void Transforms(Runtime& runtime) {
    auto* scene=runtime.CreateScene("Cached hierarchy");
    auto* first=scene->CreateGameObject("First");auto* second=scene->CreateGameObject("Second");
    auto* child=scene->CreateGameObject("Child",first);auto* leaf=scene->CreateGameObject("Leaf",child);
    first->GetTransform()->SetLocalPosition({10,0,0});second->GetTransform()->SetLocalPosition({-5,0,0});
    child->GetTransform()->SetLocalPosition({2,0,0});leaf->GetTransform()->SetLocalPosition({3,0,0});
    Position(leaf->GetTransform()->GetWorldMatrix(),15,"Initial ancestor chain is incorrect");
    const auto epoch=runtime.GetTransformEpoch();
    for(unsigned index=0;index<100;++index)Position(leaf->GetTransform()->GetWorldMatrix(),15,"Repeated world query changed data");
    first->GetTransform()->SetLocalPosition({10,0,0});
    Check(runtime.GetTransformEpoch()==epoch,"No-op authored values invalidated matrices");
    first->GetTransform()->SetLocalPosition({20,0,0});
    Position(leaf->GetTransform()->GetWorldMatrix(),25,"Ancestor translation retained cached descendants");
    child->GetTransform()->SetLocalPosition({4,0,0});
    Position(leaf->GetTransform()->GetWorldMatrix(),27,"Local translation retained cached descendants");
    first->GetTransform()->SetLocalScale({-2,3,.5f});
    Check(first->GetTransform()->SetLocalRotation({0,0,.70710678f,.70710678f}),"Cannot rotate parent");
    Matrix(leaf->GetTransform()->GetWorldMatrix(),first->GetTransform()->GetLocalMatrix()*
        child->GetTransform()->GetLocalMatrix()*leaf->GetTransform()->GetLocalMatrix(),
        "Rotated/nonuniform/reflected ancestor cache is incorrect");
    first->GetTransform()->SetLocalScale({1,1,1});first->GetTransform()->SetLocalRotation({});
    Check(child->SetParent(second,false),"Cannot reparent cached subtree");
    Position(leaf->GetTransform()->GetWorldMatrix(),2,"Reparent without keep-world retained old parent");
    const auto before=leaf->GetTransform()->GetWorldMatrix();
    Check(child->SetParent(first,true),"Cannot preserve world transform during reparent");
    Matrix(leaf->GetTransform()->GetWorldMatrix(),before,"Keep-world reparent changed cached descendants");
    const auto old=leaf->GetTransform()->GetWorldMatrix();
    first->ForeachChild([&](IGameObject*) {
        Check(child->SetParent(second,false),"Deferred reparent rejected");
        Matrix(leaf->GetTransform()->GetWorldMatrix(),old,"Pending reparent invalidated uncommitted hierarchy");
    });
    Position(leaf->GetTransform()->GetWorldMatrix(),-23,"Deferred reparent commit retained old world cache");
    Check(child->SetParent(nullptr,false),"Cannot detach cached subtree");
    Position(leaf->GetTransform()->GetWorldMatrix(),-18,"Detached subtree retained old scene parent");
    Check(first->AddChild(child,false),"Cannot reattach cached subtree");
    Position(leaf->GetTransform()->GetWorldMatrix(),2,"Reattached subtree retained detached cache");

    auto* access=dynamic_cast<TransformComponent*>(leaf->GetTransform());Check(access,"Missing native Transform");
    const auto authored=access->GetLocalMatrix();
    runtime.ProcessPendingEvents();
    const auto authoredRevision=scene->GetAuthoringRevision();
    Check(access->SetEvaluatedPose(11,Translate(7),{}),"Cannot apply evaluated animation pose");
    Position(access->GetLocalMatrix(),7,"Animation retained authored local matrix");
    Matrix(access->GetWorldMatrix(),child->GetTransform()->GetWorldMatrix()*Translate(7),"Animation did not invalidate world cache");
    const auto evaluatedEpoch=runtime.GetTransformEpoch();
    Check(access->SetEvaluatedPose(11,Translate(7),{0,0,0,-2}),"Evaluated quaternion normalization failed");
    Quaternion effective;
    Check(access->GetCurrentLocalRotation(effective)&&effective.X==0&&effective.Y==0&&effective.Z==0&&effective.W==1&&
          runtime.GetTransformEpoch()==evaluatedEpoch,"Equivalent evaluated quaternion changed canonical rotation or invalidated the cache");
    Check(!access->SetEvaluatedPose(11,Translate(99),{0,0,0,0}),"Zero evaluated quaternion was accepted");
    Position(access->GetLocalMatrix(),7,"Rejected evaluated quaternion changed the matrix");
    Check(access->SetPhysicsPose(Translate(9),false),"Cannot apply kinematic physics pose");
    Position(access->GetLocalMatrix(),7,"Kinematic pose incorrectly displaced active animation pose");
    Check(access->SetPhysicsPose(Translate(11),true),"Cannot apply dynamic physics pose");
    Position(access->GetLocalMatrix(),11,"Dynamic physics did not override cached animation pose");
    Check(!access->SetEvaluatedPose(11,Translate(12),{}),"Animation overrode dynamic physics");
    access->ClearPhysicsPose();Position(access->GetLocalMatrix(),7,"Physics reset did not restore evaluated animation");
    access->ClearEvaluatedPose(999);Position(access->GetLocalMatrix(),7,"Wrong animator cleared another owner's pose");
    access->ClearEvaluatedPose(11);Matrix(access->GetLocalMatrix(),authored,"Animation reset did not restore authored local matrix");
    Check(scene->GetAuthoringRevision()==authoredRevision,"Evaluated animation/physics poses changed authored document revision");
    Check(access->SetPhysicsPose(Translate(6),true),"Cannot reapply physics pose");access->GetWorldMatrix();
    access->SetLocalPosition({4,0,0});Position(access->GetLocalMatrix(),4,"Authoring after physics retained physics cache");
    std::vector<SceneAuthoringChange> authoredChanges;
    Check(scene->GetAuthoringRevision()>authoredRevision&&scene->GetAuthoringChanges(authoredRevision,authoredChanges)&&
          authoredChanges.size()==1&&authoredChanges[0].ObjectID==leaf->GetInstanceID(),
          "Authored changes were not journaled synchronously before queued listener dispatch");
    Check(access->SetLocalMatrix(Translate(8,2,3)),"Cannot set complete local matrix");
    Matrix(access->GetWorldMatrix(),child->GetTransform()->GetWorldMatrix()*Translate(8,2,3),"Complete matrix replacement retained world cache");
    Mat4 invalid;invalid(0,1)=.25f;
    const auto accepted=access->GetWorldMatrix();Check(!access->SetLocalMatrix(invalid),"Sheared local matrix accepted");
    Matrix(access->GetWorldMatrix(),accepted,"Rejected matrix altered cached pose");
    PhysicsTranslations(runtime,*access);

    auto* detached=runtime.CreateGameObject("Detached root");auto* detachedChild=runtime.CreateGameObject("Detached child",detached);
    detached->GetTransform()->SetLocalPosition({2,0,0});detachedChild->GetTransform()->SetLocalPosition({1,0,0});
    Position(detachedChild->GetTransform()->GetWorldMatrix(),3,"Detached hierarchy did not resolve matrices");
    Check(second->AddChild(detached,false),"Cannot attach detached hierarchy");
    Position(detachedChild->GetTransform()->GetWorldMatrix(),-2,"Detached attachment retained old world matrix");
    auto* deepest=scene->CreateGameObject("Deep root");
    for(unsigned index=0;index<512;++index){deepest=scene->CreateGameObject("Child",deepest);deepest->GetTransform()->SetLocalPosition({1,0,0});}
    Position(deepest->GetTransform()->GetWorldMatrix(),512,"Deep iterative resolution failed");
    Position(deepest->GetTransform()->GetWorldMatrix(),512,"Deep warmed cache changed values");
    Check(runtime.DestroyScene(scene),"Cannot clean cached transform scene");
}

unsigned Initialized=0,Updated=0,Fixed=0;
class TickScript final:public ScriptBehaviour {
public:
    explicit TickScript(IGRuntime*) {}
protected:
    void OnInitialized(IGRuntime*)override{++Initialized;}
    void Update(IGRuntime*,float)override{++Updated;}
    void FixedUpdate(IGRuntime*,float)override{++Fixed;}
};
class Observer final:public IRuntimePropertyObserver {
public: unsigned Calls=0;
    void OnRuntimeObjectPropertiesChanged(std::uint64_t,std::uint64_t)override{++Calls;}
};
struct ClipResources final:IRuntimeResourceProvider {
    std::uint64_t GetRevision()const override{return 1;}
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&)override{return false;}
    bool LoadMesh(const ResourceReference&,MeshRenderData&,std::string&)override{return false;}
    bool LoadMaterial(const ResourceReference&,MaterialRenderData&,std::string&)override{return false;}
    bool LoadSkeleton(const ResourceReference&,SkeletonData& data,std::string&)override {
        data={};data.Nodes={{"a","A",-1,{}},{"b","B",0,{}}};return true;
    }
    bool LoadAnimationClip(const ResourceReference& ref,AnimationClipData& data,std::string&)override {
        data={};data.Duration=1;data.SampleRate=1;data.Tracks={"a","b"};
        AnimationFrame first,last;first.Poses.resize(2);last.Poses.resize(2);last.Time=1;
        if(ref.LocalID==2)last.Poses[0].Position.X=1;
        last.Poses[1].Position.X=2;data.Frames={first,last};return true;
    }
};
void DirectClipCoverage() {
    ClipResources provider;
    Observer observer;
    Runtime runtime;
    runtime.SetResourceProvider(&provider);
    auto* scene=static_cast<Scene*>(runtime.CreateScene("Direct clip transform coverage"));
    auto* owner=scene->CreateGameObject("Animator");
    auto* a=scene->CreateGameObject("A",owner);
    auto* b=scene->CreateGameObject("B",a);
    auto* leaf=scene->CreateGameObject("Attachment",b);
    auto* animator=owner->AddComponent<IAnimatorComponent>();
    const auto aid=a->GetInstanceID(),bid=b->GetInstanceID();
    constexpr auto guid="0123456789abcdef0123456789abcdef";
    animator->SetSkeleton({guid,1});
    Check(animator->SetNodeBindings({{"a",aid},{"b",bid}}),"Cannot bind clip coverage fixture");
    Check(animator->PlayClip({guid,2},0,1,true),animator->GetLastError());
    runtime.Update(0);
    std::vector<RenderObjectChange> edits;
    const auto expect=[&](std::uint64_t after,std::initializer_list<std::uint64_t> ids) {
        Check(scene->GetRenderObjectChanges(after,edits)&&edits.size()==ids.size(),"Unexpected clip journal size");
        std::size_t i=0;
        for(auto id:ids) {
            const auto& edit=edits[i++];
            Check(edit.Kind==RenderObjectChangeKind::Transform&&edit.ObjectID==id&&edit.Revision>after,
                  "Wrong transform covered a clip edit");
        }
        Check(edits.back().Revision==scene->GetRenderRevision(),"Lost final clip revision");
    };
    const auto start=scene->GetRenderRevision();
    runtime.Update(.125f);
    Check(scene->GetRenderRevision()==start+2,"Clip lost an individual bone revision");
    expect(start,{aid});expect(start+1,{aid});
    Position(leaf->GetTransform()->GetWorldMatrix(),.375,"Clip missed a child transform");
    runtime.Update(.125f);
    expect(start+2,{aid});expect(start,{aid});
    Position(leaf->GetTransform()->GetPresentationWorldMatrix(),.75,"Slow reader lost a posed attachment");

    auto before=scene->GetRenderRevision();
    Check(animator->SeekClip(.5f),animator->GetLastError());
    expect(before,{aid,bid});
    Check(runtime.RegisterObjectPropertyObserver(bid,&observer),"Cannot watch clip bone");
    before=scene->GetRenderRevision();runtime.Update(.125f);
    runtime.UnregisterObjectPropertyObserver(bid,&observer);
    expect(before,{aid,bid});Check(observer.Calls==1,"Child property notification lost or duplicated");
    Check(b->AddComponent<ICameraComponent>(),"Cannot prepare mixed clip node");
    before=scene->GetRenderRevision();runtime.Update(.125f);expect(before,{aid,bid});
    Check(b->RemoveComponent<ICameraComponent>(),"Cannot restore bare clip node");

    // Bindings are unchanged while the actual parent chains diverge and reverse.
    Check(b->SetParent(owner,false),"Cannot split bound nodes");
    before=scene->GetRenderRevision();runtime.Update(.125f);expect(before,{aid,bid});
    Position(leaf->GetTransform()->GetWorldMatrix(),1.75,"Split hierarchy retained old parent");
    Check(a->SetParent(b,false),"Cannot reverse bound nodes");
    before=scene->GetRenderRevision();runtime.Update(.125f);expect(before,{aid,bid});
    Check(a->SetParent(owner,false)&&b->SetParent(a,false),"Cannot restore bound hierarchy");
    Check(animator->PlayClip({guid,3},0,1,true),animator->GetLastError());
    before=scene->GetRenderRevision();runtime.Update(.125f);expect(before,{bid});
    Position(leaf->GetTransform()->GetWorldMatrix(),.25,"Unchanged ancestor hid a bone change");

    // Force a real overflow independently of how often a pose coalesces.
    auto* x=scene->CreateGameObject("X")->GetTransform();
    auto* y=scene->CreateGameObject("Y")->GetTransform();
    const auto slow=scene->GetRenderRevision();
    for(std::size_t i=0;i<=RenderObjectHistory<>::MaximumWindow/2;++i) {
        x->SetLocalPosition({double(i+1),0,0});y->SetLocalPosition({double(i+1),0,0});
    }
    before=scene->GetRenderRevision();runtime.Update(.125f);
    Check(!scene->GetRenderObjectChanges(slow,edits),"Expired clip reader consumed a partial journal");
    expect(before,{bid});
    Position(leaf->GetTransform()->GetWorldMatrix(),.5,"Overflow retained a stale attachment");
    Check(runtime.DestroyScene(scene),"Cannot release clip coverage fixture");
}
class VisualEvents final:public IRuntimeListener {
public:
    unsigned Nodes=0,Visuals=0;
    SceneNodeEvent LastNode;
    Runtime* Owner=nullptr;bool Unsubscribe=false;
    void OnSceneNodeEvent(const SceneNodeEvent& event)override{++Nodes;LastNode=event;}
    void OnSceneVisualChanged(std::uint64_t)override{++Visuals;if(Unsubscribe)Owner->UnregisterListener(this);}
};
class TransformWithoutWriter final : public ITransformComponent {
public:
    TransformWithoutWriter():ITransformComponent(nullptr) {}
    const std::type_info& GetComponentType() const override {return typeid(ITransformComponent);}
    const char* GetTypeName() const override {return "TransformWithoutWriter";}
    Vector3d GetLocalPosition() const override {return {};}
    Quaternion GetLocalRotation() const override {return {};}
    Vector3 GetLocalScale() const override {return {1,1,1};}
    Mat4d GetLocalMatrix() const override {return {};}
    Mat4d GetWorldMatrix() const override {return {};}
    void SetLocalPosition(Vector3d) override {++Writes;}
    bool SetLocalRotation(Quaternion) override {++Writes;return true;}
    void SetLocalScale(Vector3) override {++Writes;}
    unsigned Writes=0;
};
void LocalTRS(Runtime& runtime) {
    auto* scene=runtime.CreateScene("Atomic local transform");
    auto* parent=scene->CreateGameObject("Parent");
    auto* object=scene->CreateGameObject("Batched",parent);
    auto* pose=object->GetTransform();
    auto* native=dynamic_cast<TransformComponent*>(pose);
    auto* reference=scene->CreateGameObject("Individual setters",parent)->GetTransform();
    auto* writer=dynamic_cast<ILocalTransformWriter*>(pose);
    Check(native&&writer,"Built-in transform is missing the local TRS extension");
    parent->GetTransform()->SetLocalPosition({0,1e12,0});
    const Vector3d position{-0.,-1e12+.0005,12};
    const Quaternion rotation{0,-4,0,0};
    const Vector3 scale{-2,0,3};
    reference->SetLocalPosition(position);
    Check(reference->SetLocalRotation(rotation),"Cannot prepare reference rotation");
    reference->SetLocalScale(scale);
    const auto sameMatrix=[](const Mat4d& a,const Mat4d& b){return !std::memcmp(a.Data,b.Data,sizeof(a.Data));};
    runtime.ProcessPendingEvents();
    VisualEvents listener;
    Observer observer;
    Check(runtime.RegisterListener(&listener)&&runtime.RegisterObjectPropertyObserver(object->GetInstanceID(),&observer),
          "Cannot observe local TRS");
    const auto revision=scene->GetAuthoringRevision();
    const auto localRevision=native->GetAuthoringRevision();
    const auto epoch=runtime.GetTransformEpoch();
    TransformWithoutWriter custom;
    Check(!custom.SetLocalTRS(position,rotation,scale)&&custom.Writes==0,
          "Transform without the extension performed partial writes");
    Check(!scene->GetTransform()->SetLocalTRS({},{},{1,1,1})&&!scene->GetTransform()->SetLocalTRS(position,rotation,scale),
          "Scene root accepted TRS");
    Check(pose->SetLocalTRS(position,rotation,scale)&&pose->GetLocalRotation().Y==1&&
          sameMatrix(pose->GetLocalMatrix(),reference->GetLocalMatrix())&&
          sameMatrix(pose->GetWorldMatrix(),reference->GetWorldMatrix()),"Local TRS differs from individual setters");
    std::vector<SceneAuthoringChange> edits;
    Check(runtime.GetTransformEpoch()==epoch+1&&native->GetAuthoringRevision()==localRevision+1&&
          scene->GetAuthoringRevision()==revision+1&&scene->GetAuthoringChanges(revision,edits)&&edits.size()==1&&
          edits[0].ObjectID==object->GetInstanceID()&&edits[0].ComponentType=="GRuntime.Transform",
          "Expected a single synchronous transform edit");
    runtime.ProcessPendingEvents();
    Check(listener.Nodes==1&&listener.Visuals==1&&observer.Calls==1&&
          listener.LastNode.Type==SceneNodeEventType::ComponentChanged&&listener.LastNode.ObjectID==object->GetInstanceID()&&
          listener.LastNode.ComponentType=="GRuntime.Transform","Local TRS delivered intermediate edits");

    auto equivalent=position;equivalent.X=0.;
    const auto nan=std::numeric_limits<float>::quiet_NaN();
    const auto inf=std::numeric_limits<double>::infinity();
    Check(writer->TrySetLocalTRS(position,rotation,scale)&&pose->SetLocalTRS(equivalent,{0,2,0,0},{-2,-0.f,3})&&
          !pose->SetLocalTRS({0,inf,2},{},{1,1,1})&&!pose->SetLocalTRS({}, {nan,0,0,1},{1,1,1})&&
          !pose->SetLocalTRS({}, {0,0,0,0},{1,1,1})&&!pose->SetLocalTRS({},{},{1,1,nan}),
          "Equivalent or invalid TRS returned the wrong result");
    runtime.ProcessPendingEvents();
    Check(runtime.GetTransformEpoch()==epoch+1&&native->GetAuthoringRevision()==localRevision+1&&
          scene->GetAuthoringRevision()==revision+1&&listener.Nodes==1&&listener.Visuals==1&&observer.Calls==1&&
          sameMatrix(pose->GetLocalMatrix(),reference->GetLocalMatrix())&&std::signbit(pose->GetLocalPosition().X)&&
          !std::signbit(pose->GetLocalScale().Y),"Unchanged or rejected input mutated the transform");
    runtime.UnregisterObjectPropertyObserver(object->GetInstanceID(),&observer);
    runtime.UnregisterListener(&listener);
    Check(pose->SetLocalTRS(equivalent,{},scale)&&std::signbit(pose->GetLocalPosition().X),
          "Changing rotation overwrote an unchanged signed zero");

    Check(native->SetEvaluatedPose(43,Translate(7),{})&&native->SetPhysicsPose(Translate(9),true),
          "Cannot establish animation and physics ownership");
    const auto display=Translate(11);
    native->SetPresentationPhysicsPose(&display);
    const auto presentation=runtime.GetPresentationEpoch();
    const auto driven=runtime.GetTransformEpoch();
    Check(pose->SetLocalTRS({9,0,0},{},scale)&&!pose->SetLocalTRS({4,5,6},{},{1,nan,3})&&
          runtime.GetTransformEpoch()==driven&&runtime.GetPresentationEpoch()==presentation&&
          !native->CanSetEvaluatedPose(43)&&sameMatrix(pose->GetPresentationWorldMatrix(),display),
          "Rejected or redundant TRS took over physics");
    Check(pose->SetLocalTRS({9,0,0},{},{1,2,3})&&native->CanSetEvaluatedPose(43)&&
          pose->IsAnimationDriven()&&sameMatrix(pose->GetLocalMatrix(),Translate(7))&&
          sameMatrix(pose->GetPresentationWorldMatrix(),pose->GetWorldMatrix()),
          "Scale edit lost animation or retained interpolated physics");
    native->ClearEvaluatedPose(43);
    Check(sameMatrix(pose->GetLocalMatrix(),RuntimeMath::ComposeTRSd({9,0,0},{},{1,2,3})),
          "Scale edit lost the current physics translation");
    Check(runtime.DestroyScene(scene),"Cannot release local TRS fixture");
}
void VisualAuthoringBoundary(Runtime& runtime) {
    auto* scene=runtime.CreateScene("Visual/authored boundary");auto* object=scene->CreateGameObject("Posed node");
    runtime.ProcessPendingEvents();
    VisualEvents listener;listener.Owner=&runtime;Check(runtime.RegisterListener(&listener),"Cannot register visual fixture");
    const auto revision=scene->GetAuthoringRevision();
    auto* transform=dynamic_cast<TransformComponent*>(object->GetTransform());
    Check(transform&&transform->SetEvaluatedPose(17,Translate(2),{})&&transform->SetEvaluatedPose(17,Translate(3),{}),"Cannot evaluate visual fixture");
    Check(scene->GetAuthoringRevision()==revision,"Visual poses advanced authored revision");
    runtime.ProcessPendingEvents();
    Check(listener.Visuals==1&&listener.Nodes==0,"Evaluated poses were not coalesced to one visual-only scene event");
    runtime.ProcessPendingEvents();Check(listener.Visuals==1,"Idle event dispatch repeated a visual event");
    transform->SetLocalPosition({4,0,0});std::vector<SceneAuthoringChange> changes;
    Check(scene->GetAuthoringRevision()>revision&&scene->GetAuthoringChanges(revision,changes)&&changes.size()==1&&
          changes[0].ComponentType=="GRuntime.Transform",
          "Direct setter authored revision waited for event dispatch");
    listener.Unsubscribe=true;runtime.ProcessPendingEvents();
    Check(listener.Nodes==1&&listener.Visuals==2,"Authored/visual delivery or visual self-unsubscribe failed");
    Check(listener.LastNode.Type==SceneNodeEventType::ComponentChanged&&listener.LastNode.ObjectID==object->GetInstanceID()&&
          listener.LastNode.Name=="Posed node"&&listener.LastNode.ComponentType=="GRuntime.Transform",
          "Queued transform notification lost its public payload");
    transform->SetLocalPosition({5,0,0});runtime.ProcessPendingEvents();
    Check(listener.Nodes==1&&listener.Visuals==2,"Visual self-unsubscribe retained the listener");
    Check(runtime.DestroyScene(scene),"Cannot clean visual fixture");
}
void LargeAuthoringBatches(Runtime& runtime) {
    auto* scene=runtime.CreateScene("Large authoring batches");
    auto* unaffected=scene->CreateGameObject("Unchanged sibling");
    const auto beforeCreate=scene->GetAuthoringRevision();
    std::string error;
    Check(runtime.BeginConstruction(error),error);
    auto* root=scene->CreateGameObject("Wide subtree");
    constexpr unsigned children=2200;
    for(unsigned index=0;index<children;++index)
        Check(scene->CreateGameObject("Child",root),"Cannot create authoring fixture child");
    Check(runtime.EndConstruction(error),error);
    unaffected->SetName("Following ordinary edit");
    std::vector<SceneAuthoringChange> changes;
    Check(scene->GetAuthoringChanges(beforeCreate,changes)&&changes.size()==children+2&&
          changes.front().ObjectID==root->GetInstanceID()&&changes.back().Type==SceneNodeEventType::Rename,
          "A large construction lost its initial authoring changes");
    const auto rootID=root->GetInstanceID();
    const auto beforeDelete=scene->GetAuthoringRevision();
    Check(scene->DestroyGameObject(root),"Cannot delete authoring fixture");
    Check(scene->GetAuthoringChanges(beforeDelete,changes)&&changes.size()==children+1&&
          changes.back().ObjectID==rootID&&changes.back().Type==SceneNodeEventType::Destroy,
          "A large deletion lost its initial authoring changes");
    Check(!scene->GetAuthoringChanges(beforeCreate,changes),"Expired authoring batch was retained");
    Check(runtime.DestroyScene(scene),"Cannot clean large authoring fixture");
}
void SuspendedScenes(Runtime& runtime) {
    Internal::RegisterScriptClass<TickScript>("tick-cache-fixture","TickScript",__FILE__,{"fixture",1},{});
    std::string error;Check(runtime.RegisterScriptType(Internal::ScriptModuleTypes().back(),error),error);
    auto* scene=runtime.CreateScene("Suspended scene");scene->SetSimulationEnabled(false);
    auto* object=scene->CreateGameObject("Observed");
    Check(runtime.AddScriptComponent(object,"tick-cache-fixture",{"fixture",1},0,error),error);
    Check(runtime.BeginExecution(error),error);Check(Initialized==1,"Suspended scene skipped initialization");
    Observer observer;Check(runtime.RegisterObjectPropertyObserver(object->GetInstanceID(),&observer),"Cannot observe suspended scene object");
    object->GetTransform()->SetLocalPosition({2,0,0});
    runtime.Update(0);runtime.FixedUpdate(.1f);
    Check(Updated==0&&Fixed==0,"Suspended scene ticked components");
    Check(observer.Calls>0,"Suspended update stopped dispatching property events");
    scene->SetSimulationEnabled(true);runtime.Update(.1f);runtime.FixedUpdate(.1f);
    Check(Updated==1&&Fixed==1,"Enabling scene did not resume variable/fixed callbacks");
    scene->SetSimulationEnabled(false);runtime.Update(.1f);runtime.FixedUpdate(.1f);
    Check(Updated==1&&Fixed==1,"Disabling scene retained active tick traversal");
    runtime.UnregisterObjectPropertyObserver(object->GetInstanceID(),&observer);
    Check(runtime.EndExecution(error),error);Check(runtime.DestroyScene(scene),"Cannot clean suspended scene");
}
}
int main() {
    try{DirectClipCoverage();Runtime runtime;SparseNodeOrder(runtime);WorldPrecision(runtime);Transforms(runtime);LocalTRS(runtime);VisualAuthoringBoundary(runtime);LargeAuthoringBatches(runtime);SuspendedScenes(runtime);
        std::cout<<"PASS transform cache: ancestors, reparent/deferred/detached/deep trees, authored/animation/physics precedence, suspension preserves initialization/events and resumes ticks\n";return 0;
    }catch(const std::exception& error){std::cerr<<"FAIL "<<error.what()<<'\n';return 1;}
}
