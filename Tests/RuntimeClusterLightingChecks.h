#pragma once
#include "RuntimeRenderApi.h"
#include "ClusterShaders/GeneratedDisplacedReceiver.h"
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace GRuntime::ClusterChecks {
inline constexpr char Guid[]="43abe215c6934f8bb923e44634007abd";
enum Surface : std::uint64_t { Solid=2,Cutout=3,AlphaWrite=4,AlphaRead=5,Opaque=6,AdjacentCutout=8 };

inline void Check(bool ok,const std::string& why) {if(!ok)throw std::runtime_error(why);}
template<std::size_t N>
void Code(ShaderProgramData& program,ShaderProgramFormat format,ShaderProgramPlatform platform,
          const unsigned char (&bytes)[N],const char* entry) {
    program.Codes.push_back({format,platform,entry,{bytes,bytes+N}});
}
struct Resources final:IRuntimeResourceProvider {
    std::uint64_t GetRevision()const override{return 1;}
    bool LoadMesh(const ResourceReference&,MeshRenderData& mesh,std::string&) override {
        const float quad[]={-1,-1,0,0,0,1,0,0, 1,-1,0,0,0,1,1,0,
                            1,1,0,0,0,1,1,1, -1,1,0,0,0,1,0,1};
        const std::uint32_t indices[]={0,1,2,0,2,3};
        mesh={};mesh.VertexCount=4;mesh.VertexStride=32;mesh.UVOffset=24;
        mesh.IndexCount=6;mesh.IndexOffset=sizeof(quad);mesh.LocalBounds={{},{1,1,0}};
        mesh.Bytes.resize(sizeof(quad)+sizeof(indices));
        std::memcpy(mesh.Bytes.data(),quad,sizeof(quad));
        std::memcpy(mesh.Bytes.data()+sizeof(quad),indices,sizeof(indices));
        return true;
    }
    bool LoadTexture(const ResourceReference& ref,TextureRenderData& data,std::string&) override {
        data={};data.Width=data.Height=16;data.SRGB=false;
        data.Pixels.resize(16*16*4);
        std::memset(data.Pixels.data(),255,data.Pixels.size());
        // The two patterns open the 32x32 region equally. Only the inner
        // pattern reaches the central 16x16 tiles, for either UV orientation.
        const int low=ref.LocalID==7?6:5;
        for(auto x:{low,15-low})for(auto y:{low,15-low})data.Pixels[(y*16+x)*4+3]=0;
        return true;
    }
    bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& data,std::string&) override {
        data={};data.DoubleSided=true;
        if(ref.LocalID==AlphaWrite||ref.LocalID==AlphaRead||ref.LocalID==Opaque)data.Shader={Guid,ref.LocalID+10};
        else {
            data.ShadingModel=MaterialShadingModel::Lit;
            data.SpecularHighlights=false;
            if(ref.LocalID==Cutout||ref.LocalID==AdjacentCutout) {
                data.AlphaClip=true;data.AlphaCutoff=.5f;
                data.BaseColorTexture={Guid,ref.LocalID==Cutout?7u:9u};
            }
        }
        return true;
    }
    bool LoadShader(const ResourceReference& ref,ShaderRenderData& data,std::string&) override {
        data={};data.Name="Vertex displacement";
        auto& pass=data.Passes.emplace_back();
        pass.Cull=ShaderCullMode::Off;
        pass.Blend=ref.LocalID==Opaque+10?ShaderBlendMode::Opaque:ShaderBlendMode::Alpha;
        pass.DepthWrite=ref.LocalID!=AlphaRead+10;
        pass.Vertex.Uniforms={{0,256,ShaderUniformSource::Draw,{}}};
        pass.Fragment.Uniforms={{0,464,ShaderUniformSource::SpotShadow,{}},{1,16,ShaderUniformSource::Cluster,{}}};
        pass.Fragment.StorageBufferCount=2;
#define GS_FIXTURE(ENTRY,PROGRAM) \
        Code(PROGRAM,ShaderProgramFormat::SPIRV,ShaderProgramPlatform::Vulkan,EmbeddedShaders::ENTRY##SPIRV,EmbeddedShaders::ENTRY##SPIRVEntry); \
        Code(PROGRAM,ShaderProgramFormat::MSL,ShaderProgramPlatform::Apple,EmbeddedShaders::ENTRY##MSL,EmbeddedShaders::ENTRY##MSLEntry); \
        Code(PROGRAM,ShaderProgramFormat::DXIL,ShaderProgramPlatform::Direct3D12,EmbeddedShaders::ENTRY##DXIL,EmbeddedShaders::ENTRY##DXILEntry)
        GS_FIXTURE(DisplacedVertex,pass.Vertex);
        GS_FIXTURE(DisplacedFragment,pass.Fragment);
        if(pass.Blend==ShaderBlendMode::Opaque) {
            ShaderPassData depth;
            depth.Name=depth.LightMode="DepthOnly";depth.Vertex=pass.Vertex;depth.Cull=pass.Cull;
            GS_FIXTURE(DisplacedDepth,depth.Fragment);
            data.Passes.push_back(std::move(depth));
        }
#undef GS_FIXTURE
        return true;
    }
};
inline IMeshRendererComponent* Quad(IScene& scene,Surface surface,Vector3d position={}) {
    auto* node=scene.CreateGameObject("Quad");
    node->GetTransform()->SetLocalPosition(position);
    node->AddComponent<IMeshComponent>()->SetMesh({Guid,1});
    auto* renderer=node->AddComponent<IMeshRendererComponent>();
    Check(renderer->SetMaterials({{Guid,surface}}),"Failed to set cluster surface");
    return renderer;
}
struct Frame {
    IRuntimeViewport& Viewport;
    RenderView View;
    explicit Frame(IRuntimeViewport& viewport,IScene* scene):Viewport(viewport) {
        View.Scene=scene;View.DrawGrid=false;View.ClearColor={0,0,0,1};
        View.Camera.Position={0,0,3};
        auto& lens=View.Camera.Projection;
        lens.Projection=CameraProjection::Orthographic;lens.OrthographicHeight=2;
        lens.NearPlane=1;lens.FarPlane=16;
        Check(TryMakeLookAt(View.Camera.Position,{0,0,0},{0,1,0},View.Camera.View),"Cluster camera failed");
    }
    std::array<int,3> Sample(ClusterDebugView mode=ClusterDebugView::None,unsigned level=0,unsigned x=64,unsigned y=64) {
        View.ClusterDebug=mode;View.DebugHiZLevel=level;
        Check(Viewport.Render(View),Viewport.GetLastError());
        std::vector<std::uint8_t> pixels;std::string error;
        Check(Viewport.ReadPixels(pixels,error)&&pixels.size()==128*128*4,error);
        const auto p=4*(128*y+x);
        return {pixels[p],pixels[p+1],pixels[p+2]};
    }
    void Table(unsigned sceneLights,unsigned visible,std::uint64_t bytes) const {
        const auto& s=Viewport.GetStatistics();
        Check(s.LocalLightCount==sceneLights&&s.ClusterLightCount==visible&&s.ClusterLightUploadBytes==bytes&&
              s.ClusterMaskBytes==4ull*(2*8*8+64)*((visible+31)/32),"Scene count, compact table or mask bytes differ");
        // A table that is already resident needs no upload. Its visibility
        // still depends on this frame's depth, even for a diagnostic view.
        if(!visible&&View.ClusterDebug==ClusterDebugView::None)
            Check(!s.ClusterDispatches&&!s.HiZLevels&&!s.ClusterTilesX&&!s.ClusterTilesY,"Empty view dispatched cluster work");
        else {
            const bool snapshot=View.ClusterDebug==ClusterDebugView::LightCount;
            Check(s.HiZLevels==7&&s.ClusterTilesX==8&&s.ClusterTilesY==8&&
                  s.ClusterDispatches==7u+unsigned(visible!=0)+unsigned(snapshot),
                  "Table reuse did not preserve depth, per-view light work or the prepass snapshot");
        }
    }
};

inline void Visibility(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("View-wide light exclusions");
    Frame frame(viewport,scene);
    Quad(*scene,Solid);
    const auto dark=frame.Sample();
    frame.Table(0,0,0);
    Check(frame.Sample(ClusterDebugView::LightCount)==dark,"Empty debug grid contains lights");
    frame.Table(0,0,64);
    Check(frame.Sample(ClusterDebugView::LightCount)==dark,"Reused empty diagnostic header is not zero");
    frame.Table(0,0,0);
    std::vector<ILightComponent*> lights;
    LightSettings settings;settings.Type=LightType::Point;settings.Intensity=.25f;settings.Range=2;
    for(int i=0;i<1024;++i) {
        auto* node=scene->CreateGameObject("Distant source");
        node->GetTransform()->SetLocalPosition({100.+i,0,1});
        auto* light=node->AddComponent<ILightComponent>();
        Check(light->SetSettings(settings),"Cannot create distant lights");lights.push_back(light);
    }
    Check(frame.Sample()==dark,"Offscreen lights changed visible pixels");
    frame.Table(1024,0,0);
    for(auto* light:lights) {
        light->GetGameObject()->GetTransform()->SetLocalPosition({0,0,1});
        Check(light->SetCullingMask(2),"Cannot change point mask");
    }
    Check(frame.Sample()==dark,"Excluded layers leaked into a lit batch");
    frame.Table(1024,0,0);
    Check(lights.back()->SetCullingMask(1),"Cannot expose last source");
    const auto one=frame.Sample();frame.Table(1024,1,128);
    Check(one[0]>30,"Late source did not survive view compaction");
    Check(frame.Sample()==one&&viewport.GetStatistics().ClusterDispatches==8,
          "A resident light table must not skip this frame's Hi-Z or cluster dispatch");
    frame.Table(1024,1,0);
    // A view change alone needs fresh culling, not a new table. Leaving
    // the frustum entirely must not consume or poison the resident data.
    const auto original=frame.View.Camera;
    auto& camera=frame.View.Camera;
    camera.Position.X=5;
    Check(TryMakeLookAt(camera.Position,{5,0,0},{0,1,0},camera.View),"Cannot move cluster camera");
    Check(frame.Sample()==dark,"A hidden plane survived camera motion");frame.Table(1024,0,0);
    camera=original;
    Check(frame.Sample()==one,"Returning to a cached table changed the image");frame.Table(1024,1,0);
    camera.Projection.FarPlane=32;
    Check(frame.Sample()==one,"New slice parameters changed direct lighting");frame.Table(1024,1,64);
    camera=original;
    Check(frame.Sample()==one,"Failed to restore the original depth range");frame.Table(1024,1,64);
    auto* last=lights.back();
    auto single=last->GetSettings();
    last->GetGameObject()->GetTransform()->SetLocalPosition({.5,0,1});
    const auto moved=frame.Sample();frame.Table(1024,1,64);
    Check(moved[0]>0&&moved[0]<one[0],"Changed position reused the old light record");
    single.Color={0,1,0,1};
    Check(last->SetSettings(single),"Cannot change light color");
    const auto green=frame.Sample();frame.Table(1024,1,64);
    Check(!green[0]&&green[1]==moved[1]&&!green[2],"Changed radiance reused stale bytes");
    single.CullingMask=3;
    Check(last->SetSettings(single)&&frame.Sample()==green,"Changing a matching light mask affected irradiance");
    frame.Table(1024,1,64);
    single.Range=.6f;
    Check(last->SetSettings(single)&&frame.Sample()==dark,"Changed sphere range retained illumination");
    frame.Table(1024,1,64);
    last->GetGameObject()->GetTransform()->SetLocalPosition({0,0,1});
    settings.Intensity/=1024;
    for(auto* light:lights)Check(light->SetSettings(settings),"Cannot distribute light energy");
    Check(std::abs(frame.Sample()[0]-one[0])<=2,"GPU dropped lights in a dense cluster");
    frame.Table(1024,1024,1025*64);
    Check(std::abs(frame.Sample()[0]-one[0])<=2,"A resident dense table changed illumination");
    frame.Table(1024,1024,0);
    for(unsigned i=0;i<lights.size();i+=2)
        Check(lights[i]->SetIntensity(settings.Intensity*.5f),"Cannot update alternating light records");
    const auto changed=frame.Sample();
    const auto bytes=viewport.GetStatistics().ClusterLightUploadBytes;
    Check(std::abs(changed[0]*4-one[0]*3)<=6&&bytes>=512*64&&bytes<=1024*64&&!(bytes%64),
          "Fragmented light changes lost records or re-uploaded the unchanged header");
    Check(frame.Sample()==changed,"Fragmented light updates were not retained");frame.Table(1024,1024,0);
    Check(runtime.DestroyScene(scene),"Cannot release dense light scene");
}

inline void Prepass(IGRuntime& runtime,IRuntimeViewport& viewport) {
    using D=ClusterDebugView;
    auto* scene=runtime.CreateScene("Farthest tile depth");
    Frame frame(viewport,scene);
    auto* plane=Quad(*scene,Solid);
    auto* source=scene->CreateGameObject("Behind surface");
    source->GetTransform()->SetLocalPosition({0,0,-.047});
    auto* light=source->AddComponent<ILightComponent>();
    LightSettings settings;settings.Type=LightType::Point;settings.Range=.01f;
    Check(light->SetSettings(settings),"Cannot set sub-slice sphere");
    // Near=1, far=16: axial depths 3 and 3.047 are both in log slice 25.
    // The light is behind the plane, but still overlaps its XY and Z masks.
    const auto dark=frame.Sample(),depth=frame.Sample(D::SceneDepth),slice=frame.Sample(D::DepthSlice);
    Check(depth[0]>0&&frame.Sample(D::HiZ,4)==depth&&frame.Sample(D::LightCount)==dark,
          "A full tile did not reject a more distant light in the same slice");
    frame.Table(1,1,0);
    // A light a little in front of the plane is still in the same log
    // slice. It only misses the tile because of the nearest depth bound.
    source->GetTransform()->SetLocalPosition({0,0,.02});
    Check(frame.Sample(D::LightCount)==dark,"Nearest Hi-Z bound did not reject the front sphere");
    source->GetTransform()->SetLocalPosition({0,0,.009});
    Check(frame.Sample(D::LightCount)[2]>100,"Nearest Hi-Z bound removed a touching sphere");
    // The central four tiles meet at the origin. Both X and Y intervals
    // overlap this sphere, but the diagonal corner lies outside its range.
    const auto diagonal=[&](double d) {
        const auto& matrix=frame.View.Camera.View;
        source->GetTransform()->SetLocalPosition({-d*matrix(0,0),d*matrix(1,1),0});
    };
    diagonal(.008);
    Check(frame.Sample(D::LightCount)==dark&&frame.Sample(D::LightCount,0,63,63)[2]>100,
          "A corner rejection must affect only tiles beyond the sphere");
    diagonal(.0065);
    Check(frame.Sample(D::LightCount)[2]>100,"A sphere crossing the tile corner was rejected");
    source->GetTransform()->SetLocalPosition({0,0,-.047});
    Check(plane->SetMaterial(0,{Guid,AdjacentCutout}),"Cannot open adjacent background hole");
    Check(frame.Sample(D::HiZ,4)==dark&&frame.Sample(D::HiZ,3)==depth&&frame.Sample(D::LightCount)==dark,
          "A hole outside the current tile leaked into its opaque light mask");
    Check(plane->SetMaterial(0,{Guid,Cutout}),"Cannot open background hole");
    Check(frame.Sample()==dark&&frame.Sample(D::SceneDepth)==depth&&frame.Sample(D::DepthSlice)==slice&&
          frame.Sample(D::HiZ,0)==depth&&frame.Sample(D::HiZ,3)==dark&&frame.Sample(D::HiZ,4)==dark,
          "A remote alpha hole changed the centre, or failed to open the farthest depth");
    const auto candidate=frame.Sample(D::LightCount);
    Check(candidate[2]>100,"Hi-Z had no influence on same-slice candidate generation");
    auto* alpha=Quad(*scene,AlphaWrite,{8,0,1.5});
    for(auto material:{AlphaWrite,AlphaRead}) {
        Check(alpha->SetMaterial(0,{Guid,material}),"Cannot toggle transparent depth writing");
        // If the shader was rejected or culled, comparing the background
        // alone would pass even when the debug shader read final depth.
        const auto coverage=frame.Sample(D::Overdraw);
        Check(std::abs(coverage[0]-128)<=1&&coverage[1]==255&&std::abs(coverage[2]-128)<=1&&
              viewport.GetStatistics().DrawCalls==2&&viewport.GetStatistics().DepthPrepassDrawCalls==1,
              "Transparent diagnostic control did not cover the opaque surface");
        Check(frame.Sample(D::SceneDepth)==depth&&frame.Sample(D::DepthSlice)==slice&&
              frame.Sample(D::HiZ,0)==depth&&frame.Sample(D::HiZ,4)==dark&&frame.Sample(D::LightCount)==candidate,
              "Post-prepass depth writes changed the diagnostics");
    }
    Check(runtime.DestroyScene(scene),"Cannot release prepass scene");
}

inline void Displacement(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("Displaced spot receiver");
    Frame frame(viewport,scene);
    frame.View.MaxSpotShadowResolution=256;
    auto* receiver=Quad(*scene,Opaque,{8,0,0});
    auto* caster=Quad(*scene,Solid,{.4,0,.5});
    caster->GetGameObject()->GetTransform()->SetLocalScale({.16f,.16f,.16f});
    caster->SetReceiveShadows(false);
    Check(caster->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),"Cannot isolate shadow caster");
    auto* other=Quad(*scene,Solid,{.15,0,0});
    other->GetGameObject()->GetTransform()->SetLocalScale({.04f,.04f,.04f});
    // Source index 0 is filtered. The surviving spot must keep its atlas slot.
    auto* skipped=scene->CreateGameObject("Unused light");
    skipped->GetTransform()->SetLocalPosition({20,0,1});
    Check(skipped->AddComponent<ILightComponent>()->SetLightType(LightType::Point),"Cannot add unused point");
    auto* node=scene->CreateGameObject("Spot");
    node->GetTransform()->SetLocalPosition({.8,0,1});
    node->GetTransform()->SetLocalRotation({0,-.9436283f,0,.3310069f});
    LightSettings settings;settings.Type=LightType::Spot;settings.Range=4;settings.CullingMask=1;
    settings.Shadows.Enabled=true;settings.Shadows.Soft=false;settings.Shadows.Distance=10;
    Check(node->AddComponent<ILightComponent>()->SetSettings(settings),"Cannot set displaced spot");
    for(auto material:{Opaque,AlphaWrite,AlphaRead}) {
        other->GetGameObject()->SetActive(false);
        Check(receiver->SetMaterial(0,{Guid,material}),"Cannot replace displaced receiver");
        frame.View.MaxSpotShadowLights=0;
        const auto lit=frame.Sample();
        Check(lit[0]>30&&!viewport.GetStatistics().SpotShadowLights,"Displaced direct lighting is absent");
        Check(frame.Sample()==lit,"Stationary displaced receiver changed direct lighting");
        frame.Table(2,1,0);
        frame.View.MaxSpotShadowLights=1;
        const auto shade=frame.Sample();
        Check(shade[0]<lit[0]/3&&viewport.GetStatistics().SpotShadowLights==1,
              "A displaced receiver outside its original bounds lost its spot shadow");
        frame.Table(2,1,64);
        other->GetGameObject()->SetActive(true);
        Check(frame.Sample()==shade,"A second receiver changed displaced lighting");
        other->GetGameObject()->SetActive(false);
        receiver->SetReceiveShadows(false);
        Check(frame.Sample()==lit&&!viewport.GetStatistics().SpotShadowLights,"Disabled shadow receiver lost direct light");
        frame.Table(2,1,64);
        receiver->SetReceiveShadows(true);
    }
    Check(runtime.DestroyScene(scene),"Cannot release displaced receiver scene");
}
inline void Run(IGRuntime& runtime) {
    Resources resources;std::string error;
    std::unique_ptr<IRuntimeViewport> viewport(runtime.CreateOffscreenRenderer(128,128,&resources,error));
    Check(bool(viewport),error);
    Visibility(runtime,*viewport);Prepass(runtime,*viewport);Displacement(runtime,*viewport);
}
}
