#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "RuntimeRenderChanges.h"
#include "RuntimeSurfaceBinding.h"
#include "RuntimeMorphDriver.h"
#include "Renderer/RuntimeShaderVertexInput.h"
#include "GeneratedMorphFixture.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

using namespace GRuntime;

namespace {
constexpr char Guid[]="2759fbc7b2e643e5a35b0517b1da3bbd";
void Check(bool ok,const std::string& message) {if(!ok)throw std::runtime_error(message);}
using Image=std::vector<std::uint8_t>;

void CheckLayouts() {
    using namespace GRHI;
    for(unsigned bits=0;bits<32;++bits) {
        MeshRenderData mesh;
        mesh.VertexStride=96;
        if(bits&1)mesh.ColorOffset=24;
        if(bits&2)mesh.UVOffset=40;
        ShaderVertexLayout layout(mesh);
        if(bits&4) {layout.Bones=48;layout.Weights=64;}
        if(bits&8)layout.Tangent=80;
        layout.Morph=(bits&16)!=0;
        ShaderVertexInput input;
        GraphicsPipelineDesc desc;
        input.Describe(layout,desc);
        Check(desc.VertexBindingCount<=4&&desc.VertexAttributeCount==4u+3u*bool(bits&4)+bool(bits&8),"Bad attribute count");
        unsigned used=0;
        for(unsigned i=0;i<desc.VertexAttributeCount;++i) {
            const auto& a=desc.VertexAttributes[i];
            Check(a.Binding<desc.VertexBindingCount&&desc.VertexBindings[a.Binding].Binding==a.Binding,"Binding gap");
            used|=1u<<a.Binding;
            if(a.Location==0||a.Location==1||a.Location==7) {
                Check(a.Binding==layout.GeometrySlot(),"P/N/T streams differ");
                if(layout.Morph)Check(desc.VertexBindings[a.Binding].Stride==48&&
                    a.Offset==(a.Location==7?32:a.Location*16),"Computed P/N/T layout mismatch");
            }
            if(a.Location==4||a.Location==5)Check(a.Binding==0,"Skin weights no longer use base vertices");
            if(a.Location==6)Check(a.Binding==layout.InstanceSlot()&&
                desc.VertexBindings[a.Binding].Rate==VertexInputRate::Instance,"Incorrect palette index stream");
        }
        Check(used+1==(1u<<desc.VertexBindingCount),"Unused vertex binding");
    }
    using namespace EmbeddedShaders;
    Check(TestSkinStorageBuffers==2&&TestVertexStorageBuffers==0&&TestColorStorageBuffers==0&&
        TestSkinUniforms==1&&TestVertexUniforms==1,"Unexpected shader reflection");
}

template<class T> void Append(Image& bytes,const T& value) {
    const auto* ptr=reinterpret_cast<const std::uint8_t*>(&value);
    bytes.insert(bytes.end(),ptr,ptr+sizeof(T));
}

struct Provider final : IRuntimeResourceProvider {
    std::uint64_t Revision=1;
    std::uint64_t GetRevision() const override {return Revision;}
    static bool Seam(MeshRenderData& m,bool skin,bool reference) {
        m={};m.VertexCount=6;m.VertexStride=skin?64:32;m.UVOffset=24;
        if(skin) {
            m.Bones={{"/bone",{}}};
            m.BoneIndicesOffset=32;m.BoneWeightsOffset=48;
        }
        MorphTarget target{1};
        for(unsigned i=0;i<6;++i) {
            const float shift=i<3?-.625f:.625f;
            const Vector2 uv{i%3==2?.5f:float(i%3),i%3==2?1.f:0.f};
            Append(m.Bytes,Vector3{(uv.X-.5f)*.5f+(reference?shift:0.f),(uv.Y-.5f)*.5f,0});
            Append(m.Bytes,Vector3{0,0,1});
            Append(m.Bytes,uv);
            if(skin) {Append(m.Bytes,std::array<unsigned,4>{});Append(m.Bytes,Vector4{1,0,0,0});}
            target.Deltas.push_back({i,{shift,0,0},{},{}});
        }
        if(!reference)m.MorphChannels.push_back({11,"Opposite",0,1,0,{target}});
        m.IndexOffset=m.Bytes.size();m.IndexCount=6;
        Append(m.Bytes,std::array<unsigned,6>{0,1,2,3,4,5});
        m.Sections={{0,3,0},{3,3,1}};
        m.LocalBounds={{0,0,0},{reference?.875f:.25f,.25f,0}};
        return true;
    }
    bool LoadMesh(const ResourceReference& ref,MeshRenderData& m,std::string&) override {
        if(ref.LocalID>=9&&ref.LocalID<=12)return Seam(m,ref.LocalID<11,ref.LocalID%2==0);
        const bool skinned=ref.LocalID==3||ref.LocalID==4||ref.LocalID==6||ref.LocalID==15||ref.LocalID==17;
        const bool reference=ref.LocalID==2||ref.LocalID==4;
        const bool translated=reference||ref.LocalID==16||ref.LocalID==17;
        const bool morph=ref.LocalID==1||ref.LocalID==3||ref.LocalID==7;
        const bool ground=ref.LocalID==8;
        m={};m.VertexCount=4;m.VertexStride=skinned?80:48;m.TangentOffset=24;m.UVOffset=40;
        if(skinned) {
            m.Bones={{"/bone",{}}};
            m.BoneIndicesOffset=48;m.BoneWeightsOffset=64;
        }
        MorphChannel channel{11,"Slide",-1,1,ref.LocalID==7?.75f:0.f,{}};
        for(float w:{-1.f,.5f,1.f}) {
            MorphTarget target{w};
            for(unsigned i=0;i<4;++i)target.Deltas.push_back({i,{w,0,0},{w,0,0},{0,w,0}});
            channel.Targets.push_back(std::move(target));
        }
        if(ref.LocalID==14||ref.LocalID==15) {
            MorphChannel extrapolated{11,"Signed",0,2,0,{{.5f,{}},{1,{}}},MorphEvaluationMode::LinearExtrapolation};
            for(unsigned i=0;i<4;++i)extrapolated.Targets[0].Deltas.push_back({i,{.5f,0,0},{},{}});
            m.MorphChannels.push_back(std::move(extrapolated));
        }
        if(ref.LocalID==13)m.MorphChannels.push_back({11,"Unchanged",0,1,1,{{1,{{0,{},{},{}}}}}});
        if(morph) {
            m.MorphChannels.push_back(std::move(channel));
            m.MorphChannels.push_back({12,"Corner",0,1,0,{{1,{{3,{0,.5f,0},{},{}}}}}});
        }
        for(unsigned i=0;i<4;++i) {
            const float x=(i&1)?.25f:-.25f,y=(i&2)?.25f:-.25f;
            Append(m.Bytes,ground?Vector3{12*x,0,12*y}:Vector3{x+(translated?.75f:0),y,0});
            Append(m.Bytes,reference?Vector3{.6f,0,.8f}:ground?Vector3{0,1,0}:Vector3{0,0,1});
            const float length=std::sqrt(.64f+.75f*.75f);
            Append(m.Bytes,reference?Vector4{.64f/length,.75f/length,-.48f/length,-1}:Vector4{1,0,0,-1});
            Append(m.Bytes,Vector2{float(i&1),float(i>>1)});
            if(skinned) {Append(m.Bytes,std::array<unsigned,4>{});Append(m.Bytes,Vector4{1,0,0,0});}
        }
        m.IndexOffset=m.Bytes.size();m.IndexCount=6;
        Append(m.Bytes,std::array<unsigned,6>{0,1,2,1,3,2});
        m.Sections={{0,6,0}};
        m.LocalBounds={{translated?.75f:0,0,0},ground?Vector3{3,0,3}:Vector3{.25f,.25f,0}};
        return true;
    }
    bool LoadTexture(const ResourceReference& ref,TextureRenderData& t,std::string&) override {
        t={};t.Width=t.Height=1;t.Pixels={0,255,255,std::uint8_t(ref.LocalID==402?0:255)};return true;
    }
    bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& m,std::string&) override {
        m={};m.DoubleSided=true;m.EnableGPUInstancing=true;
        if(ref.LocalID==101)m.Shader={Guid,201};
        if(ref.LocalID==104) {m.ShadingModel=MaterialShadingModel::Lit;m.BaseColorTexture={Guid,401};m.AlphaClip=true;}
        if(ref.LocalID==105)m.Shader={Guid,202};
        if(ref.LocalID==106)m.Shader={Guid,203};
        if(ref.LocalID==102||ref.LocalID==103) {
            m.ShadingModel=MaterialShadingModel::Lit;
            m.PlanarReflection=ref.LocalID==102;
        }
        return true;
    }
    bool LoadSkeleton(const ResourceReference&,SkeletonData& data,std::string&) override {
        data={};data.Nodes={{"/bone","Bone",-1,{}}};return true;
    }
    bool LoadAnimationClip(const ResourceReference&,AnimationClipData& data,std::string&) override {
        data={};data.Duration=1;data.SampleRate=1;data.Tracks={"/bone"};
        AnimationFrame a,b;a.Poses.resize(1);b.Poses.resize(1);b.Time=1;
        b.Poses.front().Position.Y=.15f;
        data.Frames={a,b};return true;
    }
    bool LoadShader(const ResourceReference& ref,ShaderRenderData& data,std::string&) override {
        data={};data.Name="Morph test";
        ShaderPassData color,depth;
        color.Cull=ShaderCullMode::Off;
        auto& draw=color.Vertex.Uniforms.emplace_back();
        draw.Source=ShaderUniformSource::Draw;draw.Size=256;
        color.Vertex.UsesTangent=true;
        color.SkinnedVertex=color.Vertex; color.SkinnedVertex.StorageBufferCount=2;
#define TEST_CODE(Program,Name,Format,Platform) Program.Codes.push_back({ShaderProgramFormat::Format,ShaderProgramPlatform::Platform, \
    EmbeddedShaders::Name##Format##Entry,{EmbeddedShaders::Name##Format,EmbeddedShaders::Name##Format+sizeof(EmbeddedShaders::Name##Format)}})
#define PROGRAM(Program,Name) TEST_CODE(Program,Name,SPIRV,Vulkan); TEST_CODE(Program,Name,MSL,Apple); TEST_CODE(Program,Name,DXIL,Direct3D12)
        if(ref.LocalID==203) {
            PROGRAM(color.Vertex,PrecisionVertex);
            PROGRAM(color.SkinnedVertex,PrecisionSkin);
        } else {
            PROGRAM(color.Vertex,TestVertex);
            PROGRAM(color.SkinnedVertex,TestSkin);
        }
        depth=color;depth.Name=depth.LightMode="DepthOnly";
        PROGRAM(color.Fragment,TestColor);
        PROGRAM(depth.Fragment,TestDepth);
#undef PROGRAM
#undef TEST_CODE
        if(ref.LocalID==202) {
            color.Blend=ShaderBlendMode::Alpha; color.DepthWrite=false;
            data.Passes={color};
        } else data.Passes={color,depth};
        return true;
    }
};

