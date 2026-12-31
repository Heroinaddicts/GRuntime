#include "TranslatedRenderChecks.h"
#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>

using namespace GRuntime;
namespace {
constexpr const char* guid="2aed0fdaab9f4ba0812effa9968eb613";
const ResourceReference cell{"eeed0fdaab9f4ba0812effa9968eb613",1};
void Check(bool value,const std::string& error){if(!value)throw std::runtime_error(error);}

class Provider final:public IRuntimeResourceProvider {
public:
    unsigned CellReads=0;
    std::uint64_t GetRevision() const override{return 1;}
    bool LoadVegetationCell(const ResourceReference& reference,TerrainVegetationData& data,std::string& error) override {
        data={};
        if(reference!=cell){error="Unexpected reflected cell";return false;}
        ++CellReads;
        data.Cell=cell;
        data.Prototype={"cccd0fdaab9f4ba0812effa9968eb613",1};
        data.Source={guid,2};
        auto& part=data.Parts.emplace_back();
        part.Mesh=data.Source;
        part.Materials={{guid,6}};
        data.Instances.push_back({1,Mat4{}});
        return true;
    }
    bool LoadMesh(const ResourceReference& reference,MeshRenderData& data,std::string&) override {
        const float floor[]={-4,0,-5,0,1,0, -4,0,5,0,1,0, 4,0,-5,0,1,0, 4,0,5,0,1,0};
        const float card[]={-.45f,-.45f,0,0,0,-1, -.45f,.45f,0,0,0,-1,
            .45f,-.45f,0,0,0,-1, .45f,.45f,0,0,0,-1};
        const std::uint32_t indices[]={0,1,2,2,1,3};
        data={};data.VertexCount=4;data.VertexStride=24;data.IndexCount=6;data.IndexOffset=sizeof(floor);
        data.LocalBounds=reference.LocalID==1?Bounds{{},{4,0,5}}:Bounds{{},{.45f,.45f,0}};
        data.Bytes.resize(sizeof(floor)+sizeof(indices));
        std::memcpy(data.Bytes.data(),reference.LocalID==1?floor:card,sizeof(floor));
        std::memcpy(data.Bytes.data()+data.IndexOffset,indices,sizeof(indices));
        return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override{return false;}
    bool LoadMaterial(const ResourceReference& reference,MaterialRenderData& data,std::string&) override {
        data={};data.ShadingModel=MaterialShadingModel::Lit;data.EnvironmentReflections=false;data.Roughness=.1f;
        if(reference.LocalID==3) {
            data.PlanarReflection=true;
            data.Metallic=1;
        } else {
            if(reference.LocalID==8)data.DoubleSided=true;
            data.EmissionColor=reference.LocalID==4?Color{.75f,0,0,1}:
                reference.LocalID==5?Color{0,.75f,0,1}:Color{0,0,.75f,1};
        }
        return true;
    }
};

IGameObject* CreateMesh(IScene& scene,const char* name,std::uint64_t geometry,std::uint64_t material,Vector3 position) {
    auto* object=scene.CreateGameObject(name);
    object->GetTransform()->SetLocalPosition(position);
    object->AddComponent<IMeshComponent>()->SetMesh({guid,geometry});
    Check(object->AddComponent<IMeshRendererComponent>()->SetMaterials({{guid,material}}),"Cannot set fixture material");
    return object;
}

std::array<std::uint8_t,3> ProjectPixel(const std::vector<std::uint8_t>& image,const RenderedCamera& camera,Vector3 point) {
    const auto clip=camera.ViewProjection*Vector4{point.X,point.Y,point.Z,1};
    const auto x=std::lround((.5f+.5f*clip.X/clip.W)*camera.Width);
    const auto y=std::lround((.5f-.5f*clip.Y/clip.W)*camera.Height);
    Check(x>=0&&x<camera.Width&&y>=0&&y<camera.Height,"Test point outside viewport");
    const auto offset=(std::size_t(y)*camera.Width+x)*4;
    return {image[offset],image[offset+1],image[offset+2]};
}

void CheckReflectedSpot(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("Mirror-only spot receiver");
    EnvironmentLightingSettings lighting;
    lighting.PlanarReflection.Enabled=true;
    Check(scene->SetEnvironmentLighting(lighting),"Cannot enable mirror-only fixture");
    CreateMesh(*scene,"Mirror",1,3,{});
    auto* card=CreateMesh(*scene,"Reflected red",2,4,{0,1,0});
    Check(card->SetLayer(2),"Cannot set reflected layer");
    auto* blocker=CreateMesh(*scene,"Shadow only",2,8,{0,1,-.3f});
    blocker->GetTransform()->SetLocalScale({.25,.25,.25});
    auto* caster=blocker->GetComponent<IMeshRendererComponent>();
    caster->SetReceiveShadows(false);
    Check(blocker->SetLayer(2)&&caster->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),
          "Cannot set mirror-only blocker");
    auto* lamp=scene->CreateGameObject("Mirror-only spot");
    lamp->GetTransform()->SetLocalPosition({0,1,-.6});
    LightSettings spot;
    spot.Type=LightType::Spot;spot.Range=.85f;spot.Intensity=.4f;spot.Color={0,0,1,1};
    spot.CullingMask=1u<<2;spot.Shadows.Enabled=true;spot.Shadows.Soft=false;
    spot.Shadows.Distance=20;spot.Shadows.Priority=200;
    Check(lamp->AddComponent<ILightComponent>()->SetSettings(spot),"Cannot create reflected spot");
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};
    view.Camera.Position={0,2,-6};view.MaxSpotShadowResolution=256;
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=.9f;
    // Aim at the virtual card. Its actual centre lies 1.79 m above this
    // strip, and even the nearest point of the lamp sphere is outside it.
    Check(TryMakeLookAt(view.Camera.Position,{0,-1,0},{0,1,0},view.Camera.View),"Cannot aim at the mirror");
    const auto sample=[&](unsigned budget) {
        view.MaxSpotShadowLights=budget;
        Check(viewport.Render(view),viewport.GetLastError());
        std::vector<std::uint8_t> pixels;std::string error;RenderedCamera camera;
        Check(viewport.ReadPixels(pixels,error)&&viewport.GetRenderedCamera(camera),error);
        return ProjectPixel(pixels,camera,{0,-1,0});
    };
    const auto lit=sample(0);
    Check(lit[0]>70&&lit[2]>30&&viewport.GetStatistics().LocalLightCount==1&&
          !viewport.GetStatistics().ClusterLightCount&&!viewport.GetStatistics().ClusterLightUploadBytes,
          "Primary view inherited the reflected grid or the reflected spot is missing");
    const auto shadow=sample(1);
    Check(shadow[2]<lit[2]/3&&viewport.GetStatistics().SpotShadowLights==1&&
          viewport.GetStatistics().SpotShadowDrawCalls>0,"Mirror-only receiver did not get its shadow");
    Check(sample(1)==shadow&&!viewport.GetStatistics().SpotShadowTilesUpdated,"Unchanged mirror atlas was redrawn");
    auto* primary=CreateMesh(*scene,"Primary receiver",2,5,{.35f,.5f,-3});
    primary->GetTransform()->SetLocalScale({.1f,.1f,.1f});
    Check(primary->SetLayer(4),"Cannot set primary receiver layer");
    auto* primaryLamp=scene->CreateGameObject("Primary low-priority spot");
    primaryLamp->GetTransform()->SetLocalPosition({.35,.5,-3.6});
    spot.CullingMask=1u<<4;spot.Shadows.Priority=0;
    Check(primaryLamp->AddComponent<ILightComponent>()->SetSettings(spot),"Cannot create primary spot");
    Check(sample(1)==lit&&viewport.GetStatistics().SpotShadowLights==1&&
          viewport.GetStatistics().ClusterLightCount==1,"Reflected spot displaced the primary view from a shared slot");
    Check(sample(1)==lit&&!viewport.GetStatistics().ClusterLightUploadBytes,
          "A stationary reflection must not overwrite the primary light table");
    Check(sample(2)==shadow&&viewport.GetStatistics().SpotShadowLights==2,"Second slot did not restore reflected shadow");
    primaryLamp->SetActive(false);
    view.Camera.Projection.OrthographicHeight=5;
    Check(sample(1)[2]<lit[2]/3&&viewport.GetStatistics().ClusterLightCount==1,
          "Receiver entering both views lost the shared atlas mapping");
    Check(runtime.DestroyScene(scene),"Cannot release reflected shadow fixture");
}
}

