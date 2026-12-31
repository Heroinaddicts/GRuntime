#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace GRuntime;
namespace {
constexpr char Guid[]="0123456789abcdef0123456789abcdef";
constexpr unsigned Edge=256;
constexpr float Left=-.125f,Right=.625f,Row=.375f,Half=.125f,Probe=Half/2;
constexpr unsigned Many=33; // Require a second 32-bit light mask word at the same pixel.
constexpr float Power=.05f;
constexpr std::uint32_t LayerBit=1u<<31;
void Check(bool ok,const std::string& reason) {if(!ok)throw std::runtime_error(reason);}

// IDs 1, 2 and 3 are the receiver, packed skin and wide-index skin.
// The high joint has index 256, beyond both the byte and uniform layouts.
constexpr unsigned BoneCount(unsigned mesh) {return mesh==1?0:mesh==2?4:257;}
struct Provider final:IRuntimeResourceProvider {
    std::uint64_t GetRevision() const override {return 1;}
    bool LoadMesh(const ResourceReference& ref,MeshRenderData& data,std::string& error) override {
        data={};
        if(ref.Guid!=Guid||ref.LocalID<1||ref.LocalID>3){error="Unknown skin depth mesh";return false;}
        const auto count=BoneCount(static_cast<unsigned>(ref.LocalID));
        const float h=count?Half:1.5f;
        data.VertexCount=4;data.VertexStride=count?72:24;
        if(count) {
            data.ColorOffset=24;data.BoneIndicesOffset=40;data.BoneWeightsOffset=56;
            for(unsigned i=0;i<count;++i)data.Bones.push_back({"Joint"+std::to_string(i),{}});
        }
        const std::uint32_t indices[]={0,1,2,0,2,3};
        data.IndexOffset=data.VertexCount*data.VertexStride;data.IndexCount=6;
        data.Bytes.resize(data.IndexOffset+sizeof(indices));
        for(unsigned i=0;i<4;++i) {
            const bool right=i==1||i==2;
            const float vertex[]={right?h:-h,i>=2?h:-h,0, 0,0,1, 1,1,1,right?1.f:0.f};
            auto* dst=data.Bytes.data()+i*data.VertexStride;
            std::memcpy(dst,vertex,count?sizeof(vertex):24);
            if(count) {
                const std::uint32_t joints[]={count-1,1,2,0};
                const float weights[]={.5f,.25f,.125f,.125f};
                std::memcpy(dst+data.BoneIndicesOffset,joints,sizeof(joints));
                std::memcpy(dst+data.BoneWeightsOffset,weights,sizeof(weights));
            }
        }
        std::memcpy(data.Bytes.data()+data.IndexOffset,indices,sizeof(indices));
        data.LocalBounds={{0,0,0},{h,h,0}};
        return true;
    }
    bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& data,std::string& error) override {
        data={};
        if(ref.Guid!=Guid||(ref.LocalID!=11&&ref.LocalID!=12)){error="Unknown skin depth material";return false;}
        data.ShadingModel=MaterialShadingModel::Lit;
        data.Roughness=1;data.SpecularHighlights=false;data.AlphaClip=ref.LocalID==12;
        return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData& data,std::string& error) override {
        data={};error="Unexpected skin depth texture";return false;
    }
};

void Pose(ISkinnedMeshRendererComponent& skin,unsigned count,float y) {
    // Four weighted translations sum to (+1/16, y, +1/4). Both objects
    // have the same rest height. Only their palette slots disambiguate them.
    std::vector<Mat4> bones(count);
    bones.back()(1,3)=2*y;
    bones[1](0,3)=.25f;
    bones[2](2,3)=1.25f;
    bones[0](2,3)=.75f;
    Check(skin.SetSkinPose(bones),"Cannot set the four-influence pose");
}