struct Part {
    IGameObject* Node;
    IMeshRendererComponent* Renderer;
    ISkinnedMeshRendererComponent* Skin;
    void Weight(float w) const {
        if(!Renderer->SetMorphWeight(11,w))throw std::runtime_error("Set weight: "+Renderer->GetAppearanceError());
    }
    void Pose(float x) const {
        Mat4 bone;
        bone(0,0)=.75f;bone(1,1)=1.25f;bone(0,3)=x;
        Check(Skin->SetSkinPose({&bone,1}),"Cannot write skin pose");
    }
};
Part Add(IScene& scene,unsigned mesh,unsigned material,Vector3 p={}) {
    auto* node=scene.CreateGameObject("Shape");
    node->GetTransform()->SetLocalPosition(p);
    node->AddComponent<IMeshComponent>()->SetMesh({Guid,mesh});
    auto* renderer=node->AddComponent<IMeshRendererComponent>();
    Check(renderer->SetMaterials({{Guid,material}}),"Cannot bind material");
    Part result{node,renderer,nullptr};
    if(mesh==3||mesh==4||mesh==6||mesh==9||mesh==10||mesh==15||mesh==17) {
        result.Skin=node->AddComponent<ISkinnedMeshRendererComponent>();
        result.Pose(.125f);
    }
    return result;
}
RenderView View(IScene* scene,float height=4) {
    RenderView v;v.Scene=scene;v.DrawGrid=false;v.ClearColor={0,0,0,1};
    v.Camera.Projection.Projection=CameraProjection::Orthographic;
    v.Camera.Projection.OrthographicHeight=height;
    v.Camera.Projection.NearPlane=.1f;v.Camera.Projection.FarPlane=30;
    v.Camera.Position={0,0,5};
    Check(TryMakeLookAt(v.Camera.Position,{0,0,0},{0,1,0},v.Camera.View),"Invalid camera");
    return v;
}
void Draw(IRuntimeViewport& viewport,const RenderView& view) {
    if(!viewport.Render(view))throw std::runtime_error(viewport.GetLastError());
    if(!viewport.GetLastError().empty())throw std::runtime_error(viewport.GetLastError());
}
Image Read(IRuntimeViewport& viewport,const RenderView& view) {
    Draw(viewport,view);
    std::string error;
    Image out;
    Check(viewport.ReadPixels(out,error)&&!out.empty(),error);
    return out;
}
void Same(const Image& a,const Image& b) {
    Check(a.size()==b.size()&&!a.empty(),"Frame dimensions changed");
    unsigned lit=0;
    for(std::size_t i=0;i<a.size();++i) {
        if(i%4!=3&&a[i])++lit;
        if(std::abs(int(a[i])-int(b[i]))>1)throw std::runtime_error("GPU reference differs at byte "+std::to_string(i)+
            " actual "+std::to_string(a[i])+" expected "+std::to_string(b[i]));
    }
    Check(lit>32,"Reference test compared two empty frames");
}
void Queries(IRuntimeViewport& viewport,IScene* scene,const Part& part,double x,double missX=0) {
    WorldBounds box;
    const auto id=part.Node->GetInstanceID();
    Check(viewport.GetWorldBounds(scene,id,box)&&std::abs(box.Center.X-x)<1e-5,"Wrong bounds after morph + skin");
    SceneRaycastHit hit;
    Check(viewport.Raycast(scene,{{x,0,3},{0,0,-1}},hit)&&hit.ObjectID==id,"Missing morphed triangle");
    Check(std::abs(hit.Position.X-x)<1.e-5&&std::abs(hit.Position.Y)<1.e-5&&std::abs(hit.Position.Z)<1.e-5&&
          std::abs(hit.Distance-3)<1.e-5,"Wrong morphed hit position");
    Check(!viewport.Raycast(scene,{{missX,0,3},{0,0,-1}},hit),"Ray still hits obsolete geometry");
    DebugDrawList edges;
    Check(viewport.AppendSelectionOutline(scene,id,edges)&&edges.Lines.size()==5,"Missing indexed outline");
    for(const auto& edge:edges.Lines)
        Check(std::abs(edge.From.X-x)<=.25001&&std::abs(edge.To.X-x)<=.25001,"Outline still in bind pose");
}