int main(int argc,char** argv) {
    try {
        Check(argc==2,"Pass Runtime binary directory");
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime),"Cannot load Runtime");
        Provider provider;
        std::string error;
        std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(160,120,&provider,error));
        if(!viewport){std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
        auto* scene=runtime->CreateScene("Mirror");
        auto* floor=CreateMesh(*scene,"Water",1,3,{});
        auto* red=CreateMesh(*scene,"Above plane red",2,4,{-1,1,0});
        auto* green=CreateMesh(*scene,"Above plane green",2,5,{1,1,0});
        auto* greenParent=scene->CreateGameObject("Parent outside the reflection mask");
        Check(greenParent&&green->SetParent(greenParent,true),"Cannot parent the reflected card");
        CreateMesh(*scene,"Submerged blue",2,6,{0,-.9f,-2});
        red->SetLayer(2);
        greenParent->SetLayer(2);
        green->SetLayer(3);
        RenderView view;
        view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};
        view.Camera.Position={0,2,-6};
        Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot orient camera");
        EnvironmentLightingSettings settings;
        settings.HDREnabled=true;settings.ExposureEV=-1;
        settings.PlanarReflection.Enabled=true;
        Check(scene->SetEnvironmentLighting(settings),"Cannot set water plane");
        auto render=[&]{
            Check(viewport->Render(view),viewport->GetLastError());
            std::vector<std::uint8_t> image;
            Check(viewport->ReadPixels(image,error),error);
            return image;
        };
        const auto image=render();
        const auto stats=viewport->GetStatistics();
        Test::CheckTranslatedFrame(*viewport,view,"planar reflection");
        Check(stats.PlanarReflectionWidth==80&&stats.PlanarReflectionHeight==60&&
            stats.PlanarReflectionDrawCalls==2,"Mirror should render the two visible cards at half resolution");
        RenderedCamera camera;
        Check(viewport->GetRenderedCamera(camera)&&camera.Camera.Position.Y==2,"Reflection replaced the main camera");
        const auto redPixel=ProjectPixel(image,camera,{-1,-1,0});
        const auto greenPixel=ProjectPixel(image,camera,{1,-1,0});
        Check(redPixel[0]>85&&redPixel[1]<8&&greenPixel[1]>85&&greenPixel[0]<8,
            "Water did not reflect geometry in the correct horizontal position");
        for(std::size_t offset=2;offset<image.size();offset+=4)
            Check(image[offset]==0,"A submerged object escaped the reflection clip plane");
        auto* source=scene->CreateGameObject("Reflected local source");
        source->GetTransform()->SetLocalPosition({-1,1,-1});
        auto* local=source->AddComponent<ILightComponent>();
        auto point=local->GetSettings();
        point.Type=LightType::Point;point.Color={0,0,1,1};point.Range=1.8f;point.Intensity=1;
        point.CullingMask=1u<<2;
        Check(local->SetSettings(point),"Cannot light the reflected layer");
        const auto illuminated=render();
        Check(ProjectPixel(illuminated,camera,{-1,-1,0})[2]>25&&ProjectPixel(illuminated,camera,{1,-1,0})[2]<8,
              "Oblique capture lost the local light or ignored its layer");
        Test::CheckTranslatedFrame(*viewport,view,"clustered planar lighting");
        local->SetEnabled(false);
        Check(render()==image,"Disabled local light remained in the reflection");
        UIDebugDrawList hud;
        hud.Triangles.push_back({{8,8},{32,8},{20,32},{0,0,.75f,1}});
        view.UIScreenDebugDraw=&hud;
        const auto withHUD=render();
        Check(withHUD[(16*160+20)*4+2]>180&&viewport->GetStatistics().PlanarReflectionDrawCalls==2,
            "HDR reflection changed the screen-space overlay or skipped water");
        auto project=runtime->GetProjectSettings();
        for(auto mode:{AntiAliasingMode::SSAA2x,AntiAliasingMode::SSAA4x,AntiAliasingMode::Off}) {
            project.AntiAliasing=mode;
            Check(runtime->SetProjectSettings(project,error),error);
            const auto frame=render();
            const auto& sampled=viewport->GetStatistics();
            Check(sampled.PlanarReflectionWidth==80&&sampled.PlanarReflectionHeight==60&&
                sampled.PlanarReflectionDrawCalls==2&&sampled.DrawCalls==stats.DrawCalls+1,
                "Project SSAA resized the reflection or added a second HDR resolve");
            Check(ProjectPixel(frame,camera,{-1,-1,0})[0]>85&&ProjectPixel(frame,camera,{1,-1,0})[1]>85&&
                frame[(16*160+20)*4+2]>180,"Project SSAA shifted reflected objects or the screen overlay");
        }
        view.UIScreenDebugDraw=nullptr;

        settings.PlanarReflection.LayerMask=1u<<3;
        Check(scene->SetEnvironmentLighting(settings),"Cannot restrict reflection layers");
        const auto masked=render();
        Check(ProjectPixel(masked,camera,{-1,-1,0})[0]<8&&ProjectPixel(masked,camera,{1,-1,0})[1]>85,
            "Reflected layer filter was ignored or modified the main camera mask");
        Check(ProjectPixel(masked,camera,{-1,1,0})[0]>85,"Layer filter hid geometry in the main view");
        Check(red->SetLayer(3),"Cannot move into reflected layer");
        const auto included=render();
        Check(ProjectPixel(included,camera,{-1,-1,0})[0]>85,"Reflected camera missed layer re-entry");
        Check(red->SetLayer(2),"Cannot leave reflected layer");
        const auto excluded=render();
        Check(ProjectPixel(excluded,camera,{-1,-1,0})[0]<8&&ProjectPixel(excluded,camera,{-1,1,0})[0]>85,
              "Reflected layer exit altered the wrong camera");

        greenParent->GetTransform()->SetLocalPosition({.85f,0,0});
        const auto moved=render();
        Check(ProjectPixel(moved,camera,{1,-1,0})[1]<8&&ProjectPixel(moved,camera,{1.85f,-1,0})[1]>85,
            "Shared reflection snapshot did not follow the masked parent's transform");
        auto* greenRenderer=green->GetComponent<IMeshRendererComponent>();
        Check(greenRenderer->SetMaterial(0,{guid,6}),"Cannot replace reflected material");
        const auto recolored=render();
        Check(ProjectPixel(recolored,camera,{1.85f,-1,0})[2]>85&&ProjectPixel(recolored,camera,{1.85f,-1,0})[1]<8,
            "Shared reflection snapshot did not follow the material replacement");
        Check(greenRenderer->SetMaterial(0,{guid,5}),"Cannot restore reflected material");
        greenParent->GetTransform()->SetLocalPosition({});

        view.EnablePlanarReflections=false;
        const auto disabled=render();
        Check(viewport->GetStatistics().PlanarReflectionDrawCalls==0&&
            ProjectPixel(disabled,camera,{1,-1,0})[1]<8,"Disabled capture left stale reflection content");
        view.EnablePlanarReflections=true;
        view.Camera.Projection.Projection=CameraProjection::Orthographic;
        view.Camera.Projection.OrthographicHeight=4;
        const auto ortho=render();
        Check(viewport->GetRenderedCamera(camera)&&ProjectPixel(ortho,camera,{1,-1,0})[1]>85,
            "Oblique clipping or reflection mapping failed for an orthographic camera");

        // Only the reflected eye leaves the last cell. The main view keeps
        // the same resident plant and no scene or resource revision changes.
        auto* plant=scene->CreateGameObject("Streamed blue");
        plant->SetLayer(3);
        plant->GetTransform()->SetLocalPosition({0,1,0});
        TerrainVegetationData binding;
        binding.Cell=cell;
        binding.BoundsMin={-.45f,-.45f,0};
        binding.BoundsMax={.45f,.45f,0};
        binding.StreamDistance=6.75f;
        Check(plant->AddComponent<ITerrainVegetationComponent>()->SetData(binding,error),error);
        const auto checkStream=[&](double z,bool reflected,unsigned reads) {
            view.Camera.Position.Z=z;
            Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim at reflected cell");
            const auto frame=render();
            Check(viewport->GetRenderedCamera(camera)&&ProjectPixel(frame,camera,{0,1,0})[2]>85,
                "Main view lost the resident plant");
            const auto blue=ProjectPixel(frame,camera,{0,-1,0})[2];
            std::cout<<"Mirror eye z="<<z<<" blue="<<unsigned(blue)<<" cell reads="<<provider.CellReads<<'\n';
            Check(reflected?blue>85:blue<8,reflected?"Mirror did not load the visible plant":"Mirror kept the dormant plant");
            Check(provider.CellReads==reads,"A view reloaded unchanged vegetation or missed a re-entry");
            return frame;
        };
        const auto nearFrame=checkStream(-6,true,2);
        checkStream(-6.6,false,2);
        checkStream(-6.6,false,2);
        Check(checkStream(-6,true,3)==nearFrame,"Re-entering the mirror cell changed the rendered image");
        floor->SetActive(false);
        render();
        Check(!viewport->GetStatistics().PlanarReflectionWidth,"An invisible receiver still rendered a planar view");
        CheckReflectedSpot(*runtime,*viewport);
        std::cout<<"PASS planar reflection GPU: mirror alignment, HDR, layer filtering, near-plane clip, orthographic projection, streaming re-entry and visibility\n";
        return 0;
    } catch(const std::exception& failure) {
        std::cerr<<"FAIL "<<failure.what()<<'\n';
        return 1;
    }
}
