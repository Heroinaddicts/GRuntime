#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include <cmath>
#include <string_view>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>

using namespace GRuntime;
namespace {
using Mode=AntiAliasingMode;
void Check(bool value,const std::string& error) {if(!value)throw std::runtime_error(error);}
struct Provider final:IRuntimeResourceProvider {
    std::uint64_t GetRevision() const override {return 1;}
    bool LoadMesh(const ResourceReference&,MeshRenderData& mesh,std::string&) override {
        constexpr float vertices[]={-1,-1,0,0,0,-1, -1,1,0,0,0,-1, 1,-1,0,0,0,-1, 1,1,0,0,0,-1};
        constexpr std::uint32_t indices[]={0,1,2,2,1,3};
        mesh={};mesh.VertexCount=4;mesh.VertexStride=24;mesh.IndexCount=6;mesh.IndexOffset=sizeof(vertices);
        mesh.LocalBounds={{},{1,1,0}};
        mesh.Bytes.resize(sizeof(vertices)+sizeof(indices));
        std::memcpy(mesh.Bytes.data(),vertices,sizeof(vertices));
        std::memcpy(mesh.Bytes.data()+sizeof(vertices),indices,sizeof(indices));
        return true;
    }
    bool LoadMaterial(const ResourceReference&,MaterialRenderData& material,std::string&) override {
        material={};material.ShadingModel=MaterialShadingModel::Lit;material.DoubleSided=true;
        material.EmissionColor={1,0,0,1};material.SpecularHighlights=material.EnvironmentReflections=false;
        return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override {return false;}
};
void Run(IGRuntime& runtime,IRuntimeViewport& viewport,bool uhd) {
    auto* scene=runtime.CreateScene("Project anti-aliasing");
    auto* quad=scene->CreateGameObject("Opaque quad");
    constexpr auto guid="934bb97a911d40ecac8d0fc906977510";
    quad->AddComponent<IMeshComponent>()->SetMesh({guid,1});
    Check(quad->AddComponent<IMeshRendererComponent>()->SetMaterials({{guid,2}}),"Bind material");
    // Both leading edges lie 3/8 pixel into a pixel. Only 2x2 has quarter coverage at the corner.
    quad->GetTransform()->SetLocalPosition({.375/32,-.375/32,0});
    RenderView view;
    view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};
    view.Camera.Position={0,0,-5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    Check(TryMakeLookAt(view.Camera.Position,{},{0,1,0},view.Camera.View),"Aim at quad");
    EnvironmentLightingSettings environment;
    environment.ExposureEV=-2;
    Check(scene->SetEnvironmentLighting(environment),"Configure exposure");
    std::string error;
    std::vector<std::uint8_t> pixels;
    const auto probe=[&](Mode requested,Mode effective,unsigned width=128,unsigned height=128) {
        auto settings=runtime.GetProjectSettings();
        settings.AntiAliasing=requested;
        Check(runtime.SetProjectSettings(settings,error),error);
        if(viewport.GetStatistics().Width!=width||viewport.GetStatistics().Height!=height)
            Check(viewport.Resize(width,height,error),error);
        view.Camera.Projection.OrthographicHeight=float(height)/32;
        Check(viewport.Render(view),viewport.GetLastError());
        Check(viewport.ReadPixels(pixels,error)&&pixels.size()==4ull*width*height,"Unexpected output extent");
        const auto& stats=viewport.GetStatistics();
        Check(stats.Width==width&&stats.Height==height&&stats.VisibleVegetationInstances==0&&
              runtime.GetProjectSettings().AntiAliasing==requested,"Fallback altered the viewport or project");
        const auto sample=[&](int x,int y){return int(pixels[4*((height/2+y)*width+width/2+x)]);};
        std::cout<<width<<'x'<<height<<" mode="<<int(requested)<<" left/top/corner="<<sample(-32,0)<<'/'
                 <<sample(0,-32)<<'/'<<sample(-32,-32)<<" draws="<<stats.DrawCalls<<'\n';
        const float full=environment.HDREnabled?63.75f:255.f;
        const float left=effective==Mode::Off?1.f:.5f,top=effective==Mode::SSAA4x?.5f:1.f;
        Check(std::abs(sample(-32,0)-full*left)<=1&&std::abs(sample(0,-32)-full*top)<=1&&
              std::abs(sample(-32,-32)-full*left*top)<=1&&std::abs(sample(0,0)-full)<=1,
              "Wrong scene sample grid or exposure");
        Check(stats.DrawCalls==(environment.HDREnabled||effective!=Mode::Off?2u:1u),"Unexpected resolve count");
        SceneRaycastHit hit;
        Check(viewport.Raycast(scene,{{0,0,-5},{0,0,1}},hit)&&hit.ObjectID==quad->GetInstanceID()&&
              !viewport.Raycast(scene,{{-1,0,-5},{0,0,1}},hit),"Sampling changed world ray picks");
    };
    Check(runtime.GetProjectSettings().AntiAliasing==Mode::Off,"Unexpected default");
    probe(Mode::Off,Mode::Off);
    const auto native=pixels;
    for(auto mode:{Mode::SSAA2x,Mode::SSAA4x,Mode::SSAA2x,Mode::Off})probe(mode,mode);
    Check(pixels==native,"Off did not restore original pixels");
    environment.HDREnabled=true;
    Check(scene->SetEnvironmentLighting(environment),"Enable HDR");
    for(auto mode:{Mode::SSAA2x,Mode::SSAA4x})probe(mode,mode);
    environment.HDREnabled=false;
    Check(scene->SetEnvironmentLighting(environment),"Disable HDR");
    probe(Mode::SSAA4x,Mode::SSAA2x,128,4100);
    probe(Mode::SSAA4x,Mode::Off,4100,128);
    probe(Mode::SSAA2x,Mode::Off,4100,128);
    if(uhd) {
        probe(Mode::SSAA4x,Mode::SSAA4x,2560,1440);
        probe(Mode::SSAA4x,Mode::SSAA2x,3840,2160);
        probe(Mode::SSAA4x,Mode::Off,4096,2050);
    }
    probe(Mode::SSAA4x,Mode::SSAA4x);
    Check(runtime.DestroyScene(scene),"Destroy scene");
}
}
int main(int argc,char** argv) {
    try {
        Check(argc==2||(argc==3&&std::string_view(argv[2])=="--uhd"),"Pass Runtime binary directory [--uhd]");
        Provider provider;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime),"Cannot load Runtime");
        std::string error;
        std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(128,128,&provider,error));
        if(!viewport){std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
        Run(*runtime,*viewport,argc==3);
        std::cout<<"PASS project SSAA without vegetation, switching, exposure, picks and allocation limits\n";
        return 0;
    }catch(const std::exception& failure){std::cerr<<failure.what()<<'\n';return 1;}
}