SurfaceBinding Bind(Provider& provider,const Part& source,const Part& target) {
    MeshRenderData a,b;
    SurfaceBinding binding{source.Node->GetInstanceID()};
    std::string error;
    Check(provider.LoadMesh(source.Node->GetComponent<IMeshComponent>()->GetMesh(),a,error)&&
          provider.LoadMesh(target.Node->GetComponent<IMeshComponent>()->GetMesh(),b,error),"Cannot capture surface fixture");
    if(!BuildSurfaceBinding(a,b,{},binding.Data,error)||!target.Renderer->SetSurfaceBinding(&binding,error))
        throw std::runtime_error("Bind surface: "+error);
    return binding;
}

void VerifyExtrapolation(IGRuntime& runtime,IRuntimeViewport& viewport) {
    for(const bool skin:{false,true}) {
        auto view=View(runtime.CreateScene("Signed end segment"),2);
        const auto object=Add(*view.Scene,skin?15:14,100,{1.5f,0,0});
        if(skin)object.Pose(0);
        Draw(viewport,view);
        const auto& stats=viewport.GetStatistics();
        Check(!stats.VisibleObjects,"Signed fixture starts inside the frustum");
        // At weight 2 the endpoint coefficients are -2, +3. The second
        // target has no delta, so multiplying a positive lower endpoint
        // without reversing the interval would incorrectly cull this mesh.
        object.Weight(2);
        auto actual=Read(viewport,view);
        Check(stats.VisibleObjects==1&&stats.MorphDispatches==1&&!stats.SurfaceDispatches,"Signed bounds rejected visible geometry");
        Queries(viewport,view.Scene,object,skin?.75:.5);
        auto baked=View(runtime.CreateScene("Extrapolation reference"),2);
        const auto reference=Add(*baked.Scene,skin?6:5,100,{skin?.75f:.5f,0,0});
        if(skin)reference.Pose(0);
        Same(actual,Read(viewport,baked));
        view.ClusterDebug=baked.ClusterDebug=ClusterDebugView::SceneDepth;
        Same(Read(viewport,view),Read(viewport,baked));
    }
}

void VerifySurface(IGRuntime& runtime,IRuntimeViewport& viewport,Provider& provider) {
    std::string error;
    std::unique_ptr<IRuntimeViewport> second(runtime.CreateOffscreenRenderer(128,128,&provider,error));
    Check(bool(second),error);
    for(const bool skin:{false,true}) {
        auto view=View(runtime.CreateScene("Hidden bind-space source"));
        const auto source=Add(*view.Scene,3,100,{20,0,0});
        const auto target=Add(*view.Scene,skin?6:5,101);
        source.Renderer->SetVisible(false);
        source.Pose(7);source.Weight(.75f);
        const auto binding=Bind(provider,source,target);
        auto actual=Read(viewport,view);
        const auto& stats=viewport.GetStatistics();
        Check(stats.DrawCalls==1&&stats.SurfaceDispatches==1&&stats.SurfaceVertices==4&&
            stats.SurfaceBindingUploadBytes&&stats.SurfaceOutputBytes==192,"Missing hidden source output");
        Queries(viewport,view.Scene,target,skin?.6875:.75);
        Same(Read(*second,view),actual);
        Check(!second->GetStatistics().SurfaceDispatches&&!second->GetStatistics().SurfaceBindingUploadBytes,
            "Other viewport uploaded a shared surface");
        source.Pose(-7);
        Same(Read(viewport,view),actual);
        Check(!stats.SurfaceDispatches&&stats.SurfaceCacheHits&&!stats.SurfaceBindingUploadBytes,
            "Source palette recomputed a pre-skin shape");
        auto reference=View(runtime.CreateScene("Wrapped reference"));
        Add(*reference.Scene,skin?17:16,101);
        Same(actual,Read(viewport,reference));
        for(const auto mode:{ClusterDebugView::SceneDepth,ClusterDebugView::Overdraw}) {
            view.ClusterDebug=reference.ClusterDebug=mode;
            Same(Read(viewport,view),Read(viewport,reference));
        }
        view.ClusterDebug=ClusterDebugView::None;
        Same(Read(viewport,view),actual);
        source.Weight(-.75f);
        const auto changed=Read(viewport,view);
        Check(changed!=actual&&stats.SurfaceDispatches==1&&!stats.SurfaceBindingUploadBytes,
            "Source weight changed without refreshing the result, or reused the wrong binding");
        Queries(viewport,view.Scene,target,skin?-.4375:-.75);
        Same(Read(*second,view),changed);
        Check(!second->GetStatistics().SurfaceDispatches,"Independent journal consumed twice");
        auto bad=std::make_shared<SurfaceBindingData>(*binding.Data);
        ++bad->SourceSignature;
        const SurfaceBinding invalid{binding.SourceObjectID,bad};
        Check(!target.Renderer->SetSurfaceBinding(&invalid,error)&&!error.empty(),"Accepted mismatched surface");
        Same(Read(viewport,view),changed);
        if(skin) {
            target.Pose(.25f);
            Check(Read(viewport,view)!=changed&&!stats.SurfaceDispatches,"Follower skin rebuilt geometry or stayed frozen");
            Queries(viewport,view.Scene,target,-.3125);
        }
        ++provider.Revision;
        Draw(viewport,view);
        Check(stats.SurfaceDispatches==1&&stats.SurfaceBindingUploadBytes,"Stale surface survived mesh reload");
        Check(target.Renderer->SetSurfaceBinding(nullptr,error),"Cannot clear surface binding");
        Draw(viewport,view);
        Check(!stats.SurfaceDispatches&&!stats.SurfaceOutputBytes,"Detached geometry remained active");
    }

    auto view=View(runtime.CreateScene("Both local shapes"));
    const auto source=Add(*view.Scene,1,100);
    source.Renderer->SetVisible(false);
    source.Weight(.5f);
    const auto target=Add(*view.Scene,3,100);
    target.Weight(.25f);
    Bind(provider,source,target);
    Draw(viewport,view);
    const auto& stats=viewport.GetStatistics();
    Check(stats.SurfaceDispatches==1&&stats.MorphDispatches==2,"Missing source or own morph");
    Queries(viewport,view.Scene,target,.6875);
    target.Weight(-.25f);
    Draw(viewport,view);
    Check(stats.SurfaceDispatches==1&&stats.MorphDispatches==1&&!stats.SurfaceBindingUploadBytes,"Own edit uploaded the map");
    Queries(viewport,view.Scene,target,.3125);
    // A resting source needs only the cached anchor and rest frame. The
    // follower keeps its own negative morph and still receives skinning once.
    // Before the change X spans [.125,.5], afterwards [-.25,.125].
    constexpr double previousOnly=.21875;
    SceneRaycastHit previousHit;
    Check(viewport.Raycast(view.Scene,{{previousOnly,0,3},{0,0,-1}},previousHit)&&
          previousHit.ObjectID==target.Node->GetInstanceID(),"Missing prior surface at the control ray");
    source.Weight(0);
    const auto resting=Read(viewport,view);
    Check(stats.SurfaceDispatches==1&&!stats.MorphDispatches&&!stats.SurfaceBindingUploadBytes,"Rest source rebuilt its inputs");
    Queries(viewport,view.Scene,target,-.0625,previousOnly);
    auto unbound=View(runtime.CreateScene("Rest anchor reference"));
    Add(*unbound.Scene,3,100).Weight(-.25f);
    Same(resting,Read(*second,unbound));
    source.Weight(.5f);
    Draw(viewport,view);
    Check(stats.SurfaceDispatches==1&&!stats.SurfaceBindingUploadBytes,"Reactivated source lost its mapping");
    Queries(viewport,view.Scene,target,.3125);
    // A hidden source preview has the same topology, but new target deltas.
    auto preview=std::make_shared<MeshRenderData>();
    Check(provider.LoadMesh({Guid,1},*preview,error),"Cannot create preview mesh");
    for(auto& knot:preview->MorphChannels[0].Targets)
        for(auto& delta:knot.Deltas)delta.Position.X*=2;
    const RenderMeshPreview edit{source.Node->GetInstanceID(),1,preview};
    view.MeshPreviews={&edit,1};
    Draw(viewport,view);
    Check(stats.SurfaceDispatches==1,"Hidden source preview did not update follower");
    Queries(viewport,view.Scene,target,.6875);
    view.MeshPreviews={};
    Draw(viewport,view);
    Queries(viewport,view.Scene,target,.3125);

    MorphDriverSet drivers;
    drivers.Parameters={{1,0}};
    drivers.Drivers={{11,{MorphDriverSource::Parameter,1},{}}};
    if(!source.Renderer->SetMorphDrivers(&drivers,error)||
       !source.Renderer->SetMorphDriverParameter(1,.125f)||
       !source.Renderer->EvaluateMorphDrivers(error))throw std::runtime_error(error);
    Draw(viewport,view);
    Check(stats.SurfaceDispatches==1,"Hidden parameter driver did not refresh geometry");
    Queries(viewport,view.Scene,target,.40625);
    Check(source.Renderer->EvaluateMorphDrivers(error),"Repeated driver sample failed");
    Draw(viewport,view);
    Check(!stats.SurfaceDispatches&&!stats.MorphDispatches,"Stable driver recomputed the surface");
}