struct Frame {
    RenderStatistics Stats;
    std::vector<std::uint8_t> Pixels;
    // On the plane z=.5, both camera projections span [-1,1] with -X to the right.
    std::array<int,3> At(float x,float y) const {
        const auto u=unsigned((1-x)*Edge/2),v=unsigned((1-y)*Edge/2);
        Check(u<Edge&&v<Edge,"Invalid sensor position");
        const auto i=4*(v*Edge+u);
        return {Pixels[i],Pixels[i+1],Pixels[i+2]};
    }
};
Frame Render(IRuntimeViewport& viewport,const RenderView& view,std::uint64_t expectedPaletteBytes=0) {
    Frame frame;
    if(!viewport.Render(view)||!viewport.GetLastError().empty())throw std::runtime_error(viewport.GetLastError());
    frame.Stats=viewport.GetStatistics();
    const auto& s=frame.Stats;
    if(!view.DebugDraw&&view.ClusterDebug==ClusterDebugView::None)
        std::cout<<"  batched="<<view.EnableGPUInstancing<<" palette_bytes="<<s.InstanceSkinPaletteUploadBytes
                 <<" depth_draws="<<s.DepthPrepassDrawCalls<<" shadow_draws="<<s.ShadowDrawCalls
                 <<" skin_instances="<<s.SkinnedInstancedInstances<<" local_lights="<<s.LocalLightCount
                 <<" cluster_dispatches="<<s.ClusterDispatches<<" hiz_levels="<<s.HiZLevels<<'\n';
    Check(s.InstanceSkinPaletteUploadBytes==expectedPaletteBytes,"Expected "+std::to_string(expectedPaletteBytes)+
          " palette bytes, got "+std::to_string(s.InstanceSkinPaletteUploadBytes));
    std::string error;
    Check(viewport.ReadPixels(frame.Pixels,error),error);
    Check(frame.Stats.Width==Edge&&frame.Stats.Height==Edge&&frame.Pixels.size()==Edge*Edge*4,"Bad GPU readback");
    Check(frame.Stats.AppliedClusterDebug==view.ClusterDebug,"Cluster diagnostic was not applied");
    return frame;
}

void CheckLighting(const Frame& frame,float y,bool masked,bool perspective) {
    const auto& stats=frame.Stats;
    Check(stats.LocalLightCount==Many+3&&stats.ClusterDispatches&&stats.HiZLevels>1&&stats.ClusterMaskBytes,
          "Missing clustered lights, compute work or Hi-Z");
    const auto a=frame.At(Left+Probe,y),b=frame.At(Right+Probe,Row);
    // The sum of Many identical green point lights matches one blue light
    // at the same position relative to the other skin. No directional green/blue.
    Check(b[2]>60&&b[1]==0&&a[y<0?2:1]==0&&std::abs(a[y<0?1:2]-b[2])<=1,
          "Wrong clustered G/B at moving skin "+std::to_string(a[1])+"/"+std::to_string(a[2])+
          " or reference "+std::to_string(b[1])+"/"+std::to_string(b[2]));
    const float scale=perspective?2.5f/3.f:1.f;
    // The directional ray is (-.6,0,-.8). Falling from z=.5 to the red
    // receiver at z=0 shifts each shadow by -.375 in world X.
    const auto shadow=[&](float x,float row) {return frame.At((x-.375f)*scale,row*scale)[0];};
    const auto lit=frame.At(0,0)[0];
    Check(lit>60&&shadow(Left+Probe,-y)>=lit-2,"Stale shadow at the other pose");
    for(auto [x,row]:{std::pair{Left,y},std::pair{Right,Row}}) {
        Check(shadow(x+Probe,row)<lit/4,"Caster did not follow the posed geometry");
        Check(masked?shadow(x-Probe,row)>=lit-2:shadow(x-Probe,row)<lit/4,
              "Shadow pass did not preserve the skin's alpha coverage");
    }
}

