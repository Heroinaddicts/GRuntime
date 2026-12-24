#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace GRuntime;
namespace {
void Check(bool condition,const std::string& message){if(!condition)throw std::runtime_error(message);}
void UInt(std::vector<std::uint8_t>& bytes,std::uint32_t value){for(int shift=0;shift<32;shift+=8)bytes.push_back(std::uint8_t(value>>shift));}
void Float(std::vector<std::uint8_t>& bytes,float value){std::uint32_t bits;std::memcpy(&bits,&value,4);UInt(bytes,bits);}
class Provider final:public IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;
    MaterialRenderData Material;
    bool SRGB=true,NormalSRGB=false,Skin=false,UV=true,VertexColor=false;
    std::array<std::uint8_t,4> Pixel{255,255,255,255},NormalPixel{128,128,255,255};
    Provider(){Material.ShadingModel=MaterialShadingModel::Lit;Material.Roughness=1;}
    std::uint64_t GetRevision() const override{return Revision;}
    bool LoadMesh(const ResourceReference&,MeshRenderData& data,std::string&) override {
        data={};data.VertexCount=3;data.VertexStride=24+(UV?8:0)+(VertexColor?16:0)+(Skin?32:0);
        data.ColorOffset=VertexColor?24:-1;data.UVOffset=UV?(VertexColor?40:24):-1;
        if(Skin){data.BoneIndicesOffset=24+(UV?8:0)+(VertexColor?16:0);data.BoneWeightsOffset=data.BoneIndicesOffset+16;data.Bones={{"Bone",{}}};}
        const float positions[3][3]={{-.7f,-.7f,0},{.7f,-.7f,0},{0,.7f,0}};
        const float uvs[3][2]={{0,0},{1,0},{.5f,1}};
        for(int index=0;index<3;++index){for(float value:positions[index])Float(data.Bytes,value);
            Float(data.Bytes,0);Float(data.Bytes,0);Float(data.Bytes,1);
            if(VertexColor)for(int channel=0;channel<4;++channel)Float(data.Bytes,1);
            if(UV){Float(data.Bytes,uvs[index][0]);Float(data.Bytes,uvs[index][1]);}
            if(Skin){for(int influence=0;influence<4;++influence)UInt(data.Bytes,0);Float(data.Bytes,1);Float(data.Bytes,0);Float(data.Bytes,0);Float(data.Bytes,0);}}
        data.IndexOffset=data.Bytes.size();data.IndexCount=3;for(std::uint32_t index=0;index<3;++index)UInt(data.Bytes,index);
        data.LocalBounds={{0,0,0},{.7f,.7f,0}};return true;
    }
    bool LoadTexture(const ResourceReference& reference,TextureRenderData& data,std::string&) override {
        data={};data.Width=data.Height=1;data.SRGB=reference.LocalID==4?NormalSRGB:SRGB;
        const auto& pixel=reference.LocalID==4?NormalPixel:Pixel;data.Pixels.assign(pixel.begin(),pixel.end());return true;
    }
    bool LoadMaterial(const ResourceReference&,MaterialRenderData& data,std::string&) override{data=Material;return true;}
};
std::array<int,4> Center(IRuntimeViewport& renderer){std::vector<std::uint8_t> bytes;std::string error;Check(renderer.ReadPixels(bytes,error),error);
    const auto& size=renderer.GetStatistics();const auto offset=(std::size_t(size.Height/2)*size.Width+size.Width/2)*4;
    return{bytes[offset],bytes[offset+1],bytes[offset+2],bytes[offset+3]};}
}
int main(int argc,char** argv){
    IGRuntime* runtime=nullptr;IRuntimeViewport* viewport=nullptr;Provider provider;std::string error;
    try{
        Check(argc==2,"Pass Runtime binary directory");runtime=Export(argv[1]);Check(runtime,"Cannot load Runtime");
        viewport=runtime->CreateOffscreenRenderer(128,128,&provider,error);
        if(!viewport){delete runtime;std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
        auto* scene=runtime->CreateScene("Lit GPU checks");auto* object=scene->CreateGameObject("Triangle");
        object->AddComponent<IMeshComponent>()->SetMesh({"0123456789abcdef0123456789abcdef",1});
        object->AddComponent<IMeshRendererComponent>()->SetMaterials({{"0123456789abcdef0123456789abcdef",2}});
        RenderView view;view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};view.Camera.Position={0,0,3};
        view.Camera.Projection.Projection=CameraProjection::Orthographic;view.Camera.Projection.OrthographicHeight=2;
        Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Camera failed");
        const auto render=[&]{Check(viewport->Render(view),viewport->GetLastError());return Center(*viewport);};
        auto pixel=render();Check(pixel[0]==0&&pixel[1]==0&&pixel[2]==0,"Lit invented a preview/ambient light");
        auto* sunObject=scene->CreateGameObject("Sun");
        // The surface normal points +Z. Unity lights emit along local +Z, so
        // rotate this source toward -Z to illuminate the camera-facing side.
        sunObject->GetTransform()->SetLocalRotation({0,1,0,0});
        auto* light=sunObject->AddComponent<ILightComponent>();Check(light,"No Light factory");light->SetIntensity(.25f);
        pixel=render();const int white=pixel[0];Check(white>58&&white<68&&std::abs(pixel[1]-white)<2,"Directional light did not match the URP relative-intensity calibration");
        auto settings=light->GetSettings();settings.Intensity=.5f;Check(light->SetSettings(settings),"Intensity failed");
        pixel=render();Check(std::abs(pixel[0]-2*white)<3,"Light intensity was not linear or did not update next frame");
        settings.Intensity=.25f;settings.Color={0,0,1,1};light->SetSettings(settings);
        pixel=render();Check(pixel[0]==0&&pixel[1]==0&&pixel[2]>55,"Light color did not reach Lit shader");
        settings.Color={1,1,1,1};settings.Enabled=false;light->SetSettings(settings);Check(render()[0]==0,"Disabled light still contributes");
        settings.Enabled=true;settings.CullingMask=1;light->SetSettings(settings);object->SetLayer(31);Check(render()[0]==0,"Light ignored object layer");
        settings.CullingMask=std::uint32_t{1}<<31;light->SetSettings(settings);Check(render()[0]>55,"High-bit light layer mask failed");
        Check(object->SetLayer(0)&&render()[0]==0&&!viewport->GetStatistics().SceneSnapshotRebuilds,
              "Changing only the mesh layer did not update light selection in place");
        settings.CullingMask=AllLayers;light->SetSettings(settings);sunObject->SetActive(false);Check(render()[0]==0,"Inactive hierarchy light still contributes");sunObject->SetActive(true);
        auto* parent=scene->CreateGameObject("Scaled light parent");Check(parent->AddChild(sunObject,false),"Light parenting failed");
        parent->GetTransform()->SetLocalScale({-2,0,5});sunObject->GetTransform()->SetLocalPosition({100,20,-300});
        Check(std::abs(render()[0]-white)<2,"Light direction depended on position, reflected scale or zero parent scale");
        sunObject->GetTransform()->SetLocalRotation({});Check(render()[0]==0,"Direction ignored rotation");sunObject->GetTransform()->SetLocalRotation({0,1,0,0});
        settings.Enabled=false;light->SetSettings(settings);provider.Material.EmissionColor={.25f,.125f,0,1};++provider.Revision;
        pixel=render();Check(std::abs(pixel[0]-64)<2&&std::abs(pixel[1]-32)<2,"Emission Color was not linear or required a light");
        provider.Material.EmissionColor={0,0,0,1};settings.Enabled=true;light->SetSettings(settings);
        provider.Material.BaseColor={.5f,.5f,.5f,1};provider.Material.Metallic=1;provider.Material.Roughness=.5f;++provider.Revision;
        const int smooth=render()[0];provider.Material.Roughness=1;++provider.Revision;
        const int rough=render()[0];Check(smooth>rough+40,"Metallic GGX roughness did not change highlight width/peak");
        provider.Material.Metallic=0;provider.Material.BaseColor={1,1,1,1};provider.Material.BaseColorTexture={"0123456789abcdef0123456789abcdef",3};
        provider.Pixel={128,128,128,255};provider.SRGB=true;++provider.Revision;const int srgb=render()[0];
        provider.SRGB=false;++provider.Revision;const int linear=render()[0];Check(srgb>10&&linear>srgb*1.6,"Color texture was not decoded exactly once by sRGB sampling");
        provider.Material.BaseColorTexture={};provider.Material.NormalTexture={"0123456789abcdef0123456789abcdef",4};++provider.Revision;
        const int flat=render()[0];Check(std::abs(flat-white)<3,"Flat tangent normal did not preserve vertex normal");
        provider.NormalPixel={255,128,128,255};++provider.Revision;const int tilted=render()[0];Check(tilted<flat/4,"Tangent normal map did not change illumination");
        provider.Material.NormalScale=0;++provider.Revision;Check(render()[0]>55,"Zero normal strength did not restore geometric normal");
        provider.Material.NormalScale=1;sunObject->GetTransform()->SetLocalRotation({0,.92387953f,0,-.38268343f});++provider.Revision;
        const int towardsMappedNormal=render()[0];provider.Material.NormalTextureST={-1,1,0,0};++provider.Revision;
        Check(towardsMappedNormal>30&&render()[0]<towardsMappedNormal/5,"Mirrored normal-map UV transform did not preserve tangent handedness");
        sunObject->GetTransform()->SetLocalRotation({0,1,0,0});provider.Material.NormalTextureST={1,1,0,0};
        provider.NormalSRGB=true;++provider.Revision;render();Check(viewport->GetStatistics().DrawCalls==0&&viewport->GetLastError().find("Linear")!=std::string::npos,"sRGB normal map reached GPU without an actionable diagnostic");
        provider.NormalSRGB=false;provider.Material.NormalTexture={};provider.Material.NormalScale=1;
        for(int variant=0;variant<4;++variant){provider.UV=(variant&1)!=0;provider.VertexColor=(variant&2)!=0;++provider.Revision;Check(render()[0]>55,"Static Lit optional vertex layout failed");}
        auto* fillObject=scene->CreateGameObject("Fill");fillObject->GetTransform()->SetLocalRotation({0,1,0,0});
        auto* secondLight=fillObject->AddComponent<ILightComponent>();
        settings=secondLight->GetSettings();settings.Intensity=.0625f;secondLight->SetSettings(settings);
        Check(std::abs(render()[0]-int(white*1.25f))<3,"Multiple directional lights were not accumulated");
        std::vector<ILightComponent*> extraLights;
        for(int index=0;index<3;++index){auto* extraObject=scene->CreateGameObject("Extra directional");extraObject->GetTransform()->SetLocalRotation({0,1,0,0});auto* extra=extraObject->AddComponent<ILightComponent>();extra->SetIntensity(.0625f);extraLights.push_back(extra);}
        Check(std::abs(render()[0]-int(white*1.75f))<3&&viewport->GetLastError().find("four brightest")!=std::string::npos,
            "Directional-light limit silently overran uniforms or selected the wrong lights");
        // An excluded brighter light must not consume one of this object's slots.
        extraLights.back()->SetIntensity(20);extraLights.back()->SetCullingMask(1u<<31);
        Check(std::abs(render()[0]-int(white*1.75f))<3,"Light budget was consumed before per-object mask filtering");
        for(auto* extra:extraLights)extra->SetEnabled(false);
        secondLight->SetEnabled(false);
        // Stylization is opt-in and colors actual ambient illumination; it must
        // neither invent fill in an unlit scene nor change the zero-strength PBR path.
        light->SetEnabled(false);
        EnvironmentLightingSettings ambient;ambient.Mode=AmbientLightMode::Color;ambient.AmbientColor={.25f,.25f,.25f,1};
        Check(scene->SetEnvironmentLighting(ambient),"Cannot set stylization ambient fixture");
        const auto originalAmbient=render();
        provider.Material.Stylization=1;provider.Material.StylizedShadowTint={.4f,.6f,1,1};++provider.Revision;
        const auto tinted=render();
        Check(tinted[0]<originalAmbient[0]*.5f&&tinted[1]>tinted[0]&&std::abs(tinted[2]-originalAmbient[2])<2,
            "Stylized shadow tint did not modulate actual environment illumination");
        provider.Material.ColorSaturation=0;++provider.Revision;pixel=render();
        Check(std::abs(pixel[0]-pixel[1])<2&&std::abs(pixel[1]-pixel[2])<2&&pixel[0]>5,
            "Stylized material saturation did not reach the GPU");
        provider.Material.Stylization=0;provider.Material.ColorSaturation=7;provider.Material.StylizedShadowTint={0,0,0,1};++provider.Revision;
        Check(render()==originalAmbient,"Zero stylization changed the existing Lit result");
        provider.Material.Stylization=1.1f;++provider.Revision;render();
        Check(viewport->GetStatistics().DrawCalls==0&&viewport->GetLastError().find("Lit material")!=std::string::npos,
            "Out-of-range style parameter reached the GPU");
        provider.Material.Stylization=1;provider.Material.ColorSaturation=1;provider.Material.StylizedShadowTint={.4f,.6f,1,1};++provider.Revision;
        Check(scene->SetEnvironmentLighting({}),"Cannot clear stylization ambient fixture");
        pixel=render();Check(pixel[0]==0&&pixel[1]==0&&pixel[2]==0,"Stylized Lit fabricated light in a dark scene");
        light->SetEnabled(true);sunObject->GetTransform()->SetLocalRotation({0,.93969262f,0,.34202014f});
        provider.Material.SpecularHighlights=false;provider.Material.Stylization=0;++provider.Revision;
        const auto lambert=render();provider.Material.Stylization=1;++provider.Revision;
        Check(render()[0]>lambert[0]+5,"Stylized diffuse did not replace angular Lambert falloff with the soft light band");
        provider.Material.Stylization=0;provider.Material.SpecularHighlights=true;++provider.Revision;
        sunObject->GetTransform()->SetLocalRotation({0,1,0,0});

        light->SetEnabled(false);
        auto* localObject=scene->CreateGameObject("Local light");
        localObject->GetTransform()->SetLocalPosition({0,0,1});
        auto* local=localObject->AddComponent<ILightComponent>();
        auto localSettings=local->GetSettings();localSettings.Type=LightType::Point;localSettings.Range=4;localSettings.Intensity=.3f;
        Check(local->SetSettings(localSettings),"Cannot create Point light fixture");
        const int nearPoint=render()[0];Check(nearPoint>60,"Point light did not reach a receiver facing it");
        localObject->GetTransform()->SetLocalPosition({0,0,2});
        const int farPoint=render()[0];Check(farPoint>6&&farPoint<nearPoint/3,"Point light did not fade with distance");
        Check(local->SetRange(.5f)&&render()[0]==0,"Point lit geometry beyond its range");
        Check(local->SetRange(4)&&local->SetLightType(LightType::Spot)&&render()[0]==0,"Spot ignored its emission direction");
        localObject->GetTransform()->SetLocalRotation({0,1,0,0});
        Check(render()[0]==farPoint,"Spot cone centre did not match Point intensity");
        localObject->GetTransform()->SetLocalPosition({0,0,1});
        local->SetCullingMask(2);Check(render()[0]==0,"Spot ignored its layer mask");local->SetCullingMask(1);
        localObject->GetTransform()->SetLocalPosition({.8f,0,1});
        localObject->GetTransform()->SetLocalRotation({0,-.9436283f,0,.3310069f});
        auto* caster=scene->CreateGameObject("Spot caster");
        caster->GetTransform()->SetLocalPosition({.4f,0,.5f});caster->GetTransform()->SetLocalScale({.3f,.3f,.3f});
        caster->AddComponent<IMeshComponent>()->SetMesh({"0123456789abcdef0123456789abcdef",1});
        auto* casterRenderer=caster->AddComponent<IMeshRendererComponent>();
        casterRenderer->SetMaterials({{"0123456789abcdef0123456789abcdef",2}});
        view.MaxSpotShadowLights=1;view.MaxSpotShadowResolution=256;
        const auto unoccluded=render();Check(unoccluded[0]>20,"Off-axis spot fixture did not light its receiver");
        auto localShadow=local->GetShadows();localShadow.Enabled=true;localShadow.Soft=false;localShadow.Distance=10;
        Check(local->SetShadows(localShadow),"Cannot enable spot shadows");
        const auto occluded=render();
        Check(occluded[0]<unoccluded[0]/3&&viewport->GetStatistics().SpotShadowDrawCalls>=1&&
            viewport->GetStatistics().SpotShadowTilesUpdated==1,"Spot did not cast a depth-tested shadow (lit="+
            std::to_string(unoccluded[0])+", shadow="+std::to_string(occluded[0])+", draws="+
            std::to_string(viewport->GetStatistics().SpotShadowDrawCalls)+", updates="+
            std::to_string(viewport->GetStatistics().SpotShadowTilesUpdated)+")");
        Check(render()==occluded&&viewport->GetStatistics().SpotShadowTilesUpdated==0,"Unchanged spot shadow was redrawn");
        local->RequestShadowRefresh();render();
        Check(viewport->GetStatistics().SpotShadowTilesUpdated==1,"Spot shadow refresh did not redraw its tile");
        view.MaxSpotShadowLights=0;
        Check(render()==unoccluded&&viewport->GetStatistics().SpotShadowLights==0,"Zero spot shadow budget disabled direct light");
        view.MaxSpotShadowLights=1;
        auto shadowBudget=scene->GetEnvironmentLighting();shadowBudget.SpotShadows.MaxLights=0;
        Check(scene->SetEnvironmentLighting(shadowBudget)&&render()==unoccluded&&viewport->GetStatistics().SpotShadowLights==0,
            "Scene budget did not constrain the requested viewport spot shadows");
        shadowBudget.SpotShadows.MaxLights=1;
        Check(scene->SetEnvironmentLighting(shadowBudget)&&render()==occluded,"Reenabled scene budget did not restore spot shadow depth");
        casterRenderer->SetShadowCastingMode(ShadowCastingMode::Off);
        Check(render()==unoccluded,"Removed spot caster kept stale shadow depth");
        caster->SetActive(false);local->SetEnabled(false);light->SetEnabled(true);
        provider.Skin=true;provider.UV=true;++provider.Revision;auto* animator=object->AddComponent<IAnimatorComponent>();
        auto* bone=scene->CreateGameObject("Bone",object);Check(animator->SetNodeBindings({{"Bone",bone->GetInstanceID()}}),"Skin node binding failed");
        auto* skin=object->AddComponent<ISkinnedMeshRendererComponent>();Check(skin->SetAnimatorObjectID(object->GetInstanceID()),"Skin owner failed");
        Check(render()[0]>55,"Lit skinned vertex shader did not render");bone->GetTransform()->SetLocalPosition({1.5f,0,0});Check(render()[0]==0,"Lit vertex stage ignored skin palette");
        delete viewport;viewport=nullptr;delete runtime;runtime=nullptr;
        std::cout<<"PASS Lit GPU: directional and local attenuation, spot shadow atlas, emission, GGX, sRGB, derivative normals, optional layouts, multiple lights, skinning\n";return 0;
    }catch(const std::exception& failure){std::cerr<<"FAIL "<<failure.what()<<'\n';delete viewport;delete runtime;return 1;}
}