void VerifyGeometry(IGRuntime& runtime,IRuntimeViewport& viewport) {
    for(const bool skin:{false,true})for(unsigned material:{100u,101u,105u}) {
        std::cout<<"Geometry skin="<<skin<<" material="<<material<<std::endl;
        auto view=View(runtime.CreateScene("Sparse deltas"));
        const auto part=Add(*view.Scene,skin?3:1,material);
        const auto base=Read(viewport,view);
        const auto& stats=viewport.GetStatistics();
        Check(stats.MorphDispatches==0&&!stats.MorphOutputBytes&&!stats.MorphSourceUploadBytes,"Rest pose allocated GPU shape");
        part.Weight(.75f);
        const auto changed=Read(viewport,view);
        Check(changed!=base&&stats.MorphDispatches==1&&stats.MorphVertices==4&&stats.MorphOutputBytes==192&&
            stats.MorphWeightUploadBytes==16&&stats.DepthPrepassDrawCalls==(material==105?0u:1u),"Wrong dispatch or prepass count");
        Queries(viewport,view.Scene,part,skin?.6875:.75);
        Same(Read(viewport,view),changed);
        Check(!stats.MorphDispatches&&!stats.MorphWeightUploadBytes&&stats.MorphCacheHits==1,"Stationary shape did not remain resident");
        auto reference=View(runtime.CreateScene("Baked CPU reference"));
        Add(*reference.Scene,skin?4:2,material);
        for(auto mode:{ClusterDebugView::None,ClusterDebugView::SceneDepth,ClusterDebugView::Overdraw}) {
            if(material==105&&mode==ClusterDebugView::SceneDepth)continue;
            std::cout<<"Reference mode="<<unsigned(mode)<<std::endl;
            view.ClusterDebug=reference.ClusterDebug=mode;
            const auto computed=Read(viewport,view);
            Same(computed,Read(viewport,reference));
        }
        view.ClusterDebug=ClusterDebugView::None;
        part.Weight(-.75f);
        Queries(viewport,view.Scene,part,skin?-.4375:-.75);
        Draw(viewport,view);
        if(skin) {
            part.Pose(.25f);
            Draw(viewport,view);
            Check(!stats.MorphDispatches&&!stats.MorphWeightUploadBytes,"Changing a bone recomputed local geometry");
            Queries(viewport,view.Scene,part,-.3125);
        }
        Check(part.Renderer->SetMorphWeight(12,1),"Cannot set sparse corner");
        WorldBounds bounds;
        Check(viewport.GetWorldBounds(view.Scene,part.Node->GetInstanceID(),bounds)&&bounds.Max().Y>.7,
            "Sparse corner missing from bounds");
        Draw(viewport,view);
        Check(stats.MorphActiveChannels==2&&stats.MorphDispatches==1,"Second channel ignored");
    }
    for(const bool skin:{false,true}) {
        auto view=View(runtime.CreateScene("Precision before skinning"));
        const auto probe=Add(*view.Scene,skin?3:1,106);
        for(const bool valid:{false,true}) {
            // 0.25 mm of error is below a pixel here, but above the contract.
            probe.Weight(valid?.75f:.75025f);
            const auto pixels=Read(viewport,view);
            unsigned area=0;
            for(std::size_t i=0;i<pixels.size();i+=4) {
                if(!pixels[i]&&!pixels[i+1]&&!pixels[i+2])continue;
                Check(!pixels[i+(valid?0:1)]&&pixels[i+(valid?1:0)],"P/N/T precision or negative control failed");
                ++area;
            }
            Check(area>100,"Precision probe drew no interior");
        }
    }
    {
        auto rest=View(runtime.CreateScene("Explicit zero deltas at nonzero weight"));
        Add(*rest.Scene,13,100);
        Draw(viewport,rest);
        const auto& stats=viewport.GetStatistics();
        Check(stats.DrawCalls==1&&!stats.MorphDispatches&&!stats.MorphOutputBytes&&!stats.MorphSourceUploadBytes,
            "No-op target forced geometry allocation");
    }
    auto view=View(runtime.CreateScene("Rest geometry outside frustum"),2);
    const auto part=Add(*view.Scene,7,100,{-1.4f,0,0});
    Draw(viewport,view);
    Check(viewport.GetStatistics().VisibleObjects==1&&viewport.GetStatistics().MorphDispatches==1,"Default morph was culled");
    part.Weight(0);
    Draw(viewport,view);
    Check(!viewport.GetStatistics().VisibleObjects&&!viewport.GetStatistics().MorphDispatches,"Zero override did not restore rest geometry");
}