void CheckDepth(IRuntimeViewport& viewport,RenderView view,const Frame& color,float y,bool masked) {
    // A white plane just behind the skins replaces the red receiver. Just
    // in front it must replace every pixel. No depth debug color convention
    // is needed. Projected edges lie on exact pixel boundaries.
    const auto origin=view.Camera.Position.X;
    for(const double z:{.499,.501}) {
        const WorldPoint a{origin-2,-2,z},b{origin+2,-2,z},c{origin+2,2,z},d{origin-2,2,z};
        DebugDrawList plane;
        plane.Triangles={{a,b,c,{1,1,1,1},true},{a,c,d,{1,1,1,1},true}};
        view.DebugDraw=&plane;
        const auto frame=Render(viewport,view);
        for(unsigned v=0;v<Edge;++v)for(unsigned u=0;u<Edge;++u) {
            const float px=1-(2.f*u+1)/Edge,py=1-(2.f*v+1)/Edge;
            const auto inside=[&](float x,float row) {
                return std::abs(px-x)<Half&&std::abs(py-row)<Half&&(!masked||px>x);
            };
            const bool covered=inside(Left,y)||inside(Right,Row);
            const auto i=4*(v*Edge+u);
            const bool localLight=color.Pixels[i+1]>2||color.Pixels[i+2]>2;
            const bool occluded=z<.5&&covered;
            if(localLight!=covered||(occluded?std::memcmp(&frame.Pixels[i],&color.Pixels[i],3)!=0:
                frame.Pixels[i]<254||frame.Pixels[i+1]<254||frame.Pixels[i+2]<254))
                throw std::runtime_error("Depth/color footprint mismatch at "+std::to_string(u)+","+std::to_string(v));
        }
    }
}

void CheckPyramid(IRuntimeViewport& viewport,RenderView view,float y,bool masked) {
    view.ClusterDebug=ClusterDebugView::SceneDepth;
    const auto depth=Render(viewport,view);
    const auto panel=depth.At(Right+Probe,Row),floor=depth.At(0,0);
    Check(panel!=floor&&depth.At(Left+Probe,y)==panel&&depth.At(Left+Probe,-y)==floor&&
          depth.At(Left-Probe,y)==(masked?floor:panel),"Scene depth did not follow the moving pose");
    // Each panel occupies an aligned 32x32 block. The right 16x16 block
    // is solid even with alpha testing. The full block contains a hole
    // only for cutouts. Every 64x64 block includes the more distant floor.
    view.ClusterDebug=ClusterDebugView::HiZ;
    for(unsigned level:{3u,4u,5u}) {
        view.DebugHiZLevel=level;
        const auto reduced=Render(viewport,view);
        const auto expected=level==5||(level==4&&masked)?floor:panel;
        Check(reduced.Stats.HiZLevels>level&&reduced.At(Left+Probe,y)==expected&&
              reduced.At(Left+Probe,-y)==floor&&reduced.At(Right+Probe,Row)==expected,
              "Incorrect farthest skin depth at Hi-Z level "+std::to_string(level));
    }
}

