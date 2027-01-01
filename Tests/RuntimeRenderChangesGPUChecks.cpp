#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "RuntimeRenderChanges.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>

namespace {
using namespace GRuntime;
using Image=std::vector<std::uint8_t>;
using enum RenderChangeState;
ResourceReference Ref(unsigned id) {return {"78d23da3480e47d1b410b0274c163905",id};}
void Check(bool ok,const std::string& message) {if (!ok) throw std::runtime_error(message);}
struct Resources final : IRuntimeResourceProvider {
    unsigned TextureReads=0;
    std::map<std::uint64_t,unsigned> MeshReads;
    std::uint64_t GetRevision() const override {return 1;}
    bool LoadMesh(const ResourceReference& ref,MeshRenderData& m,std::string&) override {
        ++MeshReads[ref.LocalID];
        m={};
        const float d=ref.LocalID==1?-.5f:.25f;
        const std::array<float,18> vertices={d-.3f,-.25f,0, 0,0,1, d+.3f,-.25f,0, 0,0,1, d,.35f,0, 0,0,1};
        const std::array<std::uint32_t,3> indices={0,1,2};
        m.VertexCount=3;m.VertexStride=24;
        m.IndexCount=3;m.IndexOffset=sizeof(vertices);
        m.Bytes.resize(sizeof(vertices)+sizeof(indices));
        std::memcpy(m.Bytes.data(),vertices.data(),sizeof(vertices));
        std::memcpy(m.Bytes.data()+sizeof(vertices),indices.data(),sizeof(indices));
        m.Sections={{0,3,0}};
        m.LocalBounds={{d,.05f,0},{.3f,.3f,0}};
        if (ref.LocalID!=1)
            m.MorphChannels={{5,"Offset",0,1,0,{{1,{{0,{.2f,0,0}},{1,{.2f,0,0}},{2,{.2f,0,0}}}}}}};
        return true;
    }
    bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& m,std::string&) override {
        m={};m.DoubleSided=true;
        if (ref.LocalID==13) m.BaseColorTexture=Ref(90);
        return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData& data,std::string& error) override {
        ++TextureReads;data={};error="intentional missing texture";return false;
    }
};
struct Inbox final : IRuntimeListener {
    std::map<std::uint64_t,std::vector<RenderChangeEvent>> Events;
    void OnSceneNodeEvent(const SceneNodeEvent&) override {}
    void OnRenderChangeEvent(const RenderChangeEvent& e) override {Events[e.Ticket.Request].push_back(e);}
    void Expect(RenderChangeTicket ticket,std::initializer_list<RenderChangeState> desired) const {
        auto it=Events.find(ticket.Request);
        Check(it!=Events.end() && std::equal(desired.begin(),desired.end(),it->second.begin(),it->second.end(),
              [](auto state,const auto& event){return state==event.State && (state!=Failed || !event.Error.empty());}),
              "unexpected GPU preparation events for ticket "+std::to_string(ticket.Request));
    }
};
Image Capture(IRuntimeViewport& output,const RenderView& view,bool allowDiagnostic=false) {
    if (!output.Render(view) || (!allowDiagnostic && !output.GetLastError().empty()))
        throw std::runtime_error("render: "+output.GetLastError());
    Image result;
    std::string error;
    if (!output.ReadPixels(result,error) || result.empty()) throw std::runtime_error("readback: "+error);
    return result;
}
void Run(IGRuntime& runtime,Resources& resources,std::unique_ptr<IRuntimeViewport>& first,Inbox& inbox) {
    auto* scene=runtime.CreateScene("Assembly");
    auto* piece=scene->CreateGameObject("Piece");
    auto* mesh=piece->AddComponent<IMeshComponent>();
    auto* renderer=piece->AddComponent<IMeshRendererComponent>();
    mesh->SetMesh(Ref(1));
    Check(renderer->SetMaterials({Ref(11)}),"initial material");
    RenderView view;
    view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};
    view.Camera.Position={0,0,5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=2;
    view.Camera.Projection.NearPlane=.1f;view.Camera.Projection.FarPlane=50;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"camera");
    std::string error;
    const auto old=Capture(*first,view);
    auto enqueue=[&](unsigned geometry,unsigned material) {
        RenderChangeSet request;
        auto& part=request.Parts.emplace_back();
        part.ObjectID=piece->GetInstanceID();
        part.Mesh=Ref(geometry);
        part.Materials=std::vector<ResourceReference>{Ref(material)};
        part.Base=std::vector<MorphWeight>{{5,.8f}};
        part.Overrides=std::vector<MaterialOverride>{{0,"BaseColor",Color{.1f,.9f,.3f,1}}};
        RenderChangeTicket ticket;
        if (!scene->PrepareRenderChanges(request,ticket,error)) throw std::runtime_error(error);
        runtime.ProcessPendingEvents();
        inbox.Expect(ticket,{Pending});
        Check(!scene->CommitRenderChanges(ticket,error) && error.starts_with("Pending"),"published before drawable frame");
        return ticket;
    };
    auto cancelled=enqueue(4,13);
    Check(scene->CancelRenderChanges(cancelled),"cancel in-flight");
    Check(Capture(*first,view)==old && !resources.TextureReads,"cancelled GPU upload still ran");
    runtime.ProcessPendingEvents();
    inbox.Expect(cancelled,{Pending,Cancelled});
    auto broken=enqueue(3,13);
    Check(Capture(*first,view,true)==old && resources.TextureReads>0,"GPU preload failure not injected");
    runtime.ProcessPendingEvents();
    inbox.Expect(broken,{Pending,Failed});
    Check(!scene->CommitRenderChanges(broken,error) && mesh->GetMesh()==Ref(1),"partially published failed candidate");
    auto previous=enqueue(3,11);
    auto next=enqueue(2,12);
    inbox.Expect(previous,{Pending,Superseded});
    Check(Capture(*first,view)==old,"preparation changed the old frame");
    runtime.ProcessPendingEvents();
    inbox.Expect(next,{Pending,Ready});
    if (!scene->CommitRenderChanges(next,error)) throw std::runtime_error(error);
    Check(!scene->CommitRenderChanges(previous,error),"late completion overwrote newer geometry");
    runtime.ProcessPendingEvents();
    inbox.Expect(next,{Pending,Ready,Committed});
    const auto updated=Capture(*first,view);
    Check(updated!=old && mesh->GetMesh()==Ref(2) && first->GetStatistics().MorphDispatches==1,
          "replacement did not reach the deforming draw");
    std::unique_ptr<IRuntimeViewport> second(runtime.CreateOffscreenRenderer(128,128,&resources,error));
    Check(second && Capture(*second,view)==updated,"viewports disagree on the published state");
    for (int i=0;i<8;++i) {
        second.reset();
        second.reset(runtime.CreateOffscreenRenderer(128,128,&resources,error));
        Check(second && Capture(*second,view)==updated && !second->GetStatistics().MorphDispatches,
              "a sibling viewport lost a resident shape");
    }
    auto dropped=enqueue(5,11);
    second.reset();first.reset();
    runtime.ProcessPendingEvents();
    inbox.Expect(dropped,{Pending,Failed});
    Check(mesh->GetMesh()==Ref(2),"closing last GPU lease published a pending change");
    first.reset(runtime.CreateOffscreenRenderer(128,128,&resources,error));
    Check(first && Capture(*first,view)==updated,"view recreation lost the committed appearance");
    auto expired=enqueue(5,11);
    Check(Capture(*first,view)==updated,"uncommitted replacement reached the viewport");
    runtime.ProcessPendingEvents();
    inbox.Expect(expired,{Pending,Ready});
    first.reset();
    first.reset(runtime.CreateOffscreenRenderer(128,128,&resources,error));
    Check(first && Capture(*first,view)==updated,"recreated viewport changed appearance");
    Check(!scene->CommitRenderChanges(expired,error) && error.find("StaleHandle")!=std::string::npos &&
          mesh->GetMesh()==Ref(2),"reused a prepared upload from a destroyed GPU cache");
    runtime.ProcessPendingEvents();
    inbox.Expect(expired,{Pending,Ready,Failed});
    auto fresh=enqueue(5,11);
    Check(Capture(*first,view)==updated,"preparing a fresh ticket published early");
    runtime.ProcessPendingEvents();
    if (!scene->CommitRenderChanges(fresh,error)) throw std::runtime_error(error);
    runtime.ProcessPendingEvents();
    inbox.Expect(fresh,{Pending,Ready,Committed});
    Check(mesh->GetMesh()==Ref(5),"fresh ticket failed after GPU cache replacement");
}
}
int main(int argc,char** argv) {
    if (argc!=2) return 2;
    try {
        Resources resources;
        Inbox inbox;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(runtime && runtime->RegisterListener(&inbox),"runtime");
        runtime->SetResourceProvider(&resources);
        std::string error;
        std::unique_ptr<IRuntimeViewport> view(runtime->CreateOffscreenRenderer(128,128,&resources,error));
        if (!view) {std::cerr<<"SKIP "<<error<<'\n';return 77;}
        Run(*runtime,resources,view,inbox);
        view.reset();
        runtime->UnregisterListener(&inbox);
        runtime->SetResourceProvider(nullptr);
        std::cout<<"GPU preparation, cancellation, failure, multiple views and cache recreation passed\n";
        return 0;
    } catch (const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