void VerifySeam(IGRuntime& runtime,IRuntimeViewport& viewport) {
    {
        auto view=View(runtime.CreateScene("Explicit geometry detail changes"));
        auto part=Add(*view.Scene,1,100);
        part.Weight(.75f);
        const auto initial=Read(viewport,view);
        const auto change=[&](unsigned mesh) {
            RenderPartChange edit;
            edit.ObjectID=part.Node->GetInstanceID();edit.Mesh=ResourceReference{Guid,mesh};
            edit.Base=std::vector<MorphWeight>{{11,.75f}};
            edit.Materials=std::vector<ResourceReference>(mesh==11?2:1,{Guid,100});
            std::string error;
            if(!view.Scene->ApplyRenderChanges({{edit},{}},error))throw std::runtime_error("Mesh detail change: "+error);
        };
        change(11);
        const auto& stats=viewport.GetStatistics();
        Check(Read(viewport,view)!=initial&&stats.MorphVertices==6,"Detail mesh kept the old stream");
        SceneRaycastHit hit;
        Check(viewport.Raycast(view.Scene,{{-.46875,0,3},{0,0,-1}},hit)&&hit.ObjectID==part.Node->GetInstanceID(),
            "Detail change retained old query positions");
        change(1);
        Same(initial,Read(viewport,view));
        Queries(viewport,view.Scene,part,.75);
    }
    for(bool skin:{false,true}) {
        auto view=View(runtime.CreateScene("Coincident corners"));
        auto reference=View(runtime.CreateScene("Separate corners"));
        auto a=Add(*view.Scene,skin?9:11,100);
        auto b=Add(*reference.Scene,skin?10:12,100);
        a.Weight(1);
        for(auto p:{a,b}) {
            Check(p.Renderer->SetMaterials({{Guid,100},{Guid,100}}),"Cannot bind two slots");
            Check(p.Renderer->SetMaterialValue(1,"BaseColor",Color{.1f,1,.1f,1}),"Cannot tint second slot");
        }
        for(auto mode:{ClusterDebugView::None,ClusterDebugView::SceneDepth}) {
            view.ClusterDebug=reference.ClusterDebug=mode;
            const auto computed=Read(viewport,view);
            const auto& stats=viewport.GetStatistics();
            Check(stats.MorphUniqueShapes==1&&stats.DrawCalls==2&&stats.DepthPrepassDrawCalls==2,
                "Seam merged separate sections or recomputed shared shape");
            Same(computed,Read(viewport,reference));
        }
    }
}

void VerifyBatching(IGRuntime& runtime,IRuntimeViewport& viewport,Provider& provider) {
    auto view=View(runtime.CreateScene("Color groups"),4);
    const auto a=Add(*view.Scene,3,100,{-1,0,0});
    const auto b=Add(*view.Scene,3,100,{.25f,0,0});
    a.Weight(.25f);b.Weight(.25f);
    Check(a.Renderer->SetMaterialValue(0,"BaseColor",Color{1,.2f,.4f,1})&&
        b.Renderer->SetMaterialValue(0,"BaseColor",Color{.2f,1,.2f,1}),"Cannot apply per-slot colors");
    const auto tinted=Read(viewport,view);
    const auto& stats=viewport.GetStatistics();
    Check(stats.MorphDispatches==1&&stats.MorphUniqueShapes==1&&stats.InstancedInstances==2&&
        stats.InstanceColorBatches==1&&stats.InstanceColorUploadBytes==32,"Shared shapes or colors split unexpectedly");
    Same(tinted,Read(viewport,view));
    Check(!stats.InstanceColorUploadBytes&&!stats.MorphWeightUploadBytes,"Retained instance inputs uploaded twice");
    view.EnableGPUInstancing=false;
    Same(tinted,Read(viewport,view));
    Check(stats.DrawCalls==2&&!stats.InstancedInstances,"Instancing opt-out ignored");
    view.EnableGPUInstancing=true;
    std::string error;
    std::unique_ptr<IRuntimeViewport> second(runtime.CreateOffscreenRenderer(128,128,&provider,error));
    Check(bool(second),error);
    Same(tinted,Read(*second,view));
    Check(!second->GetStatistics().MorphDispatches,"Viewport repeated a shared shape");
    Check(a.Renderer->SetMaterialValue(0,"BaseColorTexture",ResourceReference{Guid,401}),"Cannot override texture");
    Check(Read(viewport,view)!=tinted&&stats.DrawCalls==2&&stats.MaterialTextureSplits==1&&!stats.MorphDispatches,
        "Texture binding leaked or invalidated shape");
    Check(a.Renderer->ClearMaterialOverrides(0,"BaseColorTexture"),"Cannot clear texture");
    Same(tinted,Read(viewport,view));
    b.Weight(.5f);
    const auto split=Read(viewport,view);
    Check(stats.MorphDispatches==1&&stats.MorphUniqueShapes==2&&stats.MorphBatchSplits&&
        stats.DrawCalls==2&&!stats.MorphSourceUploadBytes,"One dirty shape invalidated the common mesh");
    Same(split,Read(*second,view));
    Check(!second->GetStatistics().MorphDispatches,"Delayed second viewport lost a shape update");
    b.Weight(.25f);
    Same(tinted,Read(viewport,view));
    Check(!stats.MorphDispatches,"Identical shape was not reused");
    ++provider.Revision;
    Same(tinted,Read(viewport,view));
    Check(stats.MorphDispatches==1&&stats.MorphSourceUploadBytes,"Stale mesh survived revision");
}