void Run(IGRuntime& runtime,IRuntimeViewport& viewport,unsigned mesh,bool masked,bool perspective) {
    auto* scene=runtime.CreateScene("Skin depth and clustered light coverage");
    Check(scene,"Cannot create skin depth scene");
    const auto count=BoneCount(mesh);
    std::cout<<"skin_depth bones="<<count<<" alpha_clip="<<masked<<" perspective="<<perspective<<'\n';
    // Cross the camera-relative storage cell boundary beyond float metre resolution.
    const double origin=perspective?33554432.+31.875:0;
    auto* receiver=scene->CreateGameObject("Red shadow receiver");
    receiver->GetTransform()->SetLocalPosition({origin,0,0});
    receiver->AddComponent<IMeshComponent>()->SetMesh({Guid,1});
    auto* surface=receiver->AddComponent<IMeshRendererComponent>();
    Check(surface&&surface->SetMaterials({{Guid,11}})&&surface->SetShadowCastingMode(ShadowCastingMode::Off),
          "Cannot configure shadow receiver");
    const auto panel=[&](float x,float y) {
        auto* obj=scene->CreateGameObject("Weighted panel");
        obj->GetTransform()->SetLocalPosition({origin+x-.0625,0,.25});
        obj->AddComponent<IMeshComponent>()->SetMesh({Guid,mesh});
        auto* draw=obj->AddComponent<IMeshRendererComponent>();
        Check(draw&&draw->SetMaterials({{Guid,masked?12u:11u}})&&obj->SetLayer(31),"Cannot configure panel");
        draw->SetReceiveShadows(false);
        auto* skin=obj->AddComponent<ISkinnedMeshRendererComponent>();
        Check(skin,"Cannot create skinned panel");
        Pose(*skin,count,y);
        return skin;
    };
    auto* moving=panel(Left,-Row);
    panel(Right,Row);
    auto* sun=scene->CreateGameObject("Red key");
    sun->GetTransform()->SetLocalPosition({origin,0,0});
    Check(sun->GetTransform()->SetLocalRotation({0,-.9486833f,0,.31622777f}),"Cannot aim directional light");
    auto* key=sun->AddComponent<ILightComponent>();
    LightSettings settings;
    settings.Color={1,0,0,1};settings.Intensity=.6f;
    settings.Shadows.Enabled=true;settings.Shadows.Soft=false;
    settings.Shadows.Distance=6;settings.Shadows.CascadeCount=1;settings.Shadows.Resolution=512;
    Check(key&&key->SetSettings(settings),"Cannot set shadow parameters");
    const auto point=[&](float x,float y,Color color,float intensity,std::uint32_t layers=LayerBit) {
        auto* obj=scene->CreateGameObject("Local emitter");
        obj->GetTransform()->SetLocalPosition({origin+x+Probe,y,.75});
        LightSettings light;
        light.Type=LightType::Point;light.Color=color;light.Intensity=intensity;
        light.Range=.4375f;light.CullingMask=layers;
        Check(obj->AddComponent<ILightComponent>()->SetSettings(light),"Cannot configure local emitter");
    };
    for(unsigned i=0;i<Many;++i)point(Left,-Row,{0,1,0,1},Power/Many);
    point(Left,Row,{0,0,1,1},Power);
    point(Right,Row,{0,0,1,1},Power);
    point(Right,Row,{0,1,0,1},Power,1u); // Same cluster, wrong layer. Blue must stay pure.
    RenderView view;view.Scene=scene;view.DrawGrid=false;
    view.Camera.Position={origin,0,3};
    auto& projection=view.Camera.Projection;
    projection.Projection=perspective?CameraProjection::Perspective:CameraProjection::Orthographic;
    projection.OrthographicHeight=2;projection.VerticalFovRadians=2*std::atan(.4f);
    projection.NearPlane=1.5f;projection.FarPlane=6.5f;
    Check(TryMakeLookAt(view.Camera.Position,{origin,0,0},{0,1,0},view.Camera.View),"Cannot aim depth camera");
    const auto paletteBytes=count*12u*sizeof(float);
    for(float row:{-Row,Row}) {
        if(row>0)Pose(*moving,count,row);
        // Shared by depth, shadows and color. The initial layout includes
        // one uint palette offset per drawable slot, including the receiver.
        const auto expected=row<0?2*paletteBytes+3*sizeof(std::uint32_t):paletteBytes;
        const auto color=Render(viewport,view,expected);
        const auto& s=color.Stats;
        Check(s.SkinnedInstancedDrawCalls==1&&s.SkinnedInstancedInstances==2&&s.DepthPrepassDrawCalls==2&&
              s.ShadowDrawCalls==1,"Skin pair did not share the color, depth and shadow batches");
        CheckLighting(color,row,masked,perspective);
        CheckDepth(viewport,view,color,row,masked);
        CheckPyramid(viewport,view,row,masked);
    }
    view.EnableGPUInstancing=false;
    key->RequestShadowRefresh();
    const auto separate=Render(viewport,view);
    Check(!separate.Stats.SkinnedInstancedDrawCalls&&separate.Stats.DepthPrepassDrawCalls==3&&
          separate.Stats.ShadowDrawCalls==2,"Individual skin pass counts are wrong");
    CheckLighting(separate,Row,masked,perspective);
    CheckDepth(viewport,view,separate,Row,masked);
    CheckPyramid(viewport,view,Row,masked);
    Check(runtime.DestroyScene(scene),"Cannot retire skin depth fixture");
}
}

int main(int argc,char** argv) {
    try {
        Check(argc==2,"Pass Runtime SDK directory");
        Provider provider;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime),"Cannot load Runtime");
        std::string error;
        std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(Edge,Edge,&provider,error));
        if(!viewport){std::cout<<"SKIP Runtime GPU unavailable: "<<error<<'\n';return 77;}
        Run(*runtime,*viewport,2,false,false);
        Run(*runtime,*viewport,2,true,true);
        Run(*runtime,*viewport,3,false,true);
        Run(*runtime,*viewport,3,true,false);
        std::cout<<"PASS skin depth, Hi-Z, clustered lights, moving shadows and palette reuse\n";
        return 0;
    } catch(const std::exception& ex) {
        std::cerr<<"FAIL skin depth: "<<ex.what()<<'\n';return 1;
    }
}
