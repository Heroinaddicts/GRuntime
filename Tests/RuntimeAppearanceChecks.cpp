#include "GRuntimeExport.h"
#include "RuntimeResourceApi.h"
#include "RuntimeRenderChanges.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace GRuntime;

void Check(bool condition,const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Near(float actual,float expected,const char* label) {
    Check(std::abs(actual-expected)<1.e-5f,std::string(label)+" got "+std::to_string(actual)+", expected "+std::to_string(expected));
}
ResourceReference Ref(std::uint64_t id) {return {"bdcbfd739dc34eee8a664711b2195f3c",id};}
enum : unsigned {
    Plain=1, Alternate, NoChannel, TwoSlots, Lit, Cutout, Custom, BadLayout, Program, BadProgram,
    ColorMap, NormalMap, CubeMap, Skeleton, Clip, Full, Reordered, Subset, Renamed, Missing, BadBind, Absent
};
constexpr MorphChannelID A=0x100000001ull,B=2;
struct Resources final : IRuntimeResourceProvider {
    std::map<std::uint64_t,unsigned> MeshReads,MaterialReads,TextureReads,ShaderReads;
    std::map<std::uint64_t,std::uint64_t> Versions;
    std::uint64_t Version=1;
    bool WrongNormalSpace=false;
    void Change(unsigned asset) {Versions[asset]=++Version;}
    std::uint64_t GetRevision() const override {return Version;}
    std::uint64_t GetResourceRevision(const ResourceReference& r) const override {
        const auto it=Versions.find(r.LocalID);
        return it==Versions.end()?1:it->second;
    }
    bool LoadMesh(const ResourceReference& r,MeshRenderData& mesh,std::string& error) override {
        ++MeshReads[r.LocalID];
        mesh={};
        if (r.LocalID==Absent) {error="missing synthetic mesh";return false;}
        mesh.VertexCount=6;
        mesh.Sections={{0,3,0},{3,3,r.LocalID==TwoSlots?1u:0u}};
        if (r.LocalID!=NoChannel)
            mesh.MorphChannels={{A,"Primary",-1,1,.35f,{{-1,{{0,{-1,0,0}}}},{1,{{0,{1,0,0}}}}}},
                                {B,"Secondary",0,1,0,{{1,{{1,{0,1,0}}}}}}};
        SkinBinding root{"base",{}},tip{"base/link",{}};
        if (r.LocalID==Full) mesh.Bones={root,tip};
        if (r.LocalID==Reordered) mesh.Bones={tip,root};
        if (r.LocalID==Subset) mesh.Bones={tip};
        if (r.LocalID==Renamed) mesh.Bones={{"another/link",{}},{"another",{}}};
        if (r.LocalID==Missing) mesh.Bones={root,{"unrelated/link",{}}};
        if (r.LocalID==BadBind) {
            tip.InverseBindMatrix.Data[12]=8;
            mesh.Bones={root,tip};
        }
        return true;
    }
    bool LoadTexture(const ResourceReference& r,TextureRenderData& data,std::string&) override {
        ++TextureReads[r.LocalID];
        data={};data.Width=data.Height=1;
        data.Dimension=r.LocalID==CubeMap?TextureDimension::Cube:TextureDimension::Texture2D;
        data.SRGB=r.LocalID!=NormalMap || WrongNormalSpace;
        return r.LocalID!=Absent;
    }
    bool LoadMaterial(const ResourceReference& r,MaterialRenderData& data,std::string& error) override {
        ++MaterialReads[r.LocalID];
        data={};data.ShadingModel=MaterialShadingModel::Lit;data.AlphaClip=r.LocalID==Cutout;
        if (r.LocalID==Absent) {error="missing synthetic material";return false;}
        if (r.LocalID==Custom || r.LocalID==BadLayout) {
            data.Shader=Ref(r.LocalID==Custom?Program:BadProgram);
            data.Properties={{"Tint",ShaderValueType::Float4},{"Axis",ShaderValueType::Float4},
                             {"Count",ShaderValueType::UInt},{"Factor",ShaderValueType::Float}};
            data.Properties.front().IsColor=true;
        }
        return true;
    }
    bool LoadShader(const ResourceReference& r,ShaderRenderData& data,std::string&) override {
        ++ShaderReads[r.LocalID];
        data={};
        auto& block=data.Passes.emplace_back().Fragment.Uniforms.emplace_back();
        block.Source=ShaderUniformSource::Material;
        block.Members={{"Tint",ShaderValueType::Float4,0,true},{"Axis",ShaderValueType::Float4,16,false},
                       {"Count",ShaderValueType::UInt,32,false},
                       {"Factor",r.LocalID==BadProgram?ShaderValueType::Int:ShaderValueType::Float,36,false}};
        return true;
    }
    bool LoadSkeleton(const ResourceReference&,SkeletonData& data,std::string&) override {
        data={};data.Nodes={{"base","base",-1,{}},{"base/link","link",0,{}}};return true;
    }
    bool LoadAnimationClip(const ResourceReference&,AnimationClipData& clip,std::string&) override {
        clip={};clip.Duration=1;
        clip.Tracks={"base","base/link"};
        TransformPose tip;tip.Position.X=2;
        clip.Frames={{0,{{},tip}},{1,{{},tip}}};
        clip.MorphTracks={{"attachment",A,0,false,{{0,0},{1,1}}}};
        return true;
    }
};

struct Part {
    IGameObject* Object;
    IMeshComponent* Mesh;
    IMeshRendererComponent* Renderer;
    ISkinnedMeshRendererComponent* Skin=nullptr;
    std::uint64_t ID() const {return Object->GetInstanceID();}
    explicit Part(IScene& scene,unsigned mesh=Plain,unsigned material=Lit) {
        Object=scene.CreateGameObject("Part");
        Check(Object!=nullptr,"create part");
        Mesh=Object->AddComponent<IMeshComponent>();
        Renderer=Object->AddComponent<IMeshRendererComponent>();
        Check(Mesh && Renderer && Renderer->SetMaterials({Ref(material)}),"attach render components");
        Mesh->SetMesh(Ref(mesh));
    }
    MorphHandle Handle(MorphChannelID channel=A) const {
        MorphHandle h;
        if (!Renderer->ResolveMorph(channel,h)) throw std::runtime_error("resolve morph: "+Renderer->GetAppearanceError());
        return h;
    }
    float Weight(MorphSource source=MorphSource::Evaluated,MorphChannelID channel=A) const {
        float value=0;
        Check(Renderer->ReadMorphWeight(Handle(channel),source,value),"read morph");
        return value;
    }
    const RendererAppearanceSnapshot& Snapshot() const {
        const auto* snapshot=Renderer->GetAppearanceSnapshot();
        Check(snapshot!=nullptr,"missing appearance snapshot");return *snapshot;
    }
};
RenderPartChange Change(const Part& p) {
    RenderPartChange edit;
    edit.ObjectID=p.ID();
    return edit;
}
void Apply(IScene& scene,const RenderChangeSet& set) {
    std::string error;
    if (!scene.ApplyRenderChanges(set,error)) throw std::runtime_error("apply: "+error);
}
RenderChangeTicket Prepare(IScene& scene,const RenderChangeSet& set) {
    RenderChangeTicket ticket;
    std::string error;
    if (!scene.PrepareRenderChanges(set,ticket,error)) throw std::runtime_error("prepare: "+error);
    Check(ticket.Request && ticket.Scene==scene.GetInstanceID(),"incorrect request owner");
    return ticket;
}

void IndependentInstances(IScene& scene,Resources& source) {
    std::vector<Part> parts;
    for (unsigned i=0;i<100;++i) {
        const auto& part=parts.emplace_back(scene);
        Check(!part.Renderer->GetAppearanceSnapshot(),"untouched renderer has an appearance");
    }
    Check(source.MeshReads.empty() && source.MaterialReads.empty(),"unused renderers loaded display resources");
    for (unsigned i=0;i<parts.size();++i) {
        auto& p=parts[i];
        const auto value=(i+1)*.009f;
        Check(p.Renderer->SetMorphWeight(A,value),"write base");
        Check(p.Renderer->SetMaterialValue(0,"BaseColor",Color{value,0,1,1}),"write color");
        if (i%5==0) Check(p.Renderer->SetMaterialValue(0,"BaseColorTexture",Ref(ColorMap)),"write texture");
        const auto revision=p.Snapshot().Revision;
        Check(p.Renderer->SetMaterialValue(0,"BaseColor",Color{value,0,1,1}) &&
              p.Renderer->SetMorphWeight(A,value) && p.Snapshot().Revision==revision,"identical input republished");
    }
    Check(source.MeshReads[Plain]==1 && source.MaterialReads[Lit]==1,"shared layout reloaded per instance");
    for (unsigned i=0;i<parts.size();++i) {
        auto& p=parts[i];
        const auto value=(i+1)*.009f;
        Near(p.Weight(),value,"per-instance weight");
        const auto& overrides=p.Snapshot().Materials;
        Check(overrides.size()==(i%5==0?2u:1u),"per-instance texture");
        Near(std::get<Color>(overrides.front().Value).R,value,"per-instance tint");
        Check(p.Renderer->ClearMaterialOverrides(0) && p.Renderer->ClearMorphWeights(MorphLayer::Base),"clear inputs");
        Near(p.Weight(),.35f,"restored default");
        Check(!p.Renderer->GetAppearanceSnapshot(),"redundant appearance after clear");
    }
    auto& p=parts[0];
    auto& renderer=*p.Renderer;
    auto h=p.Handle();
    float weight=-1;
    Check(!parts[1].Renderer->ReadMorphWeight(h,MorphSource::Base,weight),"foreign token");
    Check(renderer.SetAppearanceDefaults({{{A,.6f}},{{0,"Roughness",.42f}}}),"author defaults");
    Check(renderer.SetMorphWeight(A,1.2f) && renderer.SetMorphWeight(A,-.4f,MorphLayer::LiveDelta),"base + delta");
    Near(p.Weight(),.8f,"clamp only after all layers");
    const auto revision=p.Snapshot().Revision;
    const std::array duplicate={MorphWrite{h,.1f},MorphWrite{h,-1}};
    const std::array bad={MorphWrite{h,.1f},MorphWrite{p.Handle(B),std::numeric_limits<float>::quiet_NaN()}};
    Check(!renderer.ApplyMorphWeights(MorphLayer::Base,duplicate) && !renderer.ApplyMorphWeights(MorphLayer::Base,bad) &&
          p.Snapshot().Revision==revision,"bad morph batch partially committed");
    const std::array material={MaterialOverride{0,"Roughness",.2f},MaterialOverride{1,"BaseColor",Color{}}};
    Check(!renderer.ApplyMaterialOverrides(material) && p.Snapshot().Revision==revision,"bad material batch partially committed");
    Check(renderer.SetMaterialValue(0,"Roughness",.4f) && renderer.ClearMaterialOverrides(0,"Roughness"),"clear one");
    Near(std::get<float>(p.Snapshot().Materials[0].Value),.42f,"author material below transient");
    Check(renderer.ClearMorphWeights(MorphLayer::Base) && renderer.ClearMorphWeights(MorphLayer::LiveDelta),"restore author");
    Near(p.Weight(),.6f,"author weight below transient");
    source.Change(Plain);
    Check(!renderer.ReadMorphWeight(h,MorphSource::Base,weight) && renderer.GetAppearanceError().find("StaleHandle")!=std::string::npos,
          "reimport retained stale handle");
    Check(p.Handle()!=h,"reimport reused token");
    Near(p.Weight(),.6f,"stable IDs survived reimport");
    std::string error;
    bool wrongThreadAccepted=true;
    auto edit=Change(p);edit.Visible=false;
    std::thread worker([&]{
        wrongThreadAccepted=renderer.SetMorphWeight(A,.1f) || scene.ApplyRenderChanges({{edit},{}},error);
    });
    worker.join();
    Check(!wrongThreadAccepted && renderer.IsVisible(),"non-owner mutation");
    Near(p.Weight(),.6f,"worker write leaked");
}

void MaterialSlots(IScene& scene,Resources& source) {
    Part p(scene,TwoSlots,Cutout);
    auto& renderer=*p.Renderer;
    Check(renderer.SetMaterials({Ref(Cutout),Ref(Custom)}),"setup material slots");
    const std::array valid={
        MaterialOverride{0,"AlphaCutoff",.3f},MaterialOverride{0,"BaseColorTexture",Ref(ColorMap)},
        MaterialOverride{0,"NormalTexture",Ref(NormalMap)},MaterialOverride{1,"Tint",Color{.2f,.3f,.4f,1}},
        MaterialOverride{1,"Axis",Vector4{1,2,3,4}},MaterialOverride{1,"Count",std::uint32_t(3)}};
    if (!renderer.ApplyMaterialOverrides(valid)) throw std::runtime_error(renderer.GetAppearanceError());
    auto revision=p.Snapshot().Revision;
    const auto reads=source.TextureReads;
    Check(renderer.ApplyMaterialOverrides(valid) && p.Snapshot().Revision==revision && source.TextureReads==reads,"unchanged textures reloaded");
    Check(!renderer.SetMaterialValue(0,"NormalTexture",Ref(ColorMap)) &&
          !renderer.SetMaterialValue(0,"BaseColorTexture",Ref(CubeMap)) &&
          !renderer.SetMaterialValue(0,"AlphaCutoff",2.f) &&
          !renderer.SetMaterialValue(1,"Tint",Vector4{1,2,3,4}) &&
          !renderer.SetMaterialValue(1,"Axis",Color{}) &&
          !renderer.SetMaterialValue(1,"Count",3.f) &&
          !renderer.SetMaterialValue(1,"ObjectToClip",1.f) &&
          !renderer.SetMaterialValue(1,"Factor",std::numeric_limits<float>::infinity()) &&
          p.Snapshot().Revision==revision,"invalid property/slot/texture");
    Check(renderer.SetMaterials({Ref(Cutout),Ref(BadLayout)}) && p.Snapshot().Materials.size()==3,"slot-local replacement");
    Check(!renderer.SetMaterialValue(1,"Factor",1.f),"mismatched material and shader field type");
    Check(renderer.ClearMaterialOverrides(0) && !renderer.GetAppearanceSnapshot(),"material slots did not clear");
}

void ProviderChange(IGRuntime& runtime,IScene& scene,Resources& source) {
    Part p(scene);
    auto& renderer=*p.Renderer;
    Check(renderer.SetMaterialValue(0,"NormalTexture",Ref(NormalMap)),"linear normal texture");
    const auto reads=source.TextureReads[NormalMap];
    const auto revision=p.Snapshot().Revision;
    const auto old=p.Handle();
    runtime.SetResourceProvider(nullptr);
    source.WrongNormalSpace=true;
    runtime.SetResourceProvider(&source);
    float weight=0;
    Check(!renderer.ReadMorphWeight(old,MorphSource::Evaluated,weight),"morph handle outlived provider");
    Check(!renderer.SetMaterialValue(0,"NormalTexture",Ref(NormalMap)) &&
          source.TextureReads[NormalMap]==reads+1 && p.Snapshot().Revision==revision,
          "reused an obsolete texture binding after provider replacement at the same address");
    source.WrongNormalSpace=false;
    source.Change(NormalMap);
    Check(renderer.SetMaterialValue(0,"NormalTexture",Ref(NormalMap)) &&
          source.TextureReads[NormalMap]==reads+2,"texture failed to recover after reimport");
}

struct Monitor final : IRuntimeListener {
    std::map<std::uint64_t,std::vector<RenderChangeState>> Events;
    void OnSceneNodeEvent(const SceneNodeEvent&) override {}
    void OnRenderChangeEvent(const RenderChangeEvent& event) override {
        Events[event.Ticket.Request].push_back(event.State);
    }
    void Verify(RenderChangeTicket ticket,std::initializer_list<RenderChangeState> states) const {
        const auto found=Events.find(ticket.Request);
        Check(found!=Events.end() && std::equal(states.begin(),states.end(),found->second.begin(),found->second.end()),
              "unexpected notification count or state on request "+std::to_string(ticket.Request));
    }
};
void Atomicity(IGRuntime& runtime,IScene& scene,IScene& foreign,Resources& resources,Monitor& monitor) {
    std::string error;
    Part first(scene),second(scene),other(foreign);
    auto left=Change(first),right=Change(second);
    left.Mesh=Ref(Alternate);left.Visible=false;
    right.Base=std::vector<MorphWeight>{{A,.4f}};
    const auto verifyPrevious=[&] {
        Check(first.Mesh->GetMesh()==Ref(Plain) && first.Renderer->IsVisible(),"partial mesh or visibility commit");
        Near(second.Weight(),.35f,"partial morph commit");
    };
    for (auto invalid : {right,Change(other),left}) {
        if (invalid.ObjectID==right.ObjectID) invalid.Materials=std::vector<ResourceReference>{Ref(Absent)};
        if (invalid.ObjectID==other.ID()) invalid.Visible=true;
        Check(!scene.ApplyRenderChanges({{left,invalid},{}},error) && !error.empty(),"accepted inconsistent request");
        verifyPrevious();
    }
    using enum RenderChangeState;
    const auto reads=resources.MeshReads;
    auto cancel=Prepare(scene,{{left},{}});
    Check(reads==resources.MeshReads,"resource I/O during asynchronous submission");
    Check(!scene.CommitRenderChanges(cancel,error) && error.find("Pending")!=std::string::npos,"early commit");
    Check(!foreign.CancelRenderChanges(cancel) && scene.CancelRenderChanges(cancel) &&
          !scene.CommitRenderChanges(cancel,error) && !scene.CancelRenderChanges(cancel),"cancel/foreign ticket");
    verifyPrevious();
    auto stale=Prepare(scene,{{left,right},{}});
    resources.Change(Alternate);
    runtime.ProcessPendingEvents();
    monitor.Verify(cancel,{Pending,Cancelled});
    monitor.Verify(stale,{Pending,Failed});
    Check(!scene.CommitRenderChanges(stale,error),"resource changed while pending");
    verifyPrevious();
    auto late=Prepare(scene,{{left},{}});
    runtime.ProcessPendingEvents();
    resources.Change(Alternate);
    Check(!scene.CommitRenderChanges(late,error),"reimport between readiness and publication");
    runtime.ProcessPendingEvents();
    monitor.Verify(late,{Pending,Ready,Failed});
    verifyPrevious();
    auto broken=Change(first);broken.Mesh=Ref(Absent);
    auto failed=Prepare(scene,{{broken,right},{}});
    runtime.ProcessPendingEvents();
    monitor.Verify(failed,{Pending,Failed});
    verifyPrevious();
    auto leftTicket=Prepare(scene,{{left},{}});
    auto rightTicket=Prepare(scene,{{right},{}});
    left.Visible=true;right.Base->clear();
    Check(!foreign.CommitRenderChanges(leftTicket,error),"foreign scene accepted ticket");
    verifyPrevious();
    runtime.ProcessPendingEvents();
    Check(scene.CommitRenderChanges(rightTicket,error) && scene.CommitRenderChanges(leftTicket,error),"disjoint requests superseded");
    Check(first.Mesh->GetMesh()==Ref(Alternate) && !first.Renderer->IsVisible(),"copied request changed after preparation");
    Near(second.Weight(),.4f,"copied request data");
    auto destroy=Prepare(scene,{{left},{}});
    Check(scene.DestroyGameObject(first.Object),"destroy part");
    runtime.ProcessPendingEvents();
    Check(!scene.CommitRenderChanges(destroy,error),"destroyed target committed");
    monitor.Verify(destroy,{Pending,Failed});
    monitor.Verify(leftTicket,{Pending,Ready,Committed});
    monitor.Verify(rightTicket,{Pending,Ready,Committed});
    auto preserve=Change(second);preserve.Mesh=Ref(NoChannel);preserve.PreserveOverrides=true;
    Check(!scene.ApplyRenderChanges({{preserve},{}},error),"discarded required channel during replacement");
    Near(second.Weight(),.4f,"strict inheritance failure");
    preserve.Mesh=Ref(Alternate);
    const auto expired=second.Handle();
    Apply(scene,{{preserve},{}});
    Near(second.Weight(),.4f,"matching channel did not transfer");
    float value=0;
    Check(!second.Renderer->ReadMorphWeight(expired,MorphSource::Base,value),"old mesh token remained usable");
    preserve.Mesh=Ref(Plain);preserve.PreserveOverrides=false;
    Apply(scene,{{preserve},{}});
    Near(second.Weight(),.35f,"default replacement inherited inputs");
}

void SkeletonAssembly(IGRuntime& runtime,IScene& scene,Resources& resources,Monitor& monitor) {
    auto* root=scene.CreateGameObject("Assembly");
    auto* base=scene.CreateGameObject("Base",root);
    auto* link=scene.CreateGameObject("Link",base);
    auto* animator=root->AddComponent<IAnimatorComponent>();
    animator->SetSkeleton(Ref(Skeleton));
    animator->SetDefaultClip(Ref(Clip));
    Check(animator->SetNodeBindings({{"base",base->GetInstanceID()},{"base/link",link->GetInstanceID()}}),"node bindings");
    std::vector<Part> parts;
    std::vector<MorphBinding> routes;
    for (unsigned i=0;i<10;++i) {
        auto& part=parts.emplace_back(scene,Full);
        part.Skin=part.Object->AddComponent<ISkinnedMeshRendererComponent>();
        Check(part.Skin && part.Skin->SetAnimatorObjectID(root->GetInstanceID()),"skin binding");
        routes.push_back({"attachment",A,part.ID(),A});
    }
    if (!animator->SetMorphBindings(routes) || !animator->Play("",.37f)) throw std::runtime_error(animator->GetLastError());
    const auto clock=animator->GetPlaybackState();
    Near(clock.Time,.37f,"play start");
    RenderChangeSet old,next;
    for (std::size_t i=0;i<parts.size();++i) {
        auto edit=Change(parts[i]);
        edit.Mesh=Ref(Subset);
        old.Parts.push_back(edit);
        edit.Mesh=Ref(i==9?Renamed:(i%2?Reordered:Subset));
        if (i==9) edit.Remap=std::vector<BoneRemap>{{"another/link","base/link"},{"another","base"}};
        edit.LiveDelta=std::vector<MorphWeight>{{A,.05f}};
        edit.Overrides=std::vector<MaterialOverride>{{0,"Roughness",.75f}};
        next.Parts.push_back(edit);
    }
    JointAdjustment offset;
    Check(animator->ResolveBoneHandle("base/link",offset.Bone),"joint handle");
    offset.PositionOffset.Y=.2f;
    auto& edit=next.Animators.emplace_back();
    edit.ObjectID=root->GetInstanceID();
    edit.Joints=std::vector<JointAdjustment>{offset};
    const auto before=parts.front().Handle();
    auto slow=Prepare(scene,old);
    auto fast=Prepare(scene,next);
    runtime.ProcessPendingEvents();
    Check(parts.front().Handle()==before && parts.back().Mesh->GetMesh()==Ref(Full),"preparation mutated live handles or mesh");
    std::string error;
    if (!scene.CommitRenderChanges(fast,error)) throw std::runtime_error("newer switch: "+error);
    Check(!scene.CommitRenderChanges(slow,error) && !scene.CancelRenderChanges(fast),"late or already committed request accepted");
    runtime.ProcessPendingEvents();
    using enum RenderChangeState;
    monitor.Verify(slow,{Pending,Superseded});
    monitor.Verify(fast,{Pending,Ready,Committed});
    const auto verify=[&] {
        Near(animator->GetPlaybackState().Time,clock.Time,"clock interrupted");
        Check(animator->GetJointAdjustments().size()==1,"lost joint adjustment");
        for (std::size_t i=0;i<parts.size();++i) {
            const auto& p=parts[i];
            Check(p.Mesh->GetMesh()==*next.Parts[i].Mesh,"incorrect mesh after assembly");
            Near(p.Weight(),.42f,"morph was not reevaluated on swap frame");
            Near(std::get<float>(p.Snapshot().Materials.front().Value),.75f,"appearance reset");
            MeshRenderData mesh;
            std::vector<Mat4> palette;
            Check(resources.LoadMesh(p.Mesh->GetMesh(),mesh,error),"load palette layout");
            if (!p.Skin->GetSkinMatrices(mesh.Bones,palette,error)) throw std::runtime_error("palette: "+error);
            Check(palette.size()==mesh.Bones.size(),"palette length");
            Near(palette[0](0,3),2.f,"palette path order");
            Near(palette[0](1,3),.2f,"adjustment not applied to palette");
            if (palette.size()>1) Near(palette[1](0,3),0,"unexpected root motion");
        }
    };
    verify();
    for (const auto broken : {Missing,BadBind,Absent,NoChannel}) {
        auto invalid=old;
        invalid.Parts.back().Mesh=Ref(broken);
        Check(!scene.ApplyRenderChanges(invalid,error) && !error.empty(),"accepted invalid skin/replacement");
        verify();
    }
    auto invalid=next;
    invalid.Animators[0].Joints->front().LengthMultiplier=-1;
    Check(!scene.ApplyRenderChanges(invalid,error),"invalid joint partially committed");
    verify();
    const std::array overridePose={Mat4{},Mat4{}};
    Check(parts.back().Skin->SetSkinPose(overridePose) && parts.back().Skin->SetSkinPose({}),"pose override/reset");
    verify();
}
}

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    Resources resources;
    Monitor monitor;
    std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
    if (!runtime) return 3;
    try {
        runtime->SetResourceProvider(&resources);
        auto* scene=runtime->CreateScene("Assembly");
        auto* foreign=runtime->CreateScene("Other");
        Check(scene && foreign,"create scenes");
        IndependentInstances(*scene,resources);
        MaterialSlots(*scene,resources);
        Check(runtime->RegisterListener(&monitor),"register render-change listener");
        Atomicity(*runtime,*scene,*foreign,resources,monitor);
        SkeletonAssembly(*runtime,*scene,resources,monitor);
        Part optional(*scene);
        const auto ticket=Prepare(*scene,{{Change(optional)},{}});
        runtime->UnregisterListener(&monitor);
        runtime->ProcessPendingEvents();
        Check(scene->CancelRenderChanges(ticket),"cancel after ready");
        runtime->ProcessPendingEvents();
        Check(!monitor.Events.contains(ticket.Request),"unregistered listener received queued event");
        ProviderChange(*runtime,*scene,resources);
        runtime->SetResourceProvider(nullptr);
        std::cout<<"Appearance, 100 shared instances, 10-part assembly and transactional replacement passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