void VerifyCrowd(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto view=View(runtime.CreateScene("Shared template, independent weights and colors"),10);
    std::vector<Part> parts;
    const auto& stats=viewport.GetStatistics();
    for(unsigned i=0;i<100;++i) {
        auto p=Add(*view.Scene,3,100,{(float(i%10)-4.5f)*.9f,(float(i/10)-4.5f)*.9f,0});
        p.Weight((i+1)*.001f);
        Check(p.Renderer->SetMaterialValue(0,"BaseColor",Color{.25f+i*.005f,1-i*.005f,.5f,1}),"Instance tint");
        if(i>=80)Check(p.Renderer->SetMaterialValue(0,"BaseColorTexture",ResourceReference{Guid,401}),"Instance texture");
        parts.push_back(p);
    }
    const auto varied=Read(viewport,view);
    Check(stats.MorphDispatches==100&&stats.MorphUniqueShapes==100&&stats.MorphVertices==400&&
        stats.MorphBatchSplits==99&&stats.DrawCalls==100,"Distinct shapes were conflated");
    view.EnableGPUInstancing=false;
    Same(varied,Read(viewport,view));
    Check(!stats.MorphDispatches&&!stats.MorphWeightUploadBytes,"Changing the draw mode recomputed the crowd");
    for(auto& p:parts)p.Weight(.25f);
    view.EnableGPUInstancing=true;
    const auto grouped=Read(viewport,view);
    Check(stats.MorphDispatches==1&&stats.InstanceColorBatches==2&&stats.DrawCalls==2&&
          stats.MaterialTextureSplits==1&&stats.InstancedInstances==100,"A color split or texture alias broke grouping");
    view.EnableGPUInstancing=false;
    Same(grouped,Read(viewport,view));
    for(auto& p:parts)Check(p.Renderer->ClearMaterialOverrides(0),"Clear crowd overrides");
    view.EnableGPUInstancing=true;
    Check(Read(viewport,view)!=grouped&&stats.DrawCalls==1&&!stats.InstanceColorBatches&&
        !stats.MorphDispatches&&!stats.InstanceColorUploadBytes,"Clearing material overrides left private bindings");
}

