#include "GRuntimeExport.h"
#include "RuntimeRenderChanges.h"
#include "RuntimeSceneStateApi.h"
#include "RuntimeSurfaceBinding.h"
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace GRuntime;
void Check(bool success,const std::string& message) {
    if (!success) throw std::runtime_error(message);
}
ResourceReference Mesh(std::uint64_t id) {return {"481128854903f44e9642d3208ade481b",id};}
MeshRenderData Triangle(float x) {
    MeshRenderData mesh;
    const std::array<Vector3,3> positions{{{x,0,0},{1,0,0},{0,1,0}}};
    const std::array<std::uint32_t,3> indices{0,1,2};
    mesh.VertexCount=3;
    mesh.VertexStride=sizeof(Vector3);
    mesh.IndexCount=3;
    mesh.IndexOffset=sizeof(positions);
    mesh.Bytes.resize(sizeof(positions)+sizeof(indices));
    std::memcpy(mesh.Bytes.data(),positions.data(),sizeof(positions));
    std::memcpy(mesh.Bytes.data()+mesh.IndexOffset,indices.data(),sizeof(indices));
    mesh.Sections={{0,3,0}};
    mesh.MorphChannels={{1,"Input",-2,2,0,{{1,{{0,{0,0,1}}}}},MorphEvaluationMode::LinearExtrapolation},
                        {2,"Tilt",-2,2,0,{{1,{{1,{0,0,1}}}}},MorphEvaluationMode::LinearExtrapolation}};
    return mesh;
}
struct Provider final:IRuntimeResourceProvider {
    std::function<void()> DuringRead;
    unsigned Reads=0;
    std::uint64_t Revision=1;
    std::uint64_t GetRevision() const override {return Revision;}
    std::uint64_t GetResourceRevision(const ResourceReference& r) const override {return r.LocalID==1?Revision:1;}
    bool LoadMesh(const ResourceReference& r,MeshRenderData& out,std::string&) override {
        ++Reads;
        if (DuringRead) {
            auto callback=std::move(DuringRead);
            DuringRead={};
            callback();
        }
        out=Triangle(r.LocalID==3?.25f:0);
        return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override {return false;}
    bool LoadMaterial(const ResourceReference&,MaterialRenderData&,std::string&) override {return false;}
};
struct Part {
    IGameObject* Node;
    IMeshComponent* Geometry;
    IMeshRendererComponent* Renderer;
    explicit Part(IScene& scene,std::uint64_t mesh):Node(scene.CreateGameObject("Panel")),
        Geometry(Node->AddComponent<IMeshComponent>()),Renderer(Node->AddComponent<IMeshRendererComponent>()) {
        Geometry->SetMesh(Mesh(mesh));
    }
    std::uint64_t ID() const {return Node->GetInstanceID();}
    RenderPartChange Edit() const {RenderPartChange p;p.ObjectID=ID();return p;}
};
SurfaceBinding Link(const Part& source,float x=0) {
    std::string error;
    SurfaceBinding binding{source.ID()};
    Check(BuildSurfaceBinding(Triangle(x),Triangle(0),{},binding.Data,error),error);
    return binding;
}
float Output(IMeshRendererComponent& renderer) {
    MorphHandle h;
    float out=0;
    Check(renderer.ResolveMorph(2,h)&&renderer.ReadMorphWeight(h,MorphSource::Evaluated,out),"Read corrective output");
    return out;
}
void Restore(IGRuntime& runtime,IScene& original,const Part& source,const Part& follower) {
    auto& state=dynamic_cast<IRuntimeSceneState&>(runtime);
    std::vector<SceneNodeState> nodes;
    std::string error;
    const std::array ids{follower.ID(),source.ID()};
    Check(state.ReadSceneNodes(&original,ids,nodes,error),error);
    auto item=std::find_if(nodes[0].Components.begin(),nodes[0].Components.end(),
        [](const auto& value){return value.Type=="GRuntime.MeshRenderer";});
    Check(item!=nodes[0].Components.end(),"Follower component missing");
    const auto old=item->Data;
    Check(!state.RemapSceneComponentReferences(*item,[](auto,auto){return 0;},error) &&
          item->Data==old,"Unresolved source was silently removed");
    Check(state.RemapSceneComponentReferences(*item,[&](auto kind,auto id){
        Check(kind==SceneReferenceKind::ObjectID && id==source.ID(),"Unexpected reference");
        return id;
    },error),error);
    Check(runtime.BeginConstruction(error),error);
    auto* partial=runtime.CreateScene("Partial");
    const std::map<std::uint64_t,std::uint64_t> partialMap{
        {original.GetInstanceID(),partial->GetInstanceID()},
        {source.ID(),partial->CreateGameObject("Source")->GetInstanceID()},
        {follower.ID(),partial->CreateGameObject("Follower")->GetInstanceID()}};
    std::size_t completed=0;
    const auto layer=nodes[1].Layer;
    nodes[1].Layer=32;
    Check(!state.WriteSceneNodes(partial,nodes,partialMap,completed,error) && !completed && !error.empty(),
          "Counted a pending follower before the source restored");
    Check(runtime.DestroyScene(partial),"Discard partially restored scene");
    Check(runtime.EndConstruction(error),error);

    nodes[1].Layer=layer;
    Check(runtime.BeginConstruction(error),error);
    auto* clone=runtime.CreateScene("Second");
    auto* root=clone->CreateGameObject("Source");
    auto* child=clone->CreateGameObject("Follower");
    const std::map<std::uint64_t,std::uint64_t> map{{original.GetInstanceID(),clone->GetInstanceID()},
        {source.ID(),root->GetInstanceID()},{follower.ID(),child->GetInstanceID()}};
    const bool restored=state.WriteSceneNodes(clone,nodes,map,completed,error);
    const auto detail=error;
    Check(runtime.EndConstruction(error),error);
    Check(restored && completed==2,"Restoring follower before source: "+detail);
    const auto* link=child->GetComponent<IMeshRendererComponent>()->GetSurfaceBinding();
    Check(link && link->SourceObjectID==root->GetInstanceID(),"Clone linked back to original");
    auto* renderer=root->GetComponent<IMeshRendererComponent>();
    Check(renderer->GetMorphDrivers() && renderer->EvaluateMorphDrivers(error),error);
    Check(Output(*renderer)==.25f,"Transient driver input leaked into scene");
    Check(clone->DestroyGameObject(root),"Destroy cloned source");
    Check(!child->GetComponent<IMeshRendererComponent>()->GetSurfaceBinding(),"Deleted source kept alive");
    Check(follower.Renderer->GetSurfaceBinding()!=nullptr,"Instance isolation");
}
void CheckPrepared(IGRuntime& runtime,Provider& provider,IScene& scene) {
    Part source(scene,1),target(scene,2);
    auto edit=target.Edit();
    edit.Surface=Link(source);
    std::string error;
    const auto generation=runtime.GetResourceProviderGeneration();
    const auto revision=provider.Revision;
    const auto rest=Triangle(0);
    Check(generation!=0,"Missing resource provider generation");
    std::thread prepare([&] {
        edit.PreparedSurface=SurfaceValidation::Prepare(generation,Mesh(1),revision,rest,Mesh(2),1,rest,edit.Surface->Data,error);
    });
    prepare.join();
    Check(bool(edit.PreparedSurface),error);
    auto damaged=std::make_shared<SurfaceBindingData>(*edit.Surface->Data);
    damaged->Points[0].Offset.X+=.5f;
    Check(!SurfaceValidation::Prepare(generation,Mesh(1),revision,rest,Mesh(2),1,rest,damaged,error),
          "Invalid mapping received a validation result");
    const auto reads=provider.Reads;
    const auto apply=[&]{return scene.ApplyRenderChanges({{edit},{}},error);};
    auto original=edit.Surface;
    edit.Surface->Data=damaged;
    Check(!apply() && !target.Renderer->GetSurfaceBinding(),"Substituted mapping accepted");
    edit.Surface.reset();
    Check(!apply(),"Validation without a map");
    edit.Surface=original;
    Check(apply(),error);
    Check(target.Renderer->GetSurfaceBinding()->Data==original->Data && provider.Reads==reads,
          "Owner reloaded geometry from a validated worker snapshot");
    ++provider.Revision;
    Check(!apply() && provider.Reads==reads,"Stale revision should reject before loading");
    Provider replacement;
    replacement.Revision=revision;
    runtime.SetResourceProvider(&replacement);
    const auto changed=runtime.GetResourceProviderGeneration();
    const bool replaced=apply();
    runtime.SetResourceProvider(&provider);
    Check(changed && changed!=generation && !replaced && !replacement.Reads,"Validation crossed a provider boundary");
    Check(scene.DestroyGameObject(source.Node) && scene.DestroyGameObject(target.Node),"Release prepared objects");
}
void CheckDetachedDriver(IScene& scene,IScene& other) {
    auto* owner=scene.CreateGameObject("Rig");
    auto* bone=scene.CreateGameObject("Pivot",owner);
    auto* animator=owner->AddComponent<IAnimatorComponent>();
    Check(animator->SetNodeBindings({{"Pivot",bone->GetInstanceID()}}),"Bind pivot");
    Part target(scene,2);
    MorphDriverSet drivers;
    drivers.AnimatorObjectID=owner->GetInstanceID();
    drivers.Drivers={{2,{MorphDriverSource::JointAngle,0,0,"Pivot"}}};
    std::string error;
    Check(target.Renderer->SetMorphDrivers(&drivers,error),error);
    Check(owner->SetParent(nullptr,false) && !other.AddChild(owner,false) && scene.AddChild(owner,false),
          "Reattached Animator crossed scenes");
    Check(target.Node->SetParent(nullptr,false) && !other.AddChild(target.Node,false),"Reattached driver crossed scenes");
    Check(owner->RemoveComponent<IAnimatorComponent>() && scene.AddChild(target.Node,false) &&
          !target.Renderer->GetMorphDrivers(),"Detached renderer retained a stale Animator");
    Check(scene.DestroyGameObject(owner) && scene.DestroyGameObject(target.Node),"Release detached objects");
}
void Run(IGRuntime& runtime,Provider& provider) {
    auto* scene=runtime.CreateScene("Panels");
    auto* other=runtime.CreateScene("Independent");
    CheckPrepared(runtime,provider,*other);
    CheckDetachedDriver(*scene,*other);
    Part source(*scene,1),first(*scene,2),second(*scene,2),foreign(*other,1);
    auto link=Link(source);
    std::string error;
    Check(!source.Renderer->SetSurfaceBinding(&link,error),"Self link");
    Check(!foreign.Renderer->SetSurfaceBinding(&link,error),"Foreign scene link");
    auto sourceEdit=source.Edit();
    sourceEdit.Visible=false;
    sourceEdit.Drivers.emplace();
    sourceEdit.Drivers->Parameters={{3,.25f}};
    sourceEdit.Drivers->Drivers={{2,{MorphDriverSource::Parameter,3},{{MorphDriverOp::Add,{MorphDriverSource::Channel,1}}}}};
    sourceEdit.Base=std::vector<MorphWeight>{{1,-.75f}};
    auto edit=first.Edit();edit.Surface=link;
    auto more=second.Edit();more.Surface=link;
    Check(scene->ApplyRenderChanges({{edit,more,sourceEdit},{}},error),error);
    Check(!source.Renderer->IsVisible() && Output(*source.Renderer)==-.5f,"Signed corrective on a hidden source");
    Check(source.Renderer->SetMorphDriverParameter(3,.125f),"Parameter override");
    runtime.Update(.01f);
    Check(Output(*source.Renderer)==-.625f,"Late corrective evaluation");
    const auto reads=provider.Reads;
    for (int i=0;i<50;++i) runtime.Update(.01f);
    Check(Output(*source.Renderer)==-.625f && provider.Reads==reads,"Repeated evaluation drift or resource reload");
    auto reverse=Link(first);
    Check(!source.Renderer->SetSurfaceBinding(&reverse,error),"Cycle");
    Check(!second.Renderer->SetSurfaceBinding(&reverse,error),"Cascade");
    bool wrongThread=false;
    std::thread worker([&]{std::string detail;wrongThread=first.Renderer->SetSurfaceBinding(nullptr,detail);});
    worker.join();
    Check(!wrongThread && first.Renderer->GetSurfaceBinding(),"Surface changed off owner thread");
    Restore(runtime,*scene,source,first);
    Check(first.Node->SetParent(nullptr,false) && !other->AddChild(first.Node,false) &&
          scene->AddChild(first.Node,false) && first.Renderer->GetSurfaceBinding(),
          "Detached follower crossed scene boundary or lost its binding");
    Check(source.Node->SetParent(nullptr,false) && !other->AddChild(source.Node,false) &&
          scene->AddChild(source.Node,false) && second.Renderer->GetSurfaceBinding(),
          "Detached source stranded its followers");
    RenderChangeTicket ticket;
    Check(scene->PrepareRenderChanges({{edit},{}},ticket,error),error);
    bool called=false;
    provider.DuringRead=[&] {
        std::string detail;
        RenderChangeTicket secondTicket;
        Check(runtime.IsExecuting(),"Provider could destroy the current renderer during a read");
        Check(!scene->CancelRenderChanges(ticket),"Reentrant cancellation invalidated the pending collection");
        Check(!scene->PrepareRenderChanges({{edit},{}},secondTicket,detail),"Nested preparation superseded active work");
        Check(!scene->ApplyRenderChanges({{edit},{}},detail),"Nested publication");
        called=true;
    };
    runtime.ProcessPendingEvents();
    Check(called && error.empty(),"Pending validation did not read geometry");
    ++provider.Revision;
    Check(!scene->CommitRenderChanges(ticket,error),"Stale source revision committed");
    auto swap=source.Edit();
    swap.Mesh=Mesh(3);
    swap.Visible=true;
    edit.Surface=Link(source,.25f);
    Check(!scene->ApplyRenderChanges({{edit,swap},{}},error),"Accepted stale second follower");
    Check(!source.Renderer->IsVisible() && source.Geometry->GetMesh()==Mesh(1) &&
          first.Renderer->GetSurfaceBinding()->Data==link.Data && source.Renderer->GetMorphDrivers(),
          "Failed batch wrote live state");
    more.Surface=SurfaceBinding{};
    Check(scene->ApplyRenderChanges({{edit,swap,more},{}},error),error);
    Check(!second.Renderer->GetSurfaceBinding() && source.Geometry->GetMesh()==Mesh(3) &&
          first.Renderer->GetSurfaceBinding()->Data==edit.Surface->Data,"Replacement and detach did not commit");
    source.Geometry->SetMesh(Mesh(1));
    Check(!first.Renderer->GetSurfaceBinding(),"Direct mesh replacement retained a stale map");
    Check(first.Renderer->SetSurfaceBinding(&link,error),error);
    Check(source.Node->RemoveComponent<IMeshRendererComponent>(),"Remove source renderer");
    Check(!first.Renderer->GetSurfaceBinding(),"Removed renderer left a link");
}
}
int main(int argc,char** argv) {
    if (argc!=2) return 2;
    Provider provider;
    std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
    if (!runtime) return 3;
    try {
        runtime->SetResourceProvider(&provider);
        Run(*runtime,provider);
        runtime->SetResourceProvider(nullptr);
        std::cout<<"Deformation links, scene isolation and transactional failure checks passed\n";
        return 0;
    } catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
}