void VerifyShadows(IGRuntime& runtime,IRuntimeViewport& viewport) {
    {
        auto view=View(runtime.CreateScene("Caster beyond main frustum"));
        auto receiver=Add(*view.Scene,5,103);
        receiver.Node->GetTransform()->SetLocalScale({6,6,1});
        Check(receiver.Renderer->SetShadowCastingMode(ShadowCastingMode::Off),"Cannot exclude plane");
        auto caster=Add(*view.Scene,1,100,{2.7f,0,2});
        Check(caster.Node->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot mark offscreen caster");
        caster.Weight(.125f);
        auto* object=view.Scene->CreateGameObject("Diagonal light");
        Check(object->GetTransform()->SetLocalRotation({0,.92387953f,0,-.38268343f}),"Cannot turn light");
        auto* sun=object->AddComponent<ILightComponent>();
        auto settings=sun->GetSettings();
        settings.Type=LightType::Directional;settings.Shadows.Enabled=false;settings.Intensity=.5f;
        settings.Shadows.Soft=false;settings.Shadows.CascadeCount=1;settings.Shadows.Resolution=512;
        settings.Shadows.CacheStaticCasters=true;
        Check(sun->SetSettings(settings),"Cannot set initial lighting");
        const auto baseline=Read(viewport,view);
        const auto& stats=viewport.GetStatistics();
        Check(stats.VisibleObjects==1&&!stats.MorphDispatches,"Offscreen caster reached the color pass");
        settings.Shadows.Enabled=true;
        Check(sun->SetSettings(settings),"Cannot enable diagonal shadows");
        const auto angled=Read(viewport,view);
        Check(stats.VisibleObjects==1&&stats.ShadowDrawCalls&&stats.MorphDispatches==1&&angled!=baseline,
            "Main-frustum culling discarded the offscreen shadow");
        caster.Weight(-.125f);
        Check(Read(viewport,view)!=angled&&stats.ShadowDrawCalls&&stats.MorphDispatches==1,
            "Offscreen static caster ignored a weight change");
    }
    for(const bool skin:{false,true})for(unsigned material:{100u,101u,104u}) {
        std::cout<<"Caster skin="<<skin<<" material="<<material<<std::endl;
        auto view=View(runtime.CreateScene("Shadow-only deformed caster"));
        auto receiver=Add(*view.Scene,5,103);
        receiver.Node->GetTransform()->SetLocalScale({6,6,1});
        Check(receiver.Renderer->SetShadowCastingMode(ShadowCastingMode::Off),"Cannot exclude receiver");
        auto caster=Add(*view.Scene,skin?3:1,material,{0,0,.5f});
        if(!skin)Check(caster.Node->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot mark static caster");
        Check(caster.Renderer->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),"Cannot set shadow-only");
        auto* light=view.Scene->CreateGameObject("Light");
        light->GetTransform()->SetLocalPosition({0,0,3});
        light->GetTransform()->SetLocalRotation({0,1,0,0});
        auto* sun=light->AddComponent<ILightComponent>();
        auto config=sun->GetSettings();config.Type=LightType::Directional;config.Shadows.Enabled=true;config.Shadows.Soft=false;
        config.Shadows.Resolution=512;config.Shadows.CascadeCount=1;
        config.Shadows.CacheStaticCasters=true;
        Check(sun->SetSettings(config),"Cannot enable shadows");
        // Start with a different key than the previous scene's last caster.
        // Cross-scene reuse is legal in the same provider/device domain.
        caster.Weight(-.375f);
        const auto left=Read(viewport,view);
        const auto& stats=viewport.GetStatistics();
        Check(stats.MorphDispatches==1&&stats.ShadowDrawCalls&&stats.DrawCalls==1,"Missing shadow-only morph. material="+
            std::to_string(material)+" dispatch="+std::to_string(stats.MorphDispatches)+" shadow="+
            std::to_string(stats.ShadowDrawCalls)+" color="+std::to_string(stats.DrawCalls));
        caster.Weight(.5f);
        Check(left!=Read(viewport,view)&&stats.MorphDispatches==1&&stats.ShadowDrawCalls,"Shadow cache did not follow shape");
        if(material==104) {
            const auto solid=Read(viewport,view);
            Check(caster.Renderer->SetMaterialValue(0,"BaseColorTexture",ResourceReference{Guid,402}),"Cannot swap cutout mask");
            Check(Read(viewport,view)!=solid&&!stats.MorphDispatches&&stats.ShadowDrawCalls,"Stale cutout shadow");
            Check(caster.Renderer->ClearMaterialOverrides(0,"BaseColorTexture"),"Cannot restore cutout");
            Same(solid,Read(viewport,view));
            Check(!stats.MorphDispatches,"Restoring cutout changed geometry");
        }
        view.MaxSpotShadowLights=1;view.MaxSpotShadowResolution=256;
        config.Type=LightType::Spot;config.Range=8;config.Shadows.Distance=10;config.Shadows.CacheStaticCasters=false;
        Check(sun->SetSettings(config),"Cannot enable spot shadow");
        const auto spot=Read(viewport,view);
        Check(stats.SpotShadowDrawCalls>0&&!stats.MorphDispatches,"Spot shadow missed resident shape. lights="+
            std::to_string(stats.LocalLightCount)+" selected="+std::to_string(stats.SpotShadowLights)+" draws="+
            std::to_string(stats.SpotShadowDrawCalls)+" dispatch="+std::to_string(stats.MorphDispatches)+
            " rebuilt="+std::to_string(stats.SceneSnapshotRebuilds));
        caster.Weight(-.5f);
        Check(spot!=Read(viewport,view)&&stats.SpotShadowDrawCalls&&stats.MorphDispatches==1,"Spot shadow did not follow shape");
    }
}

RenderView Mirror(IScene* scene) {
    Add(*scene,8,102);
    auto v=View(scene);
    v.Camera.Projection.Projection=CameraProjection::Perspective;
    v.Camera.Position={0,2,5};
    Check(TryMakeLookAt(v.Camera.Position,{0,0,0},{0,1,0},v.Camera.View),"Cannot aim mirror view");
    EnvironmentLightingSettings settings;
    settings.HDREnabled=true;settings.PlanarReflection.Enabled=true;
    Check(scene->SetEnvironmentLighting(settings),"Cannot enable mirror");
    return v;
}
void VerifySurfacePasses(IGRuntime& runtime,IRuntimeViewport& viewport,Provider& provider) {
    const auto& stats=viewport.GetStatistics();
    auto view=View(runtime.CreateScene("Surface projection"));
    const auto source=Add(*view.Scene,1,100);
    source.Renderer->SetVisible(false);
    source.Weight(-.5f);
    const auto caster=Add(*view.Scene,5,104,{0,0,.5f});
    Check(caster.Renderer->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly)&&
          caster.Node->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Surface caster flags");
    Bind(provider,source,caster);
    const auto receiver=Add(*view.Scene,5,103);
    receiver.Node->GetTransform()->SetLocalScale({6,6,1});
    Check(receiver.Renderer->SetShadowCastingMode(ShadowCastingMode::Off),"Cannot exclude surface receiver");
    auto* light=view.Scene->CreateGameObject("Surface light");
    light->GetTransform()->SetLocalPosition({0,0,3});
    light->GetTransform()->SetLocalRotation({0,1,0,0});
    auto* sun=light->AddComponent<ILightComponent>();
    auto settings=sun->GetSettings();
    settings.Type=LightType::Directional;settings.Shadows.Enabled=true;settings.Shadows.Soft=false;
    settings.Shadows.Resolution=512;settings.Shadows.CascadeCount=1;settings.Shadows.CacheStaticCasters=true;
    Check(sun->SetSettings(settings),"Cannot enable surface shadow");
    const auto first=Read(viewport,view);
    Check(stats.SurfaceDispatches==1&&stats.ShadowDrawCalls&&stats.DrawCalls==1,"No independent surface shadow");
    source.Weight(.5f);
    Check(Read(viewport,view)!=first&&stats.SurfaceDispatches==1&&stats.ShadowDrawCalls&&!stats.SurfaceBindingUploadBytes,
          "Static caster retained its old surface");
    view.MaxSpotShadowLights=1;view.MaxSpotShadowResolution=256;
    settings.Type=LightType::Spot;settings.Range=8;settings.Shadows.Distance=10;settings.Shadows.CacheStaticCasters=false;
    Check(sun->SetSettings(settings),"Cannot enable surface spotlight");
    const auto next=Read(viewport,view);
    Check(!stats.SurfaceDispatches&&stats.SpotShadowDrawCalls,"Spotlight recomputed a resident result");
    source.Weight(-.5f);
    Check(Read(viewport,view)!=next&&stats.SpotShadowDrawCalls&&stats.SurfaceDispatches==1,
          "Spotlight missed a deformation");

    auto* scene=runtime.CreateScene("Shared surface and mirror");
    const auto hidden=Add(*scene,1,100);
    hidden.Renderer->SetVisible(false);
    hidden.Weight(.375f);
    const auto a=Add(*scene,6,100,{-1,.8f,0});
    const auto b=Add(*scene,6,100,{.25f,.8f,0});
    auto binding=Bind(provider,hidden,a);
    std::string error;
    if(!b.Renderer->SetSurfaceBinding(&binding,error))throw std::runtime_error(error);
    const auto reflected=Mirror(scene);
    const auto pixels=Read(viewport,reflected);
    Check(stats.SurfaceDispatches==1&&stats.SurfaceCacheHits&&stats.PlanarReflectionDrawCalls&&stats.InstancedInstances>=2,
        "Compatible surfaces did not batch or share a planar result");
    hidden.Weight(-.375f);
    Check(Read(viewport,reflected)!=pixels&&stats.SurfaceDispatches==1&&!stats.SurfaceBindingUploadBytes,
        "Mirror missed shared surface update");
}

void VerifyReflection(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("Shared reflection geometry");
    auto part=Add(*scene,3,101,{0,.8f,0});
    auto view=Mirror(scene);part.Weight(.75f);
    const auto actual=Read(viewport,view);
    auto stats=viewport.GetStatistics();
    Check(stats.PlanarReflectionDrawCalls&&stats.MorphDispatches==1&&stats.MorphCacheHits,"Planar view did not reuse shape");
    part.Weight(-.75f);
    Check(Read(viewport,view)!=actual&&viewport.GetStatistics().MorphDispatches==1&&
          viewport.GetStatistics().MorphCacheHits,"Reflection ignored a live weight edit");
    auto* reference=runtime.CreateScene("Baked reflection");
    Add(*reference,4,101,{0,.8f,0});
    Same(actual,Read(viewport,Mirror(reference)));

    auto* only=runtime.CreateScene("Reflection-only geometry");
    const auto high=Add(*only,3,100,{0,5,-4});
    high.Weight(.625f);
    auto reflected=Mirror(only);
    reflected.EnablePlanarReflections=false;
    Draw(viewport,reflected);
    const auto& counters=viewport.GetStatistics();
    Check(!counters.MorphDispatches&&counters.VisibleObjects==1,"Reflection-only object visible to main camera");
    reflected.EnablePlanarReflections=true;
    Draw(viewport,reflected);
    Check(counters.PlanarReflectionDrawCalls&&counters.MorphDispatches==1,"Reflection-only morph was not dispatched");
}

void Profile(IGRuntime& runtime,Provider& provider) {
    using Clock=std::chrono::steady_clock;
    const auto stages=[](const GpuFrameTiming& timing) {
        return (timing.Morph.Nanoseconds+timing.DepthPrepass.Nanoseconds+timing.Forward.Nanoseconds+
            timing.Reflection.Nanoseconds+timing.HiZ.Nanoseconds+timing.LightCulling.Nanoseconds+
            timing.Display.Nanoseconds+timing.DirectionalShadow.Nanoseconds+timing.SpotShadow.Nanoseconds+
            timing.Diagnostics.Nanoseconds)*1e-6;
    };
    for(const auto name:{"rest","bones","changing","edit","parts","reflection"}) {
        std::string error;
        std::unique_ptr<IRuntimeViewport> isolated(runtime.CreateOffscreenRenderer(128,128,&provider,error));
        Check(bool(isolated),error);
        auto& viewport=*isolated;
        auto* timer=dynamic_cast<IRuntimeGpuTiming*>(&viewport);
        if(timer)timer->SetGpuTimingEnabled(true);
        const std::string_view mode=name;
        const bool parts=mode=="parts",mirror=mode=="reflection",rest=mode=="rest";
        auto* scene=runtime.CreateScene(name);
        std::vector<Part> objects;
        auto view=mirror?Mirror(scene):View(scene,10);
        IAnimatorComponent* animator=nullptr;
        IGameObject* rig=nullptr;
        if(parts) {
            rig=scene->CreateGameObject("Rig");
            auto* bone=scene->CreateGameObject("Bone",rig);
            animator=rig->AddComponent<IAnimatorComponent>();
            animator->SetSkeleton({Guid,300});
            Check(animator->SetNodeBindings({{"/bone",bone->GetInstanceID()}}),"Animator bindings failed");
            Check(animator->PlayClip({Guid,301},0,1,false),animator->GetLastError());
        }
        const unsigned n=mirror?1u:parts?4u:mode=="edit"?1u:100u;
        for(unsigned i=0;i<n;++i) {
            auto p=Add(*scene,rest?6:3,100,mirror?Vector3{0,.8f,0}:n==100?
                Vector3{(float(i%10)-4.5f)*.9f,(float(i/10)-4.5f)*.9f,0}:Vector3{float(i),0,0});
            if(!rest)p.Weight((i+1)*.002f);
            if(parts)Check(p.Skin->SetSkinPose({})&&p.Skin->SetAnimatorObjectID(rig->GetInstanceID()),"Part binding failed");
            objects.push_back(p);
        }
        const auto start=Clock::now();
        Draw(viewport,view);
        const auto& stats=viewport.GetStatistics();
        std::cout<<name<<" first_ms="<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()
                 <<" dispatch="<<stats.MorphDispatches<<" src="<<stats.MorphSourceUploadBytes
                 <<" outputs="<<stats.MorphOutputBytes;
        // Force only the cold sample to finish. No synchronous read inside
        // the measured loop, and no vertex/result buffer readback.
        Image cold;
        Check(viewport.ReadPixels(cold,error)&&!cold.empty(),error);
        GpuFrameTiming first;
        if(timer&&timer->PollGpuTiming(first)==GpuTimingState::Ready)
            std::cout<<" first_gpu_ms="<<stages(first)<<" first_morph_us="<<first.Morph.Nanoseconds*.001;
        std::cout<<std::endl;
        if(rest)Check(!stats.MorphSourceUploadBytes&&!stats.MorphDispatches&&!stats.MorphOutputBytes,"Non-morph cost");
        else Check(stats.MorphDispatches==n,"Some initial shapes did not execute");
        std::uint64_t last=0;
        for(int run=0;run<3;++run) {
            std::vector<double> ms,gpu;
            double weight=0,palette=0,compute=0,resolve=0;
            // An asynchronous query can retire several results at once.
            // Top up the GPU sample set without biasing the first 600 CPU frames.
            for(int frame=-30;frame<600||(!gpu.empty()&&gpu.size()<600&&frame<1800);++frame) {
                const auto before=Clock::now();
                const auto t=(frame+30)%101;
                if(parts)Check(animator->SeekClip(t*.009f),"Cannot sample shared Animator");
                else for(unsigned i=0;i<n;++i) {
                    objects[i].Pose(t*.0005f);
                    if(mode=="changing"||mode=="edit"||mirror)objects[i].Weight(.05f+i*.002f+t*.00001f);
                }
                Draw(viewport,view);
                const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
                if(frame<0)continue;
                if(rest||parts||mode=="bones")Check(!stats.MorphDispatches&&!stats.MorphWeightUploadBytes,"Static shape recomputed");
                else Check(stats.MorphDispatches==n&&stats.MorphVertices==4*n,"Unexpected dispatch count");
                Check(!stats.MorphSourceUploadBytes,"Immutable source uploaded during steady state");
                if(frame<600) {
                    ms.push_back(elapsed);
                    weight+=stats.MorphWeightUploadBytes;palette+=stats.InstanceSkinPaletteUploadBytes;
                    resolve+=stats.MorphResolveNanoseconds;
                }
                GpuFrameTiming timing;
                if(timer&&timer->PollGpuTiming(timing)==GpuTimingState::Ready&&timing.SampleId!=last) {
                    last=timing.SampleId;
                    compute+=timing.Morph.Nanoseconds;
                    gpu.push_back(stages(timing));
                }
            }
            std::sort(ms.begin(),ms.end());std::sort(gpu.begin(),gpu.end());
            std::cout<<name<<" run="<<run+1<<" cpu_ms="<<ms[299]<<"/"<<ms[569]<<"/"<<ms[593]
                <<" active="<<stats.MorphActiveChannels<<" dirty="<<stats.MorphDirtyInstances
                <<" unique="<<stats.MorphUniqueShapes<<" dispatch="<<stats.MorphDispatches
                <<" verts="<<stats.MorphVertices<<" cache="<<stats.MorphCacheHits
                <<" weights="<<weight/600<<" palette="<<palette/600<<" outputs="<<stats.MorphOutputBytes
                <<" peak="<<stats.MorphPeakOutputBytes<<" resolve_us="<<resolve/600000
                <<" gpu_n="<<gpu.size();
            if(!gpu.empty())std::cout<<" gpu_ms="<<gpu[(gpu.size()-1)/2]<<"/"<<gpu[(gpu.size()*95-1)/100]<<"/"<<gpu[(gpu.size()*99-1)/100]
                <<" morph_us="<<compute/gpu.size()/1000;
            std::cout<<std::endl;
        }
    }
}
}

int main(int argc,char** argv) {
    try {
        CheckLayouts();
        if(argc==1) {std::cout<<"PASS 32 vertex layout combinations\n";return 0;}
        Provider provider;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime),"Cannot load Runtime");
        runtime->SetResourceProvider(&provider);
        std::string error;
        std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(128,128,&provider,error));
        if(!viewport) {std::cout<<"SKIP "<<error<<'\n';return 77;}
        if(argc==3&&std::string_view(argv[2])=="--profile") {
            viewport.reset();
            Profile(*runtime,provider);
        }
        else {
            VerifyGeometry(*runtime,*viewport);
            VerifySeam(*runtime,*viewport);
            std::cout<<"Batches"<<std::endl;
            VerifyBatching(*runtime,*viewport,provider);
            std::cout<<"Crowd"<<std::endl;
            VerifyCrowd(*runtime,*viewport);
            std::cout<<"Shadows"<<std::endl;
            VerifyShadows(*runtime,*viewport);
            std::cout<<"Planar"<<std::endl;
            VerifyReflection(*runtime,*viewport);
            std::cout<<"Linear extrapolation"<<std::endl;
            VerifyExtrapolation(*runtime,*viewport);
            std::cout<<"Surface"<<std::endl;
            VerifySurface(*runtime,*viewport,provider);
            std::cout<<"Surface passes"<<std::endl;
            VerifySurfacePasses(*runtime,*viewport,provider);
        }
        viewport.reset();
        runtime->SetResourceProvider(nullptr);
        std::cout<<"PASS morph rendering\n";
        return 0;
    } catch(const std::exception& e) {std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}
}
