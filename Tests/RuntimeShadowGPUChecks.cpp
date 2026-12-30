#include "TranslatedRenderChecks.h"
#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "RuntimeVegetationEffectsApi.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>

using namespace GRuntime;

namespace {
constexpr const char* Guid="0123456789abcdef0123456789abcdef";
void Check(bool condition,const std::string& message){if(!condition)throw std::runtime_error(message);}
void UInt(std::vector<std::uint8_t>& bytes,std::uint32_t value){
    for(unsigned shift=0;shift<32;shift+=8)bytes.push_back(std::uint8_t(value>>shift));
}
void Float(std::vector<std::uint8_t>& bytes,float value){
    std::uint32_t bits;std::memcpy(&bits,&value,sizeof(bits));UInt(bytes,bits);
}
class Provider final:public IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;
    float CubeHalfSize=.4f;
    std::uint64_t GetRevision()const override{return Revision;}
    bool LoadMesh(const ResourceReference& reference,MeshRenderData& data,std::string& error)override{
        data={};error.clear();data.VertexStride=24;
        const bool skinned=reference.LocalID==3||reference.LocalID==4||
            (reference.LocalID>=81&&reference.LocalID<=84);
        if(skinned) {
            data.VertexStride=56;
            data.BoneIndicesOffset=24;
            data.BoneWeightsOffset=40;
            data.Bones.push_back({"Bone",{}});
        }
        std::vector<Vector3> positions;std::vector<std::uint32_t> indices;
        if(reference.LocalID==1||reference.LocalID==3){
            // A camera-facing receiving plane. It fills the entire test target,
            // so background/sky changes cannot be mistaken for a shadow.
            positions={{-4,-4,0},{4,-4,0},{4,4,0},{-4,4,0}};indices={0,1,2,0,2,3};
            data.LocalBounds={{},{4,4,0}};
        }else if(reference.LocalID>=80&&reference.LocalID<=84) {
            // Two independent quads. 81 is the single-range reference. The
            // index gap in 83 would cast an extra triangle if bridged.
            for(float y:{-.6f,.6f}) {
                const auto i=static_cast<std::uint32_t>(positions.size());
                positions.insert(positions.end(),{{-.45f,y-.3f,0},{.45f,y-.3f,0},{.45f,y+.3f,0},{-.45f,y+.3f,0}});
                if(i&&reference.LocalID==83)indices.insert(indices.end(),{3,2,5});
                if(reference.LocalID!=81)data.Sections.push_back({std::uint32_t(indices.size()),6,i?1u:0u});
                indices.insert(indices.end(),{i,i+1,i+2,i,i+2,i+3});
            }
            if(reference.LocalID==84)std::swap(data.Sections[0],data.Sections[1]);
            data.LocalBounds={{},{.45f,.9f,0}};
        }else if(reference.LocalID==6) {
            data.VertexStride=48;data.ColorOffset=24;data.UVOffset=40;
            positions={{-.3f,-.3f,0},{.3f,-.3f,0},{.3f,.3f,0},{-.3f,.3f,0}};
            indices={0,1,2,0,2,3};
            data.LocalBounds={{},{.3f,.3f,0}};
        }else if(reference.LocalID==7||reference.LocalID==8) {
            // Mesh 7 has one section at the automatic LOD threshold. Mesh 8
            // has 128 sections to exercise mixed visibility with few objects.
            const unsigned side=reference.LocalID==7?32:8;
            for(unsigned y=0;y<=side;++y)for(unsigned x=0;x<=side;++x) {
                positions.push_back({float(x)/side-.5f,float(y)/side-.5f,0});
                if(x<side&&y<side) {
                    const auto i=y*(side+1)+x;
                    indices.insert(indices.end(),{i,i+1,i+side+2,i,i+side+2,i+side+1});
                }
            }
            if(reference.LocalID==8)for(unsigned i=0;i<indices.size();i+=3)data.Sections.push_back({i,3,0});
            data.LocalBounds={{},{.5f,.5f,0}};
        }else if(reference.LocalID==5){
            positions={{-.65f,-.65f,0},{.65f,-.65f,0},{.65f,.65f,0},{-.65f,.65f,0}};
            indices={0,1,2,0,2,3};
            data.LocalBounds={{},{.65f,.65f,0}};
        }else{
            const float h=CubeHalfSize;
            positions={{-h,-h,-h},{h,-h,-h},{h,h,-h},{-h,h,-h},
                {-h,-h,h},{h,-h,h},{h,h,h},{-h,h,h}};
            indices={4,5,6,4,6,7,1,0,3,1,3,2,5,1,2,5,2,6,
                0,4,7,0,7,3,7,6,2,7,2,3,0,1,5,0,5,4};
            data.LocalBounds={{},{h,h,h}};
        }
        data.VertexCount=static_cast<std::uint32_t>(positions.size());
        for(const auto position:positions){
            Float(data.Bytes,position.X);Float(data.Bytes,position.Y);Float(data.Bytes,position.Z);
            Float(data.Bytes,0);Float(data.Bytes,0);Float(data.Bytes,1);
            if(reference.LocalID==6) {
                for(float value:{1.f,1.f,1.f,.8f,position.X>0?1.f:0.f,position.Y>0?1.f:0.f})Float(data.Bytes,value);
            }
            if(skinned) {
                for(int influence=0;influence<4;++influence)UInt(data.Bytes,0);
                Float(data.Bytes,1);Float(data.Bytes,0);Float(data.Bytes,0);Float(data.Bytes,0);
            }
        }
        data.IndexOffset=data.Bytes.size();data.IndexCount=static_cast<std::uint32_t>(indices.size());
        for(const auto index:indices)UInt(data.Bytes,index);
        return true;
    }
    bool LoadTexture(const ResourceReference& reference,TextureRenderData& data,std::string& error)override{
        data={};data.Width=data.Height=1;data.Pixels={255,255,255,255};error.clear();
        if(reference.LocalID==20) {
            data.Width=2;data.Pixels={255,255,255,0,255,255,255,255};
            data.Sampler.MinFilter=data.Sampler.MagFilter=TextureFilter::Nearest;
        }
        return true;
    }
    bool LoadMaterial(const ResourceReference& reference,MaterialRenderData& data,std::string& error)override{
        data={};data.ShadingModel=MaterialShadingModel::Lit;data.BaseColor={.4f,.4f,.4f,1};
        if(reference.LocalID==11)data.BaseColor={.8f,.2f,.1f,1};
        if(reference.LocalID==12)data.DoubleSided=true;
        if(reference.LocalID==90)data.EnableGPUInstancing=false;
        if(reference.LocalID==21)data.ShadingModel=MaterialShadingModel::Preview;
        if(reference.LocalID>=13&&reference.LocalID<=17) {
            data.BaseColorTexture={Guid,20};data.BaseColor.A=.8f;data.DoubleSided=true;
            data.AlphaClip=reference.LocalID!=13;
            if(reference.LocalID==15)data.BaseColorTextureST={-1,1,1,0};
            if(reference.LocalID==16)data.AlphaCutoff=.7f;
            data.Billboard=reference.LocalID==17;
        }
        if(reference.LocalID==18||reference.LocalID==19) {
            data.AlphaClip=true;data.BaseColor.A=.8f;
            data.AlphaCutoff=reference.LocalID==18?.7f:.9f;
        }
        data.Roughness=1;data.SpecularHighlights=false;error.clear();return true;
    }
};
struct Frame {RenderStatistics Statistics;std::vector<std::uint8_t> Pixels;};
Frame Render(IRuntimeViewport& viewport,const RenderView& view){
    Check(viewport.Render(view),viewport.GetLastError());Frame frame;frame.Statistics=viewport.GetStatistics();
    std::string error;Check(viewport.ReadPixels(frame.Pixels,error),error);
    Check(frame.Pixels.size()==std::size_t(frame.Statistics.Width)*frame.Statistics.Height*4,"Unexpected shadow readback size");
    return frame;
}
unsigned Difference(const Frame& a,const Frame& b,int minimum=3){
    Check(a.Pixels.size()==b.Pixels.size(),"Different shadow target sizes");unsigned count=0;
    for(std::size_t offset=0;offset<a.Pixels.size();offset+=4){
        int difference=0;for(unsigned channel=0;channel<3;++channel)
            difference+=std::abs(int(a.Pixels[offset+channel])-int(b.Pixels[offset+channel]));
        if(difference>minimum)++count;
    }
    return count;
}
struct DarkRegion {unsigned Count=0;double CenterX=0;};
DarkRegion Darkened(const Frame& unshadowed,const Frame& shadowed){
    Check(unshadowed.Pixels.size()==shadowed.Pixels.size(),"Different shadow target sizes");DarkRegion result;
    for(std::size_t offset=0;offset<unshadowed.Pixels.size();offset+=4){
        int reference=0,actual=0;
        for(unsigned channel=0;channel<3;++channel){reference+=unshadowed.Pixels[offset+channel];actual+=shadowed.Pixels[offset+channel];}
        if(reference>30&&reference-actual>18){++result.Count;result.CenterX+=(offset/4)%unshadowed.Statistics.Width;}
    }
    if(result.Count)result.CenterX/=result.Count;return result;
}
void EffectiveShadow(const Frame& baseline,const Frame& actual,const char* operation){
    const auto dark=Darkened(baseline,actual);
    Check(dark.Count>100&&dark.Count<baseline.Statistics.Width*baseline.Statistics.Height/3,
        std::string(operation)+": expected a bounded, visibly darker shadow rather than no shadow/full-plane acne; dark pixels="+std::to_string(dark.Count));
}
IGameObject* MeshObject(IScene& scene,const char* name,std::uint64_t mesh){
    auto* object=scene.CreateGameObject(name);Check(object,"Cannot create shadow mesh object");
    auto* component=object->AddComponent<IMeshComponent>();Check(component,"Cannot create shadow mesh component");
    component->SetMesh({Guid,mesh});
    Check(object->AddComponent<IMeshRendererComponent>()->SetMaterials({{Guid,10}}),"Cannot bind shadow material");
    return object;
}
Quaternion Yaw(float degrees){const float half=DegreesToRadians(degrees)*.5f;return {0,std::sin(half),0,std::cos(half)};}

ISkinnedMeshRendererComponent* SkinShadowObject(IScene& scene,IGameObject& object) {
    auto* bone=scene.CreateGameObject("Bone",&object);
    auto* animator=object.AddComponent<IAnimatorComponent>();
    auto* skin=object.AddComponent<ISkinnedMeshRendererComponent>();
    Check(bone&&animator&&skin&&animator->SetNodeBindings({{"Bone",bone->GetInstanceID()}})&&
        skin->SetAnimatorObjectID(object.GetInstanceID()),"Cannot bind a skinned shadow fixture");
    return skin;
}

void CheckTwoSidedAndInstancedShadows(IScene& scene,IRuntimeViewport& viewport,const RenderView& view,
    IGameObject& receiver,IGameObject& caster) {
    auto* receivingRenderer=receiver.GetComponent<IMeshRendererComponent>();
    auto* castingRenderer=caster.GetComponent<IMeshRendererComponent>();
    receivingRenderer->SetReceiveShadows(true);
    caster.GetComponent<IMeshComponent>()->SetMesh({Guid,5});
    // Compare the shadow of an off-camera face so the caster's color cannot
    // be mistaken for a darker silhouette on the receiver.
    caster.GetTransform()->SetLocalPosition({2.7f,0,2.7f});
    Check(castingRenderer->SetShadowCastingMode(ShadowCastingMode::On),"Cannot restore single-sided shadow casting");
    const auto frontFacing=Render(viewport,view);
    caster.GetTransform()->SetLocalRotation(Yaw(180));
    const auto backFacing=Render(viewport,view);
    EffectiveShadow(backFacing,frontFacing,"Single-sided shadow winding");
    Check(castingRenderer->SetShadowCastingMode(ShadowCastingMode::TwoSided),"Cannot enable two-sided shadow casting");
    const auto twoSided=Render(viewport,view);
    EffectiveShadow(backFacing,twoSided,"Backface shadow with two-sided casting");
    Check(twoSided.Statistics.VisibleObjects==backFacing.Statistics.VisibleObjects,
        "TwoSided shadow mode changed camera visibility");

    receivingRenderer->SetVisible(false);
    caster.GetTransform()->SetLocalPosition({1.3f,0,1.4f});
    caster.GetTransform()->SetLocalScale({2.6f,1.7f,1});
    caster.GetTransform()->SetLocalRotation({});
    Check(castingRenderer->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),"Cannot hide instancing fixture caster from color");
    for(float x:{-.75f,.75f})for(float y:{-.55f,.55f}) {
        auto* instance=MeshObject(scene,"Identical receiving mesh",5);
        instance->GetTransform()->SetLocalPosition({x,y,0});
        instance->GetTransform()->SetLocalScale({.5f,.5f,1});
        auto* renderer=instance->GetComponent<IMeshRendererComponent>();
        Check(renderer->SetShadowCastingMode(ShadowCastingMode::Off),"Cannot disable receiver instance casting");
        renderer->SetReceiveShadows(x>0);
    }
    const auto instanced=Render(viewport,view);
    const auto centerRed=[&](float x,float y) {
        const auto width=instanced.Statistics.Width,height=instanced.Statistics.Height;
        const auto pixelX=static_cast<std::size_t>((.5f-x/4)*width);
        const auto pixelY=static_cast<std::size_t>((.5f-y/4)*height);
        return instanced.Pixels[(pixelY*width+pixelX)*4];
    };
    Check(instanced.Statistics.VisibleObjects==4&&instanced.Statistics.InstancedDrawCalls>0&&
        centerRed(-.75f,.55f)>centerRed(.75f,.55f)+30&&centerRed(-.75f,-.55f)>centerRed(.75f,-.55f)+30,
        "Identical mesh instances did not keep individual Receive Shadows settings");
    auto individual=view;individual.EnableGPUInstancing=false;
    Check(Difference(instanced,Render(viewport,individual))<16,"Instanced receive shadow results differ from individual draws");
}

void CheckObjectShadowControls(IGRuntime& runtime,IRuntimeViewport& viewport,bool skinned) {
    auto* scene=runtime.CreateScene(skinned?"Skinned shadow controls":"Rigid shadow controls");
    Check(scene,"Cannot create object shadow fixture");
    auto* receiver=MeshObject(*scene,"Receiving plane",skinned?3:1);
    auto* caster=MeshObject(*scene,"Casting cube",skinned?4:2);
    Check(caster->GetComponent<IMeshRendererComponent>()->SetMaterial(0,{Guid,11}),"Cannot tint the visible casting fixture");
    caster->GetTransform()->SetLocalPosition({1.3f,0,1.4f});
    Check(caster->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot mark shadow fixture static");
    auto* sunNode=scene->CreateGameObject("Sun");
    auto* sun=sunNode->AddComponent<ILightComponent>();
    Check(sun&&sunNode->GetTransform()->SetLocalRotation(Yaw(225)),"Cannot aim object shadow light");
    auto settings=sun->GetSettings();
    settings.Intensity=.5f;
    settings.Shadows.Resolution=512;
    settings.Shadows.CascadeCount=1;
    settings.Shadows.CacheStaticCasters=true;
    settings.Shadows.Soft=false;
    Check(sun->SetSettings(settings),"Cannot configure object shadow light");
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.Camera.Position={0,0,5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim object shadow camera");

    const auto run=[&](auto& receiverRenderer,auto& casterRenderer) {
        Check(receiverRenderer.GetReceiveShadows()&&casterRenderer.GetReceiveShadows()&&
            casterRenderer.GetShadowCastingMode()==ShadowCastingMode::On,"Unexpected object shadow defaults");
        Check(!casterRenderer.SetShadowCastingMode(static_cast<ShadowCastingMode>(255))&&
            casterRenderer.GetShadowCastingMode()==ShadowCastingMode::On,"An invalid cast mode changed the renderer");
        Check(receiverRenderer.SetShadowCastingMode(ShadowCastingMode::Off),"Cannot disable receiver casting");
        casterRenderer.SetReceiveShadows(false);
        const auto unshadowed=Render(viewport,view);
        Check(unshadowed.Statistics.VisibleObjects==2,"Shadow fixtures must both be visible to the camera");
        settings.Shadows.Enabled=true;
        Check(sun->SetShadows(settings.Shadows),"Cannot enable object shadow light");
        const auto shadowed=Render(viewport,view);
        EffectiveShadow(unshadowed,shadowed,"Per-object casting");
        Check(skinned?shadowed.Statistics.DynamicShadowDrawCalls>0:shadowed.Statistics.StaticShadowDrawCalls>0,
            "Caster was not drawn into the expected shadow layer");

        receiverRenderer.SetReceiveShadows(false);
        const auto disabledReceive=Render(viewport,view);
        Check(!receiverRenderer.GetReceiveShadows()&&Difference(disabledReceive,unshadowed)<16,
            "Receive Shadows off suppressed direct light or retained cast shadows");
        if(!skinned)Check(disabledReceive.Statistics.StaticShadowMapUpdates==0,
            "Changing Receive Shadows redrew the static shadow map");
        receiverRenderer.SetReceiveShadows(true);
        Check(Difference(shadowed,Render(viewport,view))<16,"Restoring Receive Shadows did not restore the silhouette");

        Check(casterRenderer.SetShadowCastingMode(ShadowCastingMode::Off),"Cannot disable object casting");
        const auto disabledCast=Render(viewport,view);
        Check(disabledCast.Statistics.VisibleObjects==2&&disabledCast.Statistics.ShadowDrawCalls==0&&
            Difference(disabledCast,unshadowed)<16,"Cast Shadows off hid color geometry or retained depth in the cache");

        Check(casterRenderer.SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),"Cannot enable Shadows Only");
        const auto shadowOnly=Render(viewport,view);
        Check(shadowOnly.Statistics.VisibleObjects==1&&shadowOnly.Statistics.ShadowDrawCalls>0,
            "Shadows Only did not separate camera color from shadow depth");
        if(!skinned) {
            Check(caster->SetParent(nullptr,false),"Cannot detach a static shadow caster");
            const auto absent=Render(viewport,view);
            Check(!absent.Statistics.ShadowDrawCalls,"Detached caster retained cached depth");
            Check(scene->AddChild(caster,false),"Cannot attach a configured static caster");
            const auto inserted=Render(viewport,view);
            Check(!inserted.Statistics.SceneSnapshotRebuilds&&inserted.Statistics.ShadowDrawCalls&&
                  Difference(shadowOnly,inserted)<16,"Inserting a static caster left stale depth or rebuilt the world");
            caster->SetActive(false);
            Check(Difference(absent,Render(viewport,view))<16,"Hidden static caster left stale depth");
            caster->SetActive(true);
            Check(Difference(shadowOnly,Render(viewport,view))<16,"Restored static caster lost shadow depth");
        }
        SceneRaycastHit hit;
        Check(viewport.Raycast(scene,{{1.3f,0,5},{0,0,-1}},hit)&&hit.ObjectID==receiver->GetInstanceID(),
            "Shadows Only occluded camera picking");
        auto* meshRenderer=caster->GetComponent<IMeshRendererComponent>();
        meshRenderer->SetVisible(false);
        const auto hiddenCaster=Render(viewport,view);
        Check(hiddenCaster.Statistics.VisibleObjects==1&&hiddenCaster.Statistics.ShadowDrawCalls==0,
            "Disabling the renderer left its Shadows Only depth active");
        meshRenderer->SetVisible(true);
        Check(Difference(shadowOnly,Render(viewport,view))<16,"Restoring renderer visibility did not restore the silhouette");
        receiverRenderer.SetReceiveShadows(false);
        const auto invisibleCaster=Render(viewport,view);
        EffectiveShadow(invisibleCaster,shadowOnly,"Shadows Only silhouette");
        Check(invisibleCaster.Statistics.VisibleObjects==1&&Difference(invisibleCaster,unshadowed)>100,
            "Shadows Only left caster pixels in the color target");
        Check(casterRenderer.SetShadowCastingMode(ShadowCastingMode::On),"Cannot restore ordinary casting");
        const auto normalAgain=Render(viewport,view);
        Check(normalAgain.Statistics.VisibleObjects==2&&Difference(normalAgain,unshadowed)<16,
            "Restoring ordinary casting did not restore camera pixels");
        if(!skinned)Check(normalAgain.Statistics.StaticShadowMapUpdates==0,
            "Changing only camera visibility redrew identical static shadow depth");
        // No UV or vertex colors: the material alpha alone controls the
        // ordinary and skinned masked depth variants.
        Check(casterRenderer.SetShadowCastingMode(ShadowCastingMode::ShadowsOnly)&&
              meshRenderer->SetMaterial(0,{Guid,18}),"Cannot assign untextured alpha caster");
        receiverRenderer.SetReceiveShadows(true);
        Check(Difference(Render(viewport,view),shadowOnly)<16,"Untextured cutout discarded the full caster");
        Check(meshRenderer->SetMaterial(0,{Guid,19}),"Cannot raise alpha threshold");
        Check(Difference(Render(viewport,view),invisibleCaster)<16,"Untextured cutout ignored material alpha");
        Check(meshRenderer->SetMaterial(0,{Guid,11})&&casterRenderer.SetShadowCastingMode(ShadowCastingMode::On),
              "Cannot restore ordinary caster");
        receiverRenderer.SetReceiveShadows(false);
    };
    if(skinned) {
        auto* receiverSkin=SkinShadowObject(*scene,*receiver);
        auto* casterSkin=SkinShadowObject(*scene,*caster);
        run(*receiverSkin,*casterSkin);
        Check(!receiver->GetComponent<IMeshRendererComponent>()->GetReceiveShadows()&&
            caster->GetComponent<IMeshRendererComponent>()->GetShadowCastingMode()==ShadowCastingMode::On,
            "SkinnedMeshRenderer shadow controls did not update the shared renderer settings");
    } else {
        run(*receiver->GetComponent<IMeshRendererComponent>(),*caster->GetComponent<IMeshRendererComponent>());
        CheckTwoSidedAndInstancedShadows(*scene,viewport,view,*receiver,*caster);
    }
}

void CheckOpaqueShadowRanges(IGRuntime& runtime,IRuntimeViewport& viewport) {
    constexpr unsigned contiguousDraws=1;
    auto* scene=runtime.CreateScene("Contiguous depth ranges");
    auto* receiver=MeshObject(*scene,"Receiver",1);
    Check(receiver->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::Off),
          "Disable receiver shadows");
    auto* node=scene->CreateGameObject("Sun");
    auto* sun=node->AddComponent<ILightComponent>();
    Check(node->GetTransform()->SetLocalRotation(Yaw(225)),"Aim depth range light");
    auto settings=sun->GetSettings();
    settings.Shadows.Enabled=true;settings.Shadows.Distance=20;settings.Shadows.Resolution=512;
    settings.Shadows.CascadeCount=1;settings.Shadows.Soft=false;
    Check(sun->SetSettings(settings),"Enable depth range light");
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.Camera.Position={0,0,5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;view.Camera.Projection.FarPlane=30;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Aim depth range camera");
    const auto sample=[&](unsigned expected,const char* label) {
        sun->RequestShadowRefresh();
        auto frame=Render(viewport,view);
        Check(frame.Statistics.ShadowDrawCalls==expected,std::string(label)+" expected "+std::to_string(expected)+
              " depth draws, got "+std::to_string(frame.Statistics.ShadowDrawCalls));
        return frame;
    };
    const auto add=[&](std::uint64_t id,float x) {
        auto* caster=MeshObject(*scene,"Two strips",id);
        caster->GetTransform()->SetLocalPosition({x,0,1.3f});
        auto* renderer=caster->GetComponent<IMeshRendererComponent>();
        Check(renderer->SetMaterials({{Guid,10},{Guid,11}})&&renderer->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),
              "Set depth range materials");
        if(id!=80)SkinShadowObject(*scene,*caster);
        return caster;
    };
    const auto clear=Render(viewport,view);
    auto* object=add(81,1.3f);
    auto* mesh=object->GetComponent<IMeshComponent>();
    auto* renderer=object->GetComponent<IMeshRendererComponent>();
    const auto reference=sample(1,"Single section");
    EffectiveShadow(clear,reference,"Depth reference");
    for(auto id:{82u,83u,84u}) {
        mesh->SetMesh({Guid,id});
        Check(sample(id==82?contiguousDraws:2,"Index range").Pixels==reference.Pixels,
              "Gap, reversed order or contiguous range changed pixels");
    }
    mesh->SetMesh({Guid,82});
    for(auto id:{12u,18u,90u}) {
        Check(renderer->SetMaterial(1,{Guid,id}),"Select material boundary");
        Check(sample(2,"Material boundary").Pixels==reference.Pixels,"Sidedness, alpha or instancing changed pixels");
    }
    Check(renderer->SetMaterial(1,{Guid,19}),"Clip second range");
    const auto clipped=sample(2,"Alpha mask");
    Check(Difference(clipped,reference)>100&&Difference(clear,clipped)>100,"Alpha mask lost one of its silhouettes");
    Check(renderer->SetMaterial(1,{Guid,11}),"Reset range materials");
    auto* second=add(82,2.5f);
    const auto grouped=sample(contiguousDraws,"Two skins");
    Check(Difference(grouped,reference)>100,"Second shadow missing");
    view.EnableGPUInstancing=false;
    Check(sample(contiguousDraws*2,"Individual skins").Pixels==grouped.Pixels,"Skin batching changed shadows");
    Check(scene->DestroyGameObject(object)&&scene->DestroyGameObject(second),"Retire skinned casters");
    auto* rigid=add(80,1.3f);
    Check(sample(contiguousDraws,"Rigid without instancing").Pixels==reference.Pixels,"Rigid range changed shadows");
    view.EnableGPUInstancing=true;
    Check(sample(2,"Rigid singleton").Pixels==reference.Pixels,"Rigid vertex paths changed shadows");
    Check(rigid->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Set static caster");
    settings.Shadows.CacheStaticCasters=true;
    Check(sun->SetSettings(settings),"Enable static cache");
    view.EnableGPUInstancing=false;
    const auto layered=sample(2,"Static layer");
    Check(!Render(viewport,view).Statistics.ShadowMapUpdates,"Static cache failed to settle");
    rigid->GetTransform()->SetLocalPosition({2.2f,0,1.3f});
    const auto moved=Render(viewport,view);
    Check(moved.Statistics.StaticShadowMapUpdates&&Difference(moved,layered)>100,"Stale static depth after movement");
}

void CheckMixedCasterVisibility(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("Mixed caster visibility");
    auto* receiver=MeshObject(*scene,"Receiver",1);
    Check(receiver->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::Off),
          "Cannot disable receiver shadow");
    const auto addPair=[&](std::uint64_t mesh,float x,std::uint8_t layer) {
        auto* object=MeshObject(*scene,"Ordinary caster",mesh);
        auto* host=scene->CreateGameObject("Plant caster");
        Check(object->SetLayer(layer)&&host->SetLayer(layer)&&
              object->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),
              "Cannot configure mixed casters");
        object->GetTransform()->SetLocalPosition({x,0,1.3});
        host->GetTransform()->SetLocalPosition({x+1.5f,0,1.3});
        TerrainVegetationData data;data.Source={Guid,30};data.Instances={{1,{}}};
        auto& part=data.Parts.emplace_back();
        part.Mesh={Guid,mesh};part.Materials={{Guid,10}};part.Casting=ShadowCastingMode::ShadowsOnly;
        std::string error;
        auto* group=host->AddComponent<ITerrainVegetationComponent>();
        Check(group&&group->SetData(data,error),error);
    };
    // Include the extra 2048 sections per stream only in the second light
    // mask. All are outside the atlas. The two real shadows occupy the tail.
    for(unsigned i=0;i<16;++i)addPair(8,500.f+i,1);
    addPair(2,.55f,0);
    auto* node=scene->CreateGameObject("Sun");
    auto* sun=node->AddComponent<ILightComponent>();
    Check(node->GetTransform()->SetLocalRotation(Yaw(225)),"Cannot aim mixed caster light");
    auto settings=sun->GetSettings();
    settings.Shadows.Enabled=true;settings.Shadows.Resolution=512;settings.Shadows.Distance=20;
    settings.Shadows.CascadeCount=1;settings.Shadows.Soft=false;
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.Camera.Position={0,0,5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;view.Camera.Projection.FarPlane=30;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim mixed caster camera");
    const auto sample=[&](unsigned mask) {
        settings.CullingMask=mask;
        Check(sun->SetSettings(settings),"Cannot select caster layers");
        const auto frame=Render(viewport,view);
        Check(frame.Statistics.ShadowMapUpdates==1&&frame.Statistics.ShadowDrawCalls==2,
              "Mixed visibility dropped a caster or kept a rejected section");
        return frame.Pixels;
    };
    const auto reference=sample(1);
    Check(sample(3)==reference,"Combined shadow marking changed the serial image");
    const auto idle=Render(viewport,view);
    Check(!idle.Statistics.ShadowMapUpdates&&idle.Pixels==reference,"Mixed shadow map failed to cache");
    Check(sample(1)==reference,"Returning to serial marking retained mixed shadow data");
}

void CheckFadingShadows(IRuntimeViewport& viewport,RenderView view,ITerrainVegetationComponent& group,bool spot) {
    std::string error;
    view.Camera.Projection.FarPlane=144;
    view.ReuseShadowsWhileNavigating=true;
    TerrainVegetationData data;data.Source={Guid,30};
    Mat4 pose;pose(2,3)=1;
    data.Instances.push_back({1,pose});
    TerrainVegetationPart nearPart;nearPart.Casting=ShadowCastingMode::ShadowsOnly;
    nearPart.Mesh={Guid,6};
    auto farPart=nearPart;
    nearPart.MaxDistance=60;
    farPart.MinDistance=60;
    farPart.Materials={{Guid,16}}; // Fully clipped, so only the outgoing section is measured.
    data.Parts={nearPart,farPart};
    Check(group.SetData(data,error),error);
    const auto draws=[spot](const Frame& frame) {
        return spot?frame.Statistics.SpotShadowDrawCalls:frame.Statistics.StaticShadowDrawCalls;
    };
    const auto at=[&](float distance,unsigned expectedDraws) {
        view.Camera.Position={0,0,distance+1};
        Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim LOD shadow camera");
        const auto frame=Render(viewport,view);
        Check(draws(frame)==expectedDraws,"Wrong LOD shadow draw count at "+std::to_string(distance)+
            " m: got "+std::to_string(draws(frame))+", expected "+std::to_string(expectedDraws));
        const auto cached=Render(viewport,view);
        Check(draws(cached)==0&&Difference(frame,cached)==0,"LOD shadow cache changed on a stationary frame");
        return frame;
    };
    const auto clear=at(63,1);
    const auto count=[&](const Frame& frame){return Darkened(clear,frame).Count;};
    const auto full=at(57,1);
    const auto total=count(full),a=count(at(59,2)),b=count(at(60,2)),c=count(at(61,2));
    std::cout<<(spot?"Spot":"Directional")<<" authored LOD shadow pixels "<<total<<'/'<<a<<'/'<<b<<'/'<<c<<"\n";
    Check(total>500&&std::abs(a-.75*total)<.12*total&&std::abs(b-.50*total)<.12*total&&
        std::abs(c-.25*total)<.12*total,"Single unassigned caster lost its graded LOD shadow");
    data.Parts[0].Materials={{Guid,21}};
    Check(group.SetData(data,error),error);
    Check(std::abs(count(at(60,2))-.5*total)<.12*total,"Preview material skipped the shadow fade");
    // Same mesh and state, complementary per-instance codes in a single draw.
    data.Parts[1].Materials={{Guid,21}};
    Check(group.SetData(data,error),error);
    Check(Difference(full,at(60,1))<16,"Merged complementary LODs left holes in the shadow");

    nearPart.Mesh={Guid,7};nearPart.MaxDistance=0;nearPart.Materials={{Guid,12}};
    data.Parts={nearPart};
    Check(group.SetData(data,error),error);
    const auto source=count(at(57,1)),first=count(at(60,2)),middle=count(at(63,1));
    const auto second=count(at(80,2)),distant=count(at(83,1));
    std::cout<<(spot?"Spot":"Directional")<<" automatic LOD shadow pixels "<<source<<'/'<<first<<'/'
             <<middle<<'/'<<second<<'/'<<distant<<"\n";
    Check(source>1000&&middle>500&&distant>500&&std::abs(first-.5*(source+middle))<.12*source&&
        std::abs(second-.5*(middle+distant))<.12*source,"Automatic shadow LODs did not contribute complementary coverage");
    Check(viewport.Resize(256,256,error),error);
}

void CheckVegetationEffectShadows(IRuntimeViewport& viewport,RenderView view,ITerrainVegetationComponent& group,bool spot) {
    auto* effects=dynamic_cast<IVegetationEffectsView*>(&viewport);
    Check(effects,"Missing vegetation effect controls");
    const auto original=effects->GetVegetationEffects();
    auto settings=original;
    settings.UseFixedTime=true;
    view.Camera.Projection.FarPlane=144;
    view.ReuseShadowsWhileNavigating=true;
    const auto aim=[&](double z) {
        view.Camera.Position={0,0,z};
        Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim foliage effects camera");
    };
    const auto draws=[spot](const Frame& frame) {
        return spot?frame.Statistics.SpotShadowDrawCalls:frame.Statistics.StaticShadowDrawCalls;
    };
    const auto capture=[&](unsigned expected) {
        const auto frame=Render(viewport,view);
        Check(draws(frame)==expected,"Wind or distance AA reused incorrect shadow batches");
        const auto cached=Render(viewport,view);
        Check(draws(cached)==0&&Difference(frame,cached)==0,"Fixed-time vegetation shadow did not reuse its cache");
        return frame;
    };
    TerrainVegetationData data;data.Source={Guid,30};
    Mat4 pose;pose(1,1)=2;pose(2,3)=1;
    data.Instances.push_back({1,pose});
    TerrainVegetationPart part;part.Mesh={Guid,6};part.Casting=ShadowCastingMode::ShadowsOnly;
    const auto bind=[&](std::uint64_t id) {
        part.Materials={{Guid,id}};
        data.Parts={part};
        std::string error;
        Check(group.SetData(data,error),error);
    };
    const auto label=spot?"Spot":"Directional";
    aim(13);
    bind(14);
    const auto opaqueTexels=capture(1);
    bind(16);
    const auto clear=capture(1);
    aim(5);
    settings.DistanceAAStart=6;settings.DistanceAAEnd=10;settings.DistanceAAStrength=1;
    Check(effects->SetVegetationEffects(settings),"Cannot enable shadow distance AA");
    Check(Difference(capture(1),clear)==0,"Distance AA changed the near cutout shadow");
    aim(13);
    const auto filtered=Darkened(clear,capture(1)).Count,total=Darkened(clear,opaqueTexels).Count;
    std::cout<<label<<" distance AA shadow pixels "<<filtered<<'/'<<total<<"\n";
    // Alpha .64, threshold .7 and a full-strength interval [.4,1] give 40%.
    Check(total>500&&std::abs(filtered-.4*total)<.10*total,"Distant shadow did not filter alpha coverage");
    aim(5);
    Check(Difference(capture(1),clear)==0,"Returning to the near camera retained distance-filtered depth");

    // The same mesh and material on an ordinary renderer must not share a
    // wind uniform with the plant. Keep its projection on the left of the image.
    auto* prop=MeshObject(*view.Scene,"Still foliage reference",6);
    auto* renderer=prop->GetComponent<IMeshRendererComponent>();
    prop->GetTransform()->SetLocalPosition({.95,0,1});
    Check(prop->SetStaticFlags(StaticFlags::ShadowCasterStatic)&&
          renderer->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),"Cannot configure still foliage reference");
    settings.DistanceAAStrength=0;
    for(std::uint64_t id:{13u,14u}) {
        bind(id);
        Check(renderer->SetMaterial(0,{Guid,id}),"Cannot bind still foliage material");
        const auto wind=[&](float strength,double time) {
            settings.WindStrength=strength;settings.FixedTimeSeconds=time;
            Check(effects->SetVegetationEffects(settings),"Cannot configure shadow wind");
            return capture(2);
        };
        const auto still=wind(0,0),forward=wind(.6f,.25),backward=wind(.6f,.75);
        const auto displaced=Difference(still,forward),reversed=Difference(forward,backward);
        std::cout<<label<<(id==13?" opaque":" masked")<<" wind shadow changed pixels "<<displaced<<'/'<<reversed<<"\n";
        Check(displaced>200&&reversed>200,"Fixed-time wind did not displace the vegetation shadow");
        const auto width=still.Statistics.Width;
        const auto leftBytes=(width/4)*4;
        unsigned referenceRows=0;
        for(unsigned y=0;y<still.Statistics.Height;++y) {
            const auto row=std::size_t(y)*width*4;
            if(std::memcmp(still.Pixels.data()+row,clear.Pixels.data()+row,leftBytes)!=0)++referenceRows;
            Check(std::memcmp(still.Pixels.data()+row,forward.Pixels.data()+row,leftBytes)==0&&
                  std::memcmp(still.Pixels.data()+row,backward.Pixels.data()+row,leftBytes)==0,
                  "Wind displaced an ordinary renderer's shadow");
        }
        Check(referenceRows>10,"Still shadow reference missed the measured region");
    }
    renderer->SetVisible(false);
    Check(effects->SetVegetationEffects(original),"Cannot restore vegetation settings");
}

void CheckMaskedVegetationShadows(IGRuntime& runtime,IRuntimeViewport& viewport,bool spot) {
    auto* scene=runtime.CreateScene(spot?"Spot foliage mask":"Directional foliage mask");
    Check(scene,"Cannot create foliage shadow fixture");
    auto* receiver=MeshObject(*scene,"Shadow receiver",1);
    Check(receiver->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::Off),
        "Cannot disable receiver shadows");
    auto* node=scene->CreateGameObject("Foliage cards");
    Check(node&&node->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot create static foliage");
    auto* group=node->AddComponent<ITerrainVegetationComponent>();
    Check(group,"Cannot bind foliage");
    TerrainVegetationData data;data.Source={Guid,30};
    TerrainVegetationPart part;part.Mesh={Guid,6};part.Casting=ShadowCastingMode::ShadowsOnly;
    for(float y:{-.46f,.46f}) {
        Mat4 pose;pose(1,3)=y;pose(2,3)=1;
        data.Instances.push_back({std::uint64_t(data.Instances.size()+1),pose});
    }
    auto* lightNode=scene->CreateGameObject("Foliage light");
    auto* light=lightNode->AddComponent<ILightComponent>();
    Check(light&&lightNode->GetTransform()->SetLocalRotation(Yaw(180)),"Cannot aim foliage light");
    if(spot)lightNode->GetTransform()->SetLocalPosition({0,0,4});
    auto settings=light->GetSettings();
    settings.Type=spot?LightType::Spot:LightType::Directional;
    settings.Intensity=spot?12.f:.5f;settings.Range=12;
    settings.Shadows.Enabled=true;settings.Shadows.CacheStaticCasters=true;
    settings.Shadows.Resolution=512;settings.Shadows.Distance=16;
    settings.Shadows.CascadeCount=1;settings.Shadows.Soft=false;
    Check(light->SetSettings(settings),"Cannot configure foliage light");
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.Camera.Position={0,0,5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;view.Camera.Projection.FarPlane=20;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim foliage camera");
    const auto baseline=Render(viewport,view);
    const auto draws=[spot](const Frame& frame) {
        return spot?frame.Statistics.SpotShadowDrawCalls:frame.Statistics.StaticShadowDrawCalls;
    };
    const auto capture=[&](std::initializer_list<std::uint64_t> materials) {
        data.Parts.clear();
        for(auto id:materials) {
            part.Materials={{Guid,id}};
            data.Parts.push_back(part);
        }
        std::string error;
        const auto accepted=group->SetData(data,error);
        Check(accepted,error);
        const auto frame=Render(viewport,view);
        Check(frame.Statistics.VisibleObjects==1&&draws(frame)==materials.size(),
            "Foliage shadow batch count or camera visibility mismatch");
        const auto cached=Render(viewport,view);
        Check(draws(cached)==0&&Difference(frame,cached)==0,"Static cutout did not reuse its depth cache");
        return frame;
    };
    const auto full=capture({13});
    const auto left=capture({14});
    const auto right=capture({15});
    const auto opaque=Darkened(baseline,full),a=Darkened(baseline,left),b=Darkened(baseline,right);
    Check(opaque.Count>400&&a.Count>opaque.Count*.4&&a.Count<opaque.Count*.6&&
          b.Count>opaque.Count*.4&&b.Count<opaque.Count*.6&&a.CenterX+8<b.CenterX,
          "Foliage mask did not follow texture alpha and mirrored UVs");
    Check(Difference(capture({14,15}),full)<16,"Distinct masks on identical meshes merged into one depth batch");
    // Both material and vertex alpha are .8. A cutoff of .7 must reject
    // even the opaque texel (.8*.8=.64), including after a cached atlas.
    Check(Difference(capture({16}),baseline)<16,"Shadow ignored tint, vertex alpha or cutoff");
    Check(Difference(capture({17}),left)<16,"Front-facing billboard lost its masked shadow");
    view.ReuseShadowsWhileNavigating=true;
    std::string error;
    // Avoid a 2:1 sampling ratio between the receiver and the atlas, which
    // would repeatedly sample only one parity of the 8x8 coverage pattern.
    Check(viewport.Resize(377,377,error),error);
    const auto turn=[&](double x,double z) {
        view.Camera.Position={x,0,z};
        Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot turn foliage camera");
    };
    turn(3,4); // The card origins are at z=1, so the horizontal angle is 45 degrees.
    const auto halfway=Render(viewport,view);
    Check(draws(halfway)==1,"Billboard angle change retained the fully opaque mask");
    const auto empty=capture({16});
    const auto complete=Darkened(empty,capture({14})).Count,partial=Darkened(empty,halfway).Count;
    std::cout<<(spot?"Spot":"Directional")<<" 45-degree billboard shadow pixels "<<partial<<'/'<<complete<<"\n";
    Check(complete>500&&std::abs(partial-.5*complete)<.12*complete,"Billboard failed to blend at 45 degrees");
    Check(Difference(halfway,capture({17}))<16,"Cached billboard differs from a freshly rebuilt shadow");
    turn(5,4);
    const auto side=Render(viewport,view);
    Check(draws(side)==1,"View-dependent billboard reused the old shadow");
    settings.Shadows.Enabled=false;
    Check(light->SetShadows(settings.Shadows),"Cannot turn off foliage shadows");
    Check(Difference(side,Render(viewport,view))<16,"Side-on billboard kept casting its previous shadow");
    turn(5,1);
    const auto perpendicular=Render(viewport,view);
    settings.Shadows.Enabled=true;
    Check(light->SetShadows(settings.Shadows),"Cannot enable perpendicular foliage shadows");
    const auto edge=Render(viewport,view);
    Check(draws(edge)==1&&Difference(perpendicular,edge)<16,"Billboard kept casting at 90 degrees");
    std::cout<<(spot?"Spot":"Directional")<<" foliage shadow pixels full="<<opaque.Count
             <<" masked="<<a.Count<<" mirrored="<<b.Count<<"\n";
    // Resolve the fractional threshold over several 8x8 periods. Extending
    // the directional cascade to 128 metres leaves only a few texels across
    // this 30 cm alpha strip, independently of the receiver resolution.
    CheckVegetationEffectShadows(viewport,view,*group,spot);
    settings.Shadows.Distance=128;
    Check(light->SetShadows(settings.Shadows),"Cannot extend shadows to automatic LOD boundaries");
    CheckFadingShadows(viewport,view,*group,spot);
    Check(runtime.DestroyScene(scene),"Could not release foliage shadow scene");
}

void CheckSkinnedShadowInstancing(IGRuntime& runtime,IRuntimeViewport& viewport,bool spot) {
    auto* scene=runtime.CreateScene(spot?"Instanced spot skin shadows":"Instanced directional skin shadows");
    Check(scene,"Cannot create skinned shadow instancing scene");
    auto* receiver=MeshObject(*scene,"Receiving plane",1);
    Check(receiver->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::Off),
        "Cannot disable receiver casting in skinned instancing fixture");
    std::array<IGameObject*,2> bones{};
    ISkinnedMeshRendererComponent* streamedSkin=nullptr;
    for(std::size_t index=0;index<bones.size();++index) {
        auto* caster=MeshObject(*scene,"Skinned shadow instance",4);
        caster->GetTransform()->SetLocalPosition({0,0,1});
        streamedSkin=SkinShadowObject(*scene,*caster);
        Check(streamedSkin->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),
            "Cannot hide the skinned shadow instance from color rendering");
        bones[index]=caster->GetChild(0);
        bones[index]->GetTransform()->SetLocalPosition({0,index==0?-.68f:.68f,0});
    }
    auto* lightObject=scene->CreateGameObject("Instanced shadow light");
    auto* light=lightObject->AddComponent<ILightComponent>();
    Check(light&&lightObject->GetTransform()->SetLocalRotation(Yaw(180)),"Cannot aim skin shadow light");
    auto settings=light->GetSettings();
    settings.Intensity=spot?12.f:.5f;
    settings.Type=spot?LightType::Spot:LightType::Directional;
    settings.Range=12;
    settings.Shadows.Distance=16;
    settings.Shadows.CascadeCount=1;
    settings.Shadows.Resolution=512;
    settings.Shadows.Soft=false;
    settings.Shadows.CacheStaticCasters=true;
    if(spot)lightObject->GetTransform()->SetLocalPosition({0,0,4});
    Check(light->SetSettings(settings),"Cannot configure skin shadow light");

    RenderView view;view.Scene=scene;view.DrawGrid=false;view.Camera.Position={0,0,5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;view.Camera.Projection.FarPlane=20;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim skin shadow camera");
    const auto base=Render(viewport,view);
    settings.Shadows.Enabled=true;
    Check(light->SetShadows(settings.Shadows),"Cannot enable skinned shadows");
    const auto instance=Render(viewport,view);
    const auto draws=[spot](const Frame& frame) {
        return spot?frame.Statistics.SpotShadowDrawCalls:frame.Statistics.DynamicShadowDrawCalls;
    };
    Check(instance.Statistics.VisibleObjects==1,"Shadow-only skinned instances leaked into the color pass");
    EffectiveShadow(base,instance,"Skinned instance shadows");
    Check(draws(instance)==1,"Same-mesh skinned casters did not share a depth batch");

    view.EnableGPUInstancing=false;
    light->RequestShadowRefresh();
    const auto individual=Render(viewport,view);
    Check(draws(individual)==2&&Difference(instance,individual)<16,
        "Instanced depth disagrees with individual draws for distinct skeletal poses");
    bones[0]->Parent()->SetActive(false);
    light->RequestShadowRefresh();
    const auto uniformSingle=Render(viewport,view);
    view.EnableGPUInstancing=true;
    light->RequestShadowRefresh();
    const auto residentSingle=Render(viewport,view);
    Check(draws(uniformSingle)==1&&draws(residentSingle)==1&&Difference(uniformSingle,residentSingle)<16,
        "A lone skinned shadow caster did not read its own palette slot");
    EffectiveShadow(base,residentSingle,"Single resident skin shadow");
    bones[0]->Parent()->SetActive(true);
    bones[1]->GetTransform()->SetLocalPosition({.85f,.68f,0});
    const auto moved=Render(viewport,view);
    Check(draws(moved)==1&&Difference(instance,moved)>100,"Changing one bone did not update the skinned shadow batch");

    Mat4 streamedPose;
    streamedPose(0,3)=-.85f;streamedPose(1,3)=.68f;
    Check(streamedSkin->SetSkinPose(std::span(&streamedPose,1)),"Cannot submit a streamed shadow pose");
    const auto streamed=Render(viewport,view);
    Check(draws(streamed)==1&&Difference(moved,streamed)>100&&streamed.Statistics.SceneSnapshotRebuilds==0,
        "An in-place streamed skin pose left the cached shadow stale");
    for(auto* bone:bones)
        Check(bone->Parent()->GetComponent<IMeshRendererComponent>()->SetMaterial(0,{Guid,19}),
            "Cannot mask instanced skinned casters");
    const auto cleared=Render(viewport,view);
    Check(draws(cleared)==1&&Difference(base,cleared)<16,"Masked skinned instances retained solid shadows");
    runtime.DestroyScene(scene);
}

void CheckScrollingShadows(IGRuntime& runtime,IRuntimeViewport& viewport,Provider& provider,
    ShadowFilterQuality quality) {
    struct OwnedViewport { IRuntimeViewport* Pointer; ~OwnedViewport(){delete Pointer;} };
    std::string error;
    Check(viewport.Resize(256,256,error),error);
    provider.CubeHalfSize=.28f;
    ++provider.Revision;
    auto* scene=runtime.CreateScene("Scrolling directional shadow GPU checks");
    Check(scene,"Cannot create scrolling shadow scene");
    auto* receiver=MeshObject(*scene,"Scrolling shadow receiver",1);
    receiver->GetTransform()->SetLocalScale({5,5,1});
    Check(receiver->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot mark scrolling receiver static");
    for(int y=-3;y<=9;++y)for(int x=-3;x<=9;++x) {
        auto* caster=MeshObject(*scene,"Shadow scroll sample caster",2);
        caster->GetTransform()->SetLocalPosition({x*1.05f+.27f,y*1.05f+.14f,.75f});
        Check(caster->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot mark scrolling caster static");
    }
    auto* edge=MeshObject(*scene,"Caster in entering shadow strip",2);
    edge->GetTransform()->SetLocalPosition({4.33f,.5f,.7f});
    Check(edge->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot mark entering caster static");
    // Interleave off-centre dynamic silhouettes with the static grid. Their atlas
    // must retain logical coordinates even as the physical static tile wraps.
    for (float center : {1.f,3.f,5.f}) {
        auto* actor=MeshObject(*scene,"Dynamic scroll caster",2);
        actor->GetTransform()->SetLocalPosition({center+.43f,center*.8f-.13f,1});
        actor->GetTransform()->SetLocalScale({1.8f,.7f,1});
        Check(actor->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),
            "Cannot isolate dynamic scroll shadow");
    }
    // Identical caster depth extrema remain in every tile along this path.
    // This exercises scrolling rather than the changed-depth fallback.
    for(float diagonal:{0.f,3.f,6.f,9.f})for(float z:{-5.f,5.f}) {
        auto* anchor=MeshObject(*scene,"Scroll depth anchor",2);
        anchor->GetTransform()->SetLocalPosition({diagonal,diagonal,z});
        Check(anchor->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot mark depth anchor static");
    }
    auto* sunObject=scene->CreateGameObject("Scroll sun");
    Check(sunObject,"Cannot create scroll light object");
    auto* sun=sunObject->AddComponent<ILightComponent>();
    Check(sun&&sunObject->GetTransform()->SetLocalRotation({0,1,0,0}),"Cannot aim scroll light");
    auto settings=sun->GetSettings();
    settings.Intensity=.5f;
    settings.Shadows.Enabled=false;
    settings.Shadows.CacheStaticCasters=true;
    settings.Shadows.Resolution=256;
    settings.Shadows.CascadeCount=1;
    settings.Shadows.Distance=3.5f;
    settings.Shadows.NormalBias=0;
    settings.Shadows.DepthBias=1;
    settings.Shadows.Soft=true;
    settings.Shadows.FilterQuality=quality;
    Check(sun->SetSettings(settings),"Cannot configure scroll lighting");

    RenderView view;
    view.Scene=scene;
    view.DrawGrid=false;
    view.EnableGPUInstancing=false;
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;
    view.Camera.Projection.NearPlane=.5f;
    view.Camera.Projection.FarPlane=4;
    Mat4 baseView;
    Check(TryMakeLookAt({0,0,3},{.6f,0,0},{0,1,0},baseView),"Cannot aim scroll camera");
    const auto move=[&](float x,float y) {
        view.Camera.Position={x,y,3};
        view.Camera.View=baseView;
        for(std::size_t row=0;row<3;++row)
            view.Camera.View(row,3)-=baseView(row,0)*x+baseView(row,1)*y;
    };
    move(0,0);
    const auto unshadowed=Render(viewport,view);
    settings.Shadows.Enabled=true;
    Check(sun->SetSettings(settings),"Cannot enable scroll shadows");
    const auto initial=Render(viewport,view);
    Check(initial.Statistics.StaticShadowDrawCalls>20&&initial.Statistics.DynamicShadowDrawCalls>0,
        "Scrolling fixture did not populate both shadow maps");
    EffectiveShadow(unshadowed,initial,"Initial scrolling shadow atlas");
    unsigned scrollCount=0,maximumDifferentPixels=0;
    for(const Vector2 offset: {Vector2{1.5f,1.2f},Vector2{3,2.4f},Vector2{4.5f,3.6f},
        Vector2{6,4.8f},Vector2{7.5f,6},Vector2{6,4.8f},Vector2{4.5f,3.6f},Vector2{3,2.4f},Vector2{1.5f,1.2f},Vector2{0,0}}) {
        move(offset.X,offset.Y);
        const auto scrolled=Render(viewport,view);
        const OwnedViewport fresh{runtime.CreateOffscreenRenderer(256,256,&provider,error)};
        Check(fresh.Pointer,error);
        const auto rebuilt=Render(*fresh.Pointer,view);
        if(scrolled.Statistics.StaticShadowCascadesUpdated==1&&
            scrolled.Statistics.StaticShadowDrawCalls<rebuilt.Statistics.StaticShadowDrawCalls)++scrollCount;
        const auto different=Difference(scrolled,rebuilt,8);
        maximumDifferentPixels=std::max(maximumDifferentPixels,different);
        Check(different<100,
            "Scrolled shadow atlas changed overlapping or newly exposed shadow pixels");
    }
    Check(scrollCount>=6,"Camera motion did not reuse static depth across repeated signed texel wraps");
    std::cout<<"Rolling PCF quality="<<(quality==ShadowFilterQuality::High?"High":"Medium")
        <<" incrementalFrames="<<scrollCount<<"/10 largestDifferingPixelCount="<<maximumDifferentPixels<<'\n';

    settings.Shadows.StaticUpdateMode=StaticShadowUpdateMode::FullCascade;
    Check(sun->SetShadows(settings.Shadows),"Cannot select full-cascade shadow updates");
    Render(viewport,view);
    move(1.5f,1.5f);
    const auto fullUpdate=Render(viewport,view);
    const OwnedViewport fresh{runtime.CreateOffscreenRenderer(256,256,&provider,error)};
    Check(fresh.Pointer,error);
    const auto rebuilt=Render(*fresh.Pointer,view);
    Check(fullUpdate.Statistics.StaticShadowCascadesUpdated==1&&rebuilt.Statistics.StaticShadowDrawCalls>20&&
        fullUpdate.Statistics.StaticShadowDrawCalls==rebuilt.Statistics.StaticShadowDrawCalls,
        "Full-cascade policy used a regional redraw on camera motion");
    Check(Difference(fullUpdate,rebuilt,8)<100,"Full-cascade redraw changed the rebuilt shadow silhouette");
    Check(Render(viewport,view).Statistics.ShadowMapUpdates==0,"Full-cascade policy kept redrawing a valid atlas");
}

void CheckLayeredShadows(IGRuntime& runtime,IRuntimeViewport& viewport,Provider& provider) {
    std::string error;
    Check(viewport.Resize(256,256,error),error);
    provider.CubeHalfSize=.4f;
    ++provider.Revision;
    auto* scene=runtime.CreateScene("Layered directional shadow GPU checks");
    Check(scene,"Cannot create the layered shadow scene");
    auto* receiver=MeshObject(*scene,"Static receiving plane",1);
    auto* building=MeshObject(*scene,"Static casting cube",2);
    auto* character=MeshObject(*scene,"Dynamic casting cube",2);
    Check(receiver->SetStaticFlags(StaticFlags::ShadowCasterStatic)&&building->SetStaticFlags(StaticFlags::ShadowCasterStatic),
        "Cannot mark static shadow casters");
    // Only the receiver is visible to the camera. The two silhouettes fall on
    // different parts of it, so moving/removing a caster changes only shadows.
    building->GetTransform()->SetLocalPosition({2.7f,.9f,2});
    character->GetTransform()->SetLocalPosition({2.7f,-.65f,2});
    auto* sunObject=scene->CreateGameObject("Layered sun");
    Check(sunObject,"Cannot create layered light object");
    auto* sun=sunObject->AddComponent<ILightComponent>();
    Check(sun&&sunObject->GetTransform()->SetLocalRotation(Yaw(225)),"Cannot create/aim layered shadow light");
    auto settings=sun->GetSettings();
    settings.Intensity=.5f;
    settings.Shadows.Enabled=false;
    settings.Shadows.Resolution=512;
    settings.Shadows.Distance=20;
    settings.Shadows.CascadeCount=1;
    settings.Shadows.Strength=1;
    settings.Shadows.DepthBias=.5f;
    settings.Shadows.NormalBias=1;
    settings.Shadows.Soft=true;
    Check(sun->SetSettings(settings),"Cannot configure layered shadow fixture");
    EnvironmentLightingSettings environment;
    environment.Mode=AmbientLightMode::Color;
    environment.AmbientColor={.04f,.04f,.04f,1};
    Check(scene->SetEnvironmentLighting(environment),"Cannot set layered shadow-test ambient");

    RenderView view;
    view.Scene=scene;
    view.DrawGrid=false;
    view.Camera.Position={0,0,5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;
    view.Camera.Projection.NearPlane=.1f;
    view.Camera.Projection.FarPlane=30;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim layered shadow camera");
    const auto unshadowed=Render(viewport,view);
    Check(unshadowed.Statistics.VisibleObjects==1,"Layered shadow fixture must show only the receiver");
    settings.Shadows.Enabled=true;
    Check(sun->SetSettings(settings),"Cannot enable unified shadows");
    const auto unified=Render(viewport,view);
    EffectiveShadow(unshadowed,unified,"Unified reference for layered PCF");
    Check(unified.Statistics.ShadowMapUpdates==1&&unified.Statistics.StaticShadowMapUpdates==0&&
        unified.Statistics.DynamicShadowMapUpdates==0,"Unified shadows unexpectedly used the split atlases");

    settings.Shadows.CacheStaticCasters=true;
    Check(sun->SetSettings(settings),"Cannot enable static caster caching");
    const auto layered=Render(viewport,view);
    Check(layered.Statistics.StaticShadowMapUpdates==1&&layered.Statistics.DynamicShadowMapUpdates==1&&
        layered.Statistics.StaticShadowDrawCalls>0&&layered.Statistics.DynamicShadowDrawCalls>0,
        "Layered shadows must initialize both populated atlases");
    EffectiveShadow(unshadowed,layered,"Combined static/dynamic PCF");
    Check(Darkened(unified,layered).Count<100&&Darkened(layered,unified).Count<100,
        "Combined PCF lost or introduced a significant shadow compared with unified rendering");

    {
        struct OwnedViewport { IRuntimeViewport* Pointer; ~OwnedViewport(){delete Pointer;} };
        const OwnedViewport second{runtime.CreateOffscreenRenderer(256,256,&provider,error)};
        Check(second.Pointer,error);
        Render(*second.Pointer,view);
        runtime.ProcessPendingEvents();
        struct RefreshListener final:IRuntimeListener {
            IGRuntime& Runtime;
            std::uint64_t SceneID;
            unsigned Visuals=0,NodeEvents=0;
            RefreshListener(IGRuntime& runtime,std::uint64_t id):Runtime(runtime),SceneID(id) {}
            ~RefreshListener() override {Runtime.UnregisterListener(this);}
            void OnSceneVisualChanged(std::uint64_t id) override {if(id==SceneID)++Visuals;}
            void OnSceneNodeEvent(const SceneNodeEvent& event) override {if(event.SceneID==SceneID)++NodeEvents;}
        } listener(runtime,scene->GetInstanceID());
        Check(runtime.RegisterListener(&listener),"Cannot register shadow refresh fixture");
        const auto authoringRevision=scene->GetAuthoringRevision();
        sun->RequestShadowRefresh();
        runtime.ProcessPendingEvents();
        Check(listener.Visuals==1&&listener.NodeEvents==0&&scene->GetAuthoringRevision()==authoringRevision,
            "Manual shadow refresh did not request an on-demand viewport render or changed scene authoring");
        auto clearOnly=view;
        clearOnly.DrawScene=false;
        Check(Render(viewport,clearOnly).Statistics.ShadowMapUpdates==0,"Clear-only frame attempted a shadow refresh");
        for(auto* activeViewport:{&viewport,second.Pointer}) {
            const auto refreshed=Render(*activeViewport,view);
            Check(refreshed.Statistics.StaticShadowMapUpdates==1&&refreshed.Statistics.DynamicShadowMapUpdates==1&&
                refreshed.Statistics.StaticShadowDrawCalls==layered.Statistics.StaticShadowDrawCalls&&
                refreshed.Statistics.DynamicShadowDrawCalls==layered.Statistics.DynamicShadowDrawCalls&&
                Difference(layered,refreshed)==0,"Manual refresh did not rebuild both shadow layers in this viewport");
            Check(Render(*activeViewport,view).Statistics.ShadowMapUpdates==0,"Manual refresh repeated for an unchanged viewport");
        }
    }

    // A Canvas insert emits Create/LayerChanged before its UI components are
    // installed. These events must preserve the 3D extraction and shadow fit.
    auto* canvas=scene->CreateGameObject("Canvas");
    Check(canvas&&canvas->SetLayer(UILayer)&&canvas->AddComponent<IRectTransformComponent>(),
        "Cannot create UI shadow-cache fixture");
    auto* canvasComponent=canvas->AddComponent<ICanvasComponent>();
    Check(canvasComponent&&canvasComponent->SetReferenceResolution({256,256}),"Cannot configure fixture Canvas");
    auto* panel=scene->CreateGameObject("Panel",canvas);
    Check(panel&&panel->SetLayer(UILayer)&&panel->AddComponent<IRectTransformComponent>(),
        "Cannot lay out fixture panel");
    auto* image=panel->AddComponent<IImageComponent>();
    Check(image,"Cannot create fixture panel image");
    image->SetColor({1,0,0,1});
    view.DrawUI=true;
    const auto withCanvas=Render(viewport,view);
    Check(withCanvas.Statistics.UIDrawCalls==1&&Difference(layered,withCanvas)>100,
        "UI insertion was absent from the next overlay frame");
    Check(!withCanvas.Statistics.SceneSnapshotRebuilds&&!withCanvas.Statistics.LightSnapshotRebuilds&&
        !withCanvas.Statistics.ShadowMapUpdates&&!withCanvas.Statistics.ShadowDrawCalls,
        "Pure UI insertion rebuilt mesh/light snapshots or shadows");
    canvas->SetActive(false);
    const auto hiddenCanvas=Render(viewport,view);
    Check(!hiddenCanvas.Statistics.UIDrawCalls&&!hiddenCanvas.Statistics.SceneSnapshotRebuilds&&
        !hiddenCanvas.Statistics.LightSnapshotRebuilds&&!hiddenCanvas.Statistics.ShadowMapUpdates&&
        Difference(layered,hiddenCanvas)==0,"Hiding a UI-only subtree changed the world render");
    Check(scene->DestroyGameObject(canvas),"Cannot delete fixture Canvas");
    const auto removedCanvas=Render(viewport,view);
    Check(!removedCanvas.Statistics.SceneSnapshotRebuilds&&!removedCanvas.Statistics.LightSnapshotRebuilds&&
        !removedCanvas.Statistics.ShadowMapUpdates&&Difference(layered,removedCanvas)==0,
        "Deleting a UI-only subtree invalidated cached world geometry or shadows");
    view.DrawUI=false;

    character->GetTransform()->SetLocalPosition({2.7f,-1.35f,2});
    const auto dynamicMoved=Render(viewport,view);
    Check(dynamicMoved.Statistics.StaticShadowMapUpdates==0&&dynamicMoved.Statistics.StaticShadowDrawCalls==0&&
        dynamicMoved.Statistics.DynamicShadowMapUpdates==1&&dynamicMoved.Statistics.DynamicShadowDrawCalls>0,
        "Moving a dynamic caster should update only the dynamic atlas");
    Check(Darkened(layered,dynamicMoved).Count>100&&Darkened(dynamicMoved,layered).Count>100,
        "Moving the dynamic caster did not add its new shadow and clear its old shadow");

    const auto fixedCamera=view.Camera;
    view.Camera.Position={.2f,0,5};
    Check(TryMakeLookAt(view.Camera.Position,{.2f,0,0},{0,1,0},view.Camera.View),"Cannot shift covered shadow camera");
    character->GetTransform()->SetLocalPosition({2.7f,-.85f,2});
    const auto covered=Render(viewport,view);
    Check(covered.Statistics.StaticShadowMapUpdates==0&&covered.Statistics.StaticShadowDrawCalls==0&&
        covered.Statistics.DynamicShadowMapUpdates==1&&covered.Statistics.DynamicShadowDrawCalls>0,
        "Covered gameplay camera motion redrew the static map or omitted dynamic depth");
    view.Camera.Position={40,0,5};
    Check(TryMakeLookAt(view.Camera.Position,{40,0,0},{0,1,0},view.Camera.View),"Cannot move camera out of shadow coverage");
    Check(Render(viewport,view).Statistics.StaticShadowMapUpdates==1,"Camera teleport froze the old static map");
    view.Camera=fixedCamera;
    Check(Render(viewport,view).Statistics.StaticShadowMapUpdates==1,"Returning from a teleport did not restore static shadows");

    view.Camera.Position={.25f,0,5};
    Check(TryMakeLookAt(view.Camera.Position,{.25f,0,0},{0,1,0},view.Camera.View),"Cannot move layered shadow camera");
    view.ReuseShadowsWhileNavigating=true;
    character->GetTransform()->SetLocalPosition({2.7f,-.65f,2});
    const auto navigating=Render(viewport,view);
    Check(navigating.Statistics.StaticShadowMapUpdates==0&&navigating.Statistics.DynamicShadowMapUpdates==1,
        "Navigation should reuse the static fit and keep moving casters current");
    view.ReuseShadowsWhileNavigating=false;
    const auto settled=Render(viewport,view);
    Check(settled.Statistics.StaticShadowMapUpdates==1&&settled.Statistics.DynamicShadowMapUpdates==1,
        "Ending navigation should refit both shadow layers to the final camera");

    view.Camera=fixedCamera;
    const auto beforeStaticMove=Render(viewport,view);
    building->GetTransform()->SetLocalPosition({2.7f,1.35f,2});
    const auto staticMoved=Render(viewport,view);
    Check(staticMoved.Statistics.StaticShadowMapUpdates==1&&staticMoved.Statistics.StaticShadowDrawCalls>0&&
        Difference(beforeStaticMove,staticMoved)>100,"Editing a static caster left stale cached depth");
    auto* buildingMesh=building->GetComponent<IMeshComponent>();
    const auto buildingReference=buildingMesh->GetMesh();
    buildingMesh->SetMesh({});
    const auto emptyBuilding=Render(viewport,view);
    Check(!emptyBuilding.Statistics.SceneSnapshotRebuilds&&emptyBuilding.Statistics.StaticShadowMapUpdates==1&&
        Difference(staticMoved,emptyBuilding)>100,"Removing a static mesh left stale cached depth");
    buildingMesh->SetMesh(buildingReference);
    const auto restoredBuilding=Render(viewport,view);
    Check(!restoredBuilding.Statistics.SceneSnapshotRebuilds&&restoredBuilding.Statistics.StaticShadowMapUpdates==1&&
        Difference(emptyBuilding,restoredBuilding)>100,"Restoring a mesh did not invalidate the static caster membership");
    auto* buildingRenderer=building->GetComponent<IMeshRendererComponent>();
    Check(buildingRenderer->SetMaterial(0,{Guid,12}),"Cannot change static caster material sidedness");
    const auto twoSidedBuilding=Render(viewport,view);
    Check(!twoSidedBuilding.Statistics.SceneSnapshotRebuilds&&twoSidedBuilding.Statistics.StaticShadowMapUpdates==1,
        "Changing a static caster material left stale cached shadow sidedness");
    Check(buildingRenderer->SetMaterials({{Guid,10}}),"Cannot restore original static caster material");
    const auto originalBuilding=Render(viewport,view);
    Check(!originalBuilding.Statistics.SceneSnapshotRebuilds&&originalBuilding.Statistics.StaticShadowMapUpdates==1&&
        Difference(originalBuilding,restoredBuilding)==0,"Restored static caster material left stale depth or color");

    // Moving along the light ray leaves the footprint on the receiver fixed,
    // but puts the dynamic cube far outside the static atlas's light depth range.
    character->GetTransform()->SetLocalPosition({42.7f,-.65f,42});
    const auto distantDynamic=Render(viewport,view);
    Check(distantDynamic.Statistics.StaticShadowMapUpdates==0&&distantDynamic.Statistics.DynamicShadowDrawCalls>0,
        "A distant dynamic caster forced a static depth refit or was clipped before drawing");
    Check(Darkened(staticMoved,distantDynamic).Count<100&&Darkened(distantDynamic,staticMoved).Count<100,
        "The dynamic shadow shifted when the caster moved along the light ray");

    settings.Shadows.CacheStaticCasters=false;
    Check(sun->SetSettings(settings),"Cannot select unified shadows for distant caster reference");
    const auto distantUnified=Render(viewport,view);
    Check(Darkened(distantUnified,distantDynamic).Count<100&&Darkened(distantDynamic,distantUnified).Count<100,
        "Combined shadow sampling lost the distant dynamic caster under a different depth projection");
    settings.Shadows.CacheStaticCasters=true;
    Check(sun->SetSettings(settings),"Cannot restore layered shadows after the distant caster reference");
    Render(viewport,view);

    Check(scene->DestroyGameObject(character),"Cannot remove the dynamic shadow caster");
    const auto staticOnly=Render(viewport,view);
    Check(staticOnly.Statistics.StaticShadowMapUpdates==0&&staticOnly.Statistics.DynamicShadowDrawCalls==0,
        "Removing the dynamic caster should keep the static atlas and draw no dynamic geometry");
    Check(Darkened(staticOnly,distantDynamic).Count>100,"The distant dynamic shadow was missing or stayed after caster removal");
    EffectiveShadow(unshadowed,staticOnly,"Remaining static shadow");

    settings.Shadows.CacheStaticCasters=false;
    Check(sun->SetSettings(settings),"Cannot restore unified shadows");
    const auto restored=Render(viewport,view);
    Check(restored.Statistics.ShadowMapUpdates==1&&restored.Statistics.StaticShadowMapUpdates==0&&
        restored.Statistics.DynamicShadowMapUpdates==0&&Darkened(staticOnly,restored).Count<100&&
        Darkened(restored,staticOnly).Count<100,"Disabling layered shadows left split atlas state in the unified pass");

    auto* group=scene->CreateGameObject("Edited parent");
    Check(group&&building->SetParent(group),"Cannot group the static shadow caster");
    for(bool configuredLayers:{false,true}) {
        settings.Shadows.CacheStaticCasters=configuredLayers;
        Check(sun->SetSettings(settings),"Cannot set authored layer policy for preview");
        view.TransformPreviewObjectID=group->GetInstanceID();
        const auto started=Render(viewport,view);
        Check(started.Statistics.StaticShadowMapUpdates==1&&started.Statistics.DynamicShadowDrawCalls>0,
            "Interactive parent did not move its static descendant into the dynamic layer");
        auto* transform=group->GetTransform();
        transform->SetLocalPosition(transform->GetLocalPosition()+Vector3{0,-.55f,0});
        const auto moved=Render(viewport,view);
        Check(moved.Statistics.StaticShadowMapUpdates==0&&moved.Statistics.DynamicShadowMapUpdates==1&&
            Darkened(started,moved).Count>100&&Darkened(moved,started).Count>100,
            "Drag preview retained stale shadows or redrew the cached surroundings");
        view.TransformPreviewObjectID=0;
        const auto committed=Render(viewport,view);
        Check(committed.Statistics.ShadowMapUpdates==0&&
            Darkened(committed,moved).Count<100&&Darkened(moved,committed).Count<100,
            "Ending the preview did not retain the exact submitted shadow silhouette");
        transform->SetLocalPosition(transform->GetLocalPosition()+Vector3{0,.1f,0});
        const auto invalidated=Render(viewport,view);
        Check(invalidated.Statistics.LayeredShadows==configuredLayers&&invalidated.Statistics.ShadowMapUpdates==1,
            "The next scene change did not restore the authored shadow policy");
    }

    // Start with a unified atlas. The selected caster moves before the first
    // preview frame, so the repair must use its previously submitted bounds.
    settings.Shadows.CacheStaticCasters=false;
    Check(sun->SetSettings(settings),"Cannot warm the unified repair reference");
    auto* groupTransform=group->GetTransform();
    groupTransform->SetLocalPosition({});
    building->GetTransform()->SetLocalPosition({2.7f,.1f,2});
    auto* crossing=MeshObject(*scene,"Overlapping static shadow",2);
    crossing->GetTransform()->SetLocalPosition({2.7f,.5f,2});
    auto* other=MeshObject(*scene,"Second selected caster",2);
    other->GetTransform()->SetLocalPosition({2.7f,1.45f,2});
    std::vector<IGameObject*> background{crossing,other};
    for(float y:{-6.f,-5.f,-4.f,4.f,5.f,6.f}) {
        auto* unchanged=MeshObject(*scene,"Unchanged caster outside the repair",2);
        unchanged->GetTransform()->SetLocalPosition({2.7f,y,2});
        background.push_back(unchanged);
    }
    view.EnableGPUInstancing=false;
    const auto warm=Render(viewport,view);
    const auto checkRepair=[&](const Frame& patched,const char* message) {
        struct OwnedViewport { IRuntimeViewport* Pointer; ~OwnedViewport(){delete Pointer;} };
        const OwnedViewport fresh{runtime.CreateOffscreenRenderer(256,256,&provider,error)};
        Check(fresh.Pointer,error);
        const auto rebuilt=Render(*fresh.Pointer,view);
        Check(patched.Statistics.StaticShadowMapUpdates==1&&patched.Statistics.DynamicShadowMapUpdates==1&&
            patched.Statistics.StaticShadowDrawCalls<rebuilt.Statistics.StaticShadowDrawCalls,
            std::string(message)+": repair redrew the whole static atlas");
        Check(Difference(patched,rebuilt,8)<100,std::string(message)+": repair changed the rebuilt shadow silhouette");
    };
    view.TransformPreviewObjectID=group->GetInstanceID();
    groupTransform->SetLocalPosition({0,-.95f,0});
    const auto firstMotion=Render(viewport,view);
    Check(Darkened(warm,firstMotion).Count>100&&Darkened(firstMotion,warm).Count>100,
        "First motion must replace the old caster footprint immediately");
    checkRepair(firstMotion,"First motion from unified atlas");

    view.TransformPreviewObjectID=0;
    Check(Render(viewport,view).Statistics.ShadowMapUpdates==0,"Selection release invalidated unchanged depth");
    view.TransformPreviewObjectID=other->GetInstanceID();
    other->GetTransform()->SetLocalPosition({2.7f,1.9f,2});
    checkRepair(Render(viewport,view),"Changing the preview caster");
    view.TransformPreviewObjectID=0;

    // Both Play viewports can see unrelated gameplay transforms in the same
    // frame as a drag. They must still repair only the affected static region.
    for(auto* object:background)Check(object->SetStaticFlags(StaticFlags::ShadowCasterStatic),"Cannot mark repair fixture casters static");
    auto* playingCaster=MeshObject(*scene,"Moving gameplay caster",2);
    playingCaster->GetTransform()->SetLocalPosition({2.7f,-1.2f,2});
    groupTransform->SetLocalPosition({});
    settings.Shadows.CacheStaticCasters=true;
    Check(sun->SetSettings(settings),"Cannot warm the layered Play repair reference");
    Render(viewport,view);
    groupTransform->SetLocalPosition({0,-.95f,0});
    playingCaster->GetTransform()->SetLocalPosition({2.7f,-1.6f,2});
    view.TransformPreviewObjectID=group->GetInstanceID();
    checkRepair(Render(viewport,view),"First Play preview with a moving gameplay caster");

    view.Camera.Position={.2f,0,5};
    Check(TryMakeLookAt(view.Camera.Position,{.2f,0,0},{0,1,0},view.Camera.View),"Cannot shift Play preview camera");
    groupTransform->SetLocalPosition({0,-.65f,0});
    playingCaster->GetTransform()->SetLocalPosition({2.7f,-1.45f,2});
    const auto playingPreview=Render(viewport,view);
    Check(playingPreview.Statistics.StaticShadowMapUpdates==0&&playingPreview.Statistics.DynamicShadowDrawCalls>0,
        "Covered gameplay camera motion redrew the static atlas during a drag");

    view.Camera=fixedCamera;
    view.TransformPreviewObjectID=0;
    playingCaster->GetTransform()->SetLocalPosition({2.7f,-1.3f,2});
    checkRepair(Render(viewport,view),"Play preview release with a moving gameplay caster");
    Check(scene->DestroyGameObject(playingCaster),"Cannot remove the Play repair fixture caster");

    view.EnableGPUInstancing=true;
    for(auto* object:background)Check(scene->DestroyGameObject(object),"Cannot remove repair fixture caster");

    Check(receiver->SetParent(group),"Cannot group the final static shadow candidate");
    settings.Shadows.CacheStaticCasters=false;
    Check(sun->SetSettings(settings),"Cannot restore unified shadows before previewing every caster");
    Render(viewport,view);
    view.TransformPreviewObjectID=group->GetInstanceID();
    const auto allMoving=Render(viewport,view);
    Check(allMoving.Statistics.StaticShadowMapUpdates==1&&allMoving.Statistics.StaticShadowDrawCalls==0&&
        allMoving.Statistics.DynamicShadowDrawCalls>0,"An empty static layer retained unified depth from its previous contents");
}

void CheckRadialShadowPixels(ILightComponent& sun,IRuntimeViewport& viewport,RenderView view,IMeshRendererComponent& caster) {
    const auto original=sun.GetShadows();
    auto settings=original;
    settings.Enabled=true;
    settings.Resolution=256;
    settings.CascadeCount=2;
    settings.Distance=30;
    settings.FadeStart=1;
    settings.CascadeSplits={(5.f-.1f)/(30.f-.1f),0,0};
    settings.Soft=true;
    settings.FilterQuality=ShadowFilterQuality::High;
    settings.NormalBias=1.6f;
    settings.DepthBias=1.9f;
    Check(sun.SetShadows(settings),"Cannot configure radial shadow split");
    view.Camera.Projection.Projection=CameraProjection::Perspective;
    view.Camera.Projection.NearPlane=.1f;
    view.Camera.Projection.FarPlane=40;
    const auto originalMode=caster.GetShadowCastingMode();
    Check(caster.SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),"Cannot isolate the receiving plane");
    const auto facePlane=[&](float distance) {
        view.Camera.Position={.7f,0,distance};
        Check(TryMakeLookAt(view.Camera.Position,{.7f,0,0},{0,1,0},view.Camera.View),"Cannot face radial shadow receiver");
        // Keep the same world-space receiver at every pixel while dollying.
        view.Camera.Projection.VerticalFovRadians=2*std::atan(2.f/distance);
        return Render(viewport,view);
    };
    std::string error;
    Check(viewport.Resize(129,129,error),error);
    const auto nearFrame=facePlane(4);
    const auto farFrame=facePlane(6);
    Check(Difference(nearFrame,farFrame,12)>40,
        "The two radial cascades do not produce distinct filtering at the caster edge");
    const auto justInside=facePlane(4.9995f);
    const auto justOutside=facePlane(5.0005f);
    Check(Difference(justInside,justOutside,6)<5,
        "A millimetre of travel across the cascade boundary caused a visible shadow step");
    const auto red=[](const Frame& frame,unsigned x) {return int(frame.Pixels[(64*129+x)*4]);};
    // The first shell spans .1 to 5 m, so its final 10% begins at 4.51 m.
    // The central receiver is on the optical axis at every distance.
    const int start=red(facePlane(4.51f),64);
    const int quarter=red(facePlane(4.6325f),64);
    const int middle=red(facePlane(4.755f),64);
    const int end=red(justOutside,64);
    Check(std::abs(start-red(nearFrame,64))<=1 && std::abs(end-red(farFrame,64))<=1 &&
        quarter>start+1 && middle>quarter+1 && end>middle+1,
        "The edge did not transition between both cascade samples in the final tenth of the shell");

    settings.Distance=6;
    settings.CascadeSplits={.5f,0,0};
    settings.FadeStart=.45f;
    Check(sun.SetShadows(settings),"Cannot configure radial distance fade");
    view.Camera.Position={.7f,0,5};
    // tan(yaw)=3/4. The same receiver at the central pixel in the first
    // image lands exactly 40 pixels right in the rotated view. Its axial
    // depth changes from 5 to 4, its radial distance remains 5 metres.
    view.Camera.Projection.VerticalFovRadians=2*std::atan(129.f*.75f/80);
    const auto capture=[&](Vector3 forward) {
        Check(TryMakeLookAt(view.Camera.Position,view.Camera.Position+forward,{0,1,0},view.Camera.View),
            "Cannot aim radial distance fade fixture");
        return Render(viewport,view);
    };
    const auto front=capture({0,0,-1});
    const auto turned=capture({.6f,0,-.8f});
    settings.Enabled=false;
    Check(sun.SetShadows(settings),"Cannot capture unshadowed radial receiver");
    const auto unshadowed=capture({0,0,-1});
    Check(red(unshadowed,64)>red(front,64)+4,"The radial fade sample missed the cast shadow");
    Check(std::abs(red(front,64)-red(turned,104))<=2,
        "Rotating the camera changed shadow intensity at the same world-space receiver");
    Check(sun.SetShadows(original),"Cannot restore shadows after radial pixel checks");
    Check(caster.SetShadowCastingMode(originalMode),"Cannot restore casting object visibility");
    Check(viewport.Resize(256,256,error),error);
}

void CheckReceiverRayCulling(IGRuntime& runtime,IRuntimeViewport& viewport,bool skinned) {
    auto* scene=runtime.CreateScene("Directional receiver rays");
    Check(scene,"Cannot create receiver ray fixture");
    auto* receiver=MeshObject(*scene,"Tilted receiver",1);
    auto* caster=MeshObject(*scene,"Off-camera cube",skinned?4:2);
    if(skinned)SkinShadowObject(*scene,*caster);
    const auto pitch=[](float degrees) {
        const float half=DegreesToRadians(degrees)*.5f;
        return Quaternion{std::sin(half),0,0,std::cos(half)};
    };
    Check(receiver->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::Off)&&
        receiver->GetTransform()->SetLocalRotation(pitch(-45)),"Cannot configure tilted receiver");
    receiver->GetTransform()->SetLocalPosition({0,0,-37.5});
    caster->GetTransform()->SetLocalPosition({0,30,-37.5});
    caster->GetTransform()->SetLocalScale({2,2,2});
    auto* node=scene->CreateGameObject("Vertical light");
    auto* light=node->AddComponent<ILightComponent>();
    Check(light&&node->GetTransform()->SetLocalRotation(pitch(90)),"Cannot aim vertical light");
    auto shadows=light->GetShadows();
    shadows.Enabled=true;shadows.CascadeCount=4;shadows.Resolution=1024;
    shadows.Distance=100;shadows.CascadeSplits={.1f,.25f,.5f};
    shadows.CacheStaticCasters=skinned;shadows.Soft=false;shadows.NormalBias=0;
    Check(light->SetShadows(shadows),"Cannot set radial receiver test splits");
    RenderView view;view.Scene=scene;view.DrawGrid=false;
    view.Camera.Projection.Projection=CameraProjection::Perspective;
    view.Camera.Projection.VerticalFovRadians=Pi/3;
    view.Camera.Projection.NearPlane=.1f;view.Camera.Projection.FarPlane=100;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,-37.5},{0,1,0},view.Camera.View),"Cannot aim receiver test camera");
    EnvironmentLightingSettings environment;
    environment.Mode=AmbientLightMode::Color;environment.AmbientColor={.04f,.04f,.04f,1};
    Check(scene->SetEnvironmentLighting(environment),"Cannot set receiver test ambient");
    // The vertical ray crosses the camera cone at depth 37.5. Its light-space
    // XY lies in both outer footprints, but at this X it leaves the bottom
    // of the view before reaching the last shell's 47.55 m blend start.
    view.ReuseShadowsWhileNavigating=true;
    const auto full=Render(viewport,view);
    view.ReuseShadowsWhileNavigating=false;
    light->RequestShadowRefresh();
    const auto clipped=Render(viewport,view);
    Check(full.Statistics.ShadowDrawCalls>=2&&clipped.Statistics.ShadowDrawCalls==1&&
        clipped.Statistics.VisibleObjects==1&&clipped.Pixels==full.Pixels,
        "An unreachable cascade was submitted or the off-camera shadow changed");
    const auto cached=Render(viewport,view);
    Check(!cached.Statistics.ShadowMapUpdates&&cached.Pixels==full.Pixels,"Shadow reuse changed the receiver");
    shadows.Enabled=false;
    Check(light->SetShadows(shadows),"Cannot disable test shadows");
    Check(Darkened(Render(viewport,view),full).Count>8,"Missing off-camera shadow on the tilted receiver");
    Check(runtime.DestroyScene(scene),"Cannot release ray fixture");
}

void CheckPrimaryShadowFootprint(ILightComponent& sun,IRuntimeViewport& viewport,RenderView view) {
    // Both cubes lie outside the camera to the right. Only the first casts
    // onto the current view. The second is still inside the radial atlas.
    auto* upper=MeshObject(*view.Scene,"Upper off-camera caster",2);
    upper->GetTransform()->SetLocalPosition({2.7f,3.25f,2});
    view.EnableGPUInstancing=false; // Count each caster submission separately.
    view.Camera.Projection.Projection=CameraProjection::Perspective;
    view.Camera.Projection.VerticalFovRadians=2*std::atan(.26f);
    const auto aim=[&](float y) {
        view.Camera.Position={.7f,y,5};
        Check(TryMakeLookAt(view.Camera.Position,{.7f,y,0},{0,1,0},view.Camera.View),"Cannot aim footprint camera");
    };
    const auto original=sun.GetShadows();
    auto settings=original;
    settings.CacheStaticCasters=false;settings.CascadeCount=4;settings.Distance=8;settings.Soft=true;
    settings.Enabled=false;Check(sun.SetShadows(settings),"Cannot disable footprint shadows");
    aim(0);
    const auto baseline=Render(viewport,view);
    settings.Enabled=true;Check(sun.SetShadows(settings),"Cannot enable footprint shadows");
    view.ReuseShadowsWhileNavigating=true;
    const auto full=Render(viewport,view);
    view.ReuseShadowsWhileNavigating=false;
    sun.RequestShadowRefresh();
    const auto cropped=Render(viewport,view);
    EffectiveShadow(baseline,cropped,"Off-camera primary caster");
    Check(!cropped.Statistics.LayeredShadows&&cropped.Statistics.VisibleObjects==1&&
        cropped.Statistics.ShadowMapUpdates==1&&cropped.Statistics.ShadowDrawCalls>0&&
        cropped.Statistics.ShadowDrawCalls<full.Statistics.ShadowDrawCalls&&cropped.Pixels==full.Pixels,
        "Primary footprint did not reduce submissions while preserving the full atlas image");

    // Entering navigation must not reuse the region missing the upper shadow.
    aim(3.25f);
    view.ReuseShadowsWhileNavigating=true;
    const auto moved=Render(viewport,view);
    sun.RequestShadowRefresh();
    const auto refreshed=Render(viewport,view);
    settings.Enabled=false;Check(sun.SetShadows(settings),"Cannot disable upper shadow");
    EffectiveShadow(Render(viewport,view),refreshed,"Upper off-camera caster");
    Check(moved.Statistics.ShadowMapUpdates==1&&moved.Pixels==refreshed.Pixels,
        "Navigation reused a receiver-culled atlas and lost the newly visible shadow");
    Check(view.Scene->DestroyGameObject(upper)&&sun.SetShadows(original),"Cannot restore footprint fixture");
}

void CheckShadowSamplingControls(ILightComponent& sun,IRuntimeViewport& viewport,const RenderView& view,
    const Frame& unshadowed,LightShadowSettings settings) {
    settings.Enabled=true;
    settings.CascadeCount=1;
    settings.Distance=10;
    settings.FadeStart=1;
    // The receiver is at 45 degrees to the light. Keep its own depth out of
    // the comparison at the outer 5x5 taps so this test isolates the cast edge.
    settings.DepthBias=2;
    settings.Soft=false;
    Check(sun.SetShadows(settings),"Cannot disable distance fade");
    auto invalid=settings;
    invalid.FadeStart=-.1f;
    Check(!sun.SetShadows(invalid)&&sun.GetShadows()==settings,"Invalid shadow settings modified the active light");
    const auto noFade=Render(viewport,view);
    EffectiveShadow(unshadowed,noFade,"Shadow without distance fade");

    settings.FadeStart=0;
    Check(sun.SetShadows(settings),"Cannot enable full-range distance fade");
    const auto faded=Render(viewport,view);
    Check(Difference(noFade,faded)>100&&Difference(unshadowed,faded)>100,
        "Full-range fade did not partially attenuate the shadow");
    Check(Darkened(faded,noFade).Count>100&&Darkened(noFade,faded).Count==0,
        "Moving the fade start earlier did not lighten the shadow");

    settings.FadeStart=1;
    settings.Soft=true;
    settings.FilterQuality=ShadowFilterQuality::Low;
    Check(sun.SetShadows(settings),"Cannot select low-quality shadow filter");
    const auto low=Render(viewport,view);
    settings.FilterQuality=ShadowFilterQuality::Medium;
    Check(sun.SetShadows(settings),"Cannot select medium-quality shadow filter");
    const auto medium=Render(viewport,view);
    settings.FilterQuality=ShadowFilterQuality::High;
    Check(sun.SetShadows(settings),"Cannot select high-quality shadow filter");
    const auto high=Render(viewport,view);
    EffectiveShadow(unshadowed,high,"High-quality PCF");
    Check(Difference(low,medium)>16&&Difference(medium,high)>16,"Soft shadow quality did not change the filtering footprint");
    settings.Soft=false;
    Check(sun.SetShadows(settings),"Cannot restore hard shadows with high filter quality");
    Check(Difference(noFade,Render(viewport,view))==0,"Soft filter quality changed hard shadow sampling");
}

bool CheckFilterProfile(const Frame& frame, int row, bool vertical, bool soft,
                        const char* quality, const char* layer) {
    const int width = int(frame.Statistics.Width), height = int(frame.Statistics.Height);
    const int center = width/2;
    // Start fully lit and end under the caster. Approach the exterior edge of each
    // silhouette so the other caster cannot contribute at either end of the profile.
    const int length = vertical ? height/4-1 : height*3/8;
    const auto red = [&](int step) {
        const int x = vertical ? center : center-length+step;
        const int y = !vertical ? row : row + (row < height/2 ? -1 : 1)*(length-step);
        return int(frame.Pixels[(y*width+x)*4]);
    };
    std::array<bool,256> seen{};
    int maxStep = 0, previous = red(0);
    bool monotonic = true;
    for (int step = 0; step <= length; ++step) {
        const int value = red(step);
        seen[value] = true;
        maxStep = std::max(maxStep, std::abs(value-previous));
        monotonic &= value <= previous+1;
        previous = value;
    }
    const int levels = int(std::count(seen.begin(),seen.end(),true));
    const int contrast = red(0)-red(length);
    std::cout << "PCF quality=" << quality << " layer=" << layer << " axis=" << (vertical ? 'Y' : 'X')
              << " contrast=" << contrast << " levels=" << levels << " largestStep=" << maxStep << '\n';
    // An integer-tap 5x5 box has at most six levels on this straight edge. A
    // continuous footprint must produce subtexel shades and limit each jump.
    return contrast > 25 && monotonic &&
           (soft ? levels >= 9 && maxStep*3 < contrast : levels == 2 && maxStep == contrast);
}

void CheckSubtexelFilter(IGRuntime& runtime, IRuntimeViewport& viewport) {
    auto* scene = runtime.CreateScene("PCF edge profile");
    Check(scene, "Cannot create PCF scene");
    auto* receiver = MeshObject(*scene, "Flat receiver", 1);
    Check(receiver->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::Off),
          "Cannot disable receiver casting");
    // Separate static and dynamic silhouettes, with identical edges facing directly towards the light.
    auto* staticCaster = MeshObject(*scene, "Static tile", 5);
    auto* dynamicCaster = MeshObject(*scene, "Dynamic tile", 5);
    Check(staticCaster->SetStaticFlags(StaticFlags::ShadowCasterStatic), "Cannot mark static caster");
    for (auto* caster : {staticCaster,dynamicCaster}) {
        caster->GetTransform()->SetLocalPosition({0, caster == staticCaster ? 1.f : -1.f, 1});
        Check(caster->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),
              "Cannot hide the caster from the colour pass");
    }
    auto* sunNode = scene->CreateGameObject("Sun");
    auto* sun = sunNode->AddComponent<ILightComponent>();
    Check(sun && sunNode->GetTransform()->SetLocalRotation(Yaw(180)), "Cannot aim PCF light");
    auto settings = sun->GetSettings();
    settings.Intensity = .5f;
    settings.Shadows.Enabled = true;
    settings.Shadows.CacheStaticCasters = true;
    settings.Shadows.Resolution = 256;
    settings.Shadows.CascadeCount = 2;
    settings.Shadows.Distance = 20;
    settings.Shadows.FadeStart = 1;
    EnvironmentLightingSettings environment;
    environment.Mode = AmbientLightMode::Color;
    environment.AmbientColor = {.04f,.04f,.04f,1};
    Check(scene->SetEnvironmentLighting(environment), "Cannot set PCF ambient");

    RenderView view;
    view.Scene = scene;
    view.DrawGrid = false;
    view.Camera.Position = {0,0,5};
    view.Camera.Projection.Projection = CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight = 4;
    view.Camera.Projection.NearPlane = .1f;
    view.Camera.Projection.FarPlane = 30;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View), "Cannot aim PCF camera");
    std::string error;
    Check(viewport.Resize(1024,512,error),error);
    bool passed = true;
    struct Filter { const char* Name; bool Soft; ShadowFilterQuality Quality; };
    for (const auto& filter : {Filter{"Hard",false,ShadowFilterQuality::Low},
                               Filter{"Low",true,ShadowFilterQuality::Low},
                               Filter{"Medium",true,ShadowFilterQuality::Medium},
                               Filter{"High",true,ShadowFilterQuality::High}}) {
        settings.Shadows.Soft = filter.Soft;
        settings.Shadows.FilterQuality = filter.Quality;
        Check(sun->SetSettings(settings), "Cannot set PCF quality");
        const auto frame = Render(viewport, view);
        if (!filter.Soft) {
            Check(frame.Statistics.ShadowCascadeCount == 2 && frame.Statistics.StaticShadowDrawCalls &&
                  frame.Statistics.DynamicShadowDrawCalls && frame.Statistics.VisibleObjects == 1,
                  "Both shadow atlases must be populated and only the receiver visible");
        }
        for (bool vertical : {false,true}) {
            passed &= CheckFilterProfile(frame,128,vertical,filter.Soft,filter.Name,"static");
            passed &= CheckFilterProfile(frame,384,vertical,filter.Soft,filter.Name,"dynamic");
        }
    }
    // An oblique bar crosses a tall, off-centre static shadow. A single depth map
    // is an independent reference for combining the layers before weighting each tap.
    staticCaster->GetTransform()->SetLocalPosition({.22f,.19f,1});
    staticCaster->GetTransform()->SetLocalScale({.48f,1.42f,1});
    dynamicCaster->GetTransform()->SetLocalPosition({-.23f,-.24f,1.3f});
    dynamicCaster->GetTransform()->SetLocalScale({1.27f,.31f,1});
    const float halfAngle = DegreesToRadians(25.f)*.5f;
    dynamicCaster->GetTransform()->SetLocalRotation({0,0,std::sin(halfAngle),std::cos(halfAngle)});
    const auto split = Render(viewport,view);
    Check(split.Statistics.StaticShadowDrawCalls && split.Statistics.DynamicShadowDrawCalls,
          "Missing interleaved static or dynamic shadow");
    settings.Shadows.CacheStaticCasters = false;
    Check(sun->SetSettings(settings),"Cannot select unified shadow atlas");
    const auto unified = Render(viewport,view);
    Check(unified.Statistics.ShadowMapUpdates == 1 && unified.Statistics.StaticShadowMapUpdates == 0 &&
          unified.Statistics.DynamicShadowMapUpdates == 0, "Missing unified interleaved shadow");
    const unsigned different = Difference(split,unified,3);
    std::cout << "High split vs unified interleaved pixels differing by more than 1 RGB level=" << different << '\n';
    Check(different < 16, "High PCF failed to combine corresponding static and dynamic depth taps");
    Check(runtime.DestroyScene(scene), "Cannot release PCF scene");
    Check(passed, "Directional PCF did not interpolate between shadow texels or hard shadows lost their step");
}
}

int main(int argc,char** argv){
    IGRuntime* runtime=nullptr;IRuntimeViewport* viewport=nullptr;Provider provider;std::string error;
    try{
        const bool subtexel = argc==3 && std::string(argv[2])=="--subtexel";
        Check(argc==2||subtexel,"Pass Runtime binary directory and optionally --subtexel");
        runtime=Export(argv[1]);Check(runtime,"Cannot load Runtime");
        viewport=runtime->CreateOffscreenRenderer(256,256,&provider,error);
        if(!viewport){delete runtime;std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
        if(subtexel) {
            CheckSubtexelFilter(*runtime,*viewport);
            delete viewport;delete runtime;return 0;
        }
        CheckReceiverRayCulling(*runtime,*viewport,false);
        CheckReceiverRayCulling(*runtime,*viewport,true);
        auto* scene=runtime->CreateScene("Directional shadow GPU checks");
        auto* receiver=MeshObject(*scene,"Receiving plane",1);
        auto* caster=MeshObject(*scene,"Off-camera casting cube",2);
        caster->GetTransform()->SetLocalPosition({2.7f,0,2});Check(caster->SetLayer(1),"Cannot assign casting layer");
        auto* lightParent=scene->CreateGameObject("Light parent");
        auto* sunObject=scene->CreateGameObject("Sun",lightParent);auto* sun=sunObject->AddComponent<ILightComponent>();
        // Rays follow +Z: 225 degrees gives surface-to-light (+X,0,+Z).
        Check(sun&&sunObject->GetTransform()->SetLocalRotation(Yaw(225)),"Cannot create/aim shadow light");
        auto settings=sun->GetSettings();settings.Intensity=.5f;settings.CullingMask=3;
        settings.Shadows.Enabled=false;settings.Shadows.Resolution=512;settings.Shadows.Distance=20;
        settings.Shadows.CascadeCount=1;settings.Shadows.Strength=1;
        settings.Shadows.DepthBias=.5f;settings.Shadows.NormalBias=1;settings.Shadows.Soft=false;
        Check(sun->SetSettings(settings),"Cannot configure shadow light");
        EnvironmentLightingSettings environment;environment.Mode=AmbientLightMode::Color;environment.AmbientColor={.04f,.04f,.04f,1};
        Check(scene->SetEnvironmentLighting(environment),"Cannot set shadow-test ambient");
        RenderView view;view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};view.Camera.Position={0,0,5};
        view.Camera.Projection.Projection=CameraProjection::Orthographic;view.Camera.Projection.OrthographicHeight=4;
        view.Camera.Projection.NearPlane=.1f;view.Camera.Projection.FarPlane=30;
        Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim shadow camera");
        const auto baseline=Render(*viewport,view);
        Check(baseline.Statistics.VisibleObjects==1&&baseline.Statistics.ShadowDrawCalls==0,
            "Fixture must render only the receiving plane, with its caster outside the camera frustum");

        Frame hard;
        for(unsigned count:{1u,2u,4u}){
            settings.Shadows.Enabled=true;settings.Shadows.CascadeCount=count;settings.Shadows.Soft=false;
            Check(sun->SetSettings(settings),"Cannot enable cascade configuration");
            hard=Render(*viewport,view);EffectiveShadow(baseline,hard,"Hard cascades");
            Check(caster->SetLayer(2),"Cannot leave the light mask");
            const auto layerExcluded=Render(*viewport,view);
            Check(!layerExcluded.Statistics.SceneSnapshotRebuilds&&Difference(layerExcluded,baseline)==0,
                  "Layer-only change rebuilt the scene or left a stale shadow");
            Check(caster->SetLayer(1),"Cannot return to the light mask");
            const auto layerRestored=Render(*viewport,view);
            Check(!layerRestored.Statistics.SceneSnapshotRebuilds&&Difference(layerRestored,hard)==0,
                  "Returning to the light mask did not restore the original shadow");
            // The cube is outside the color frustum. Its shadow must still
            // disappear and return on leaf activation, including after a move.
            const auto originalPosition=caster->GetTransform()->GetLocalPosition();
            caster->SetActive(false);
            const auto hidden=Render(*viewport,view);
            Check(!hidden.Statistics.SceneSnapshotRebuilds&&Difference(hidden,baseline)==0,
                "Inactive caster rebuilt the scene or left its shadow on the receiver");
            caster->GetTransform()->SetLocalPosition({5,0,2});
            Check(Difference(Render(*viewport,view),baseline)==0,
                "Moving the inactive caster changed receiver pixels");
            caster->GetTransform()->SetLocalPosition(originalPosition);
            caster->SetActive(true);
            const auto restored=Render(*viewport,view);
            Check(!restored.Statistics.SceneSnapshotRebuilds&&restored.Statistics.ShadowDrawCalls>0&&
                Difference(hard,restored)==0,"Reactivation did not restore the original shadow");
            if(count==4)Test::CheckTranslatedFrame(*viewport,view,"directional cascades");
            Check(hard.Statistics.ShadowMapUpdates>0&&hard.Statistics.ShadowDrawCalls>0&&hard.Statistics.ShadowCascadeCount==count,
                "Shadow pass counters did not describe the selected cascade configuration");
            const auto cached=Render(*viewport,view);
            Check(cached.Statistics.ShadowMapUpdates==0&&cached.Statistics.ShadowDrawCalls==0&&Difference(hard,cached)==0,
                "Unchanged camera/scene redrew its shadow atlas or changed the cached image");
            auto clearOnly=view;clearOnly.DrawScene=false;
            Check(viewport->Render(clearOnly)&&viewport->GetStatistics().DrawCalls==0,"Clear-only frame rendered scene geometry");
            const auto resumed=Render(*viewport,view);
            Check(resumed.Statistics.ShadowMapUpdates==0&&Difference(hard,resumed)==0,
                "Clear-only frame disabled or destroyed a reusable shadow atlas");
            settings.Shadows.Soft=true;Check(sun->SetSettings(settings),"Cannot enable PCF");
            const auto soft=Render(*viewport,view);EffectiveShadow(baseline,soft,"Soft cascades");
        }
        CheckShadowSamplingControls(*sun,*viewport,view,baseline,settings.Shadows);
        CheckRadialShadowPixels(*sun,*viewport,view,*caster->GetComponent<IMeshRendererComponent>());
        CheckPrimaryShadowFootprint(*sun,*viewport,view);

        settings.Shadows.CascadeCount=1;settings.Shadows.Soft=false;Check(sun->SetSettings(settings),"Cannot restore hard shadow");
        hard=Render(*viewport,view);const auto originalRegion=Darkened(baseline,hard);
        settings.Shadows.Strength=0;Check(sun->SetSettings(settings),"Cannot disable shadow strength");
        const auto zeroStrength=Render(*viewport,view);
        Check(Difference(baseline,zeroStrength)==0,"Zero strength retained darkening");
        settings.Shadows.Strength=1;settings.Shadows.Enabled=false;Check(sun->SetSettings(settings),"Cannot disable shadow pass");
        const auto disabled=Render(*viewport,view);
        Check(Difference(baseline,disabled)==0&&disabled.Statistics.ShadowDrawCalls==0,"Disabled shadows retained sampling or pass work");

        // Excluding layer 1 must remove the invisible caster without removing
        // illumination of the receiving plane in layer 0.
        settings.Shadows.Enabled=true;settings.CullingMask=1;Check(sun->SetSettings(settings),"Cannot exclude casting layer");
        const auto excluded=Render(*viewport,view);
        Check(Difference(baseline,excluded)<16,"Light layer exclusion left the excluded object's shadow");
        settings.CullingMask=3;Check(sun->SetSettings(settings),"Cannot restore casting layer");
        EffectiveShadow(baseline,Render(*viewport,view),"Restored casting layer");

        // The light's parent rotation changes both the illumination and shadow
        // direction. Compare against its own unshadowed image, not a brighter
        // image taken under the old light orientation.
        Check(lightParent->GetTransform()->SetLocalRotation(Yaw(15)),"Cannot rotate shadow light parent");
        settings.Shadows.Enabled=false;sun->SetSettings(settings);const auto rotatedBaseline=Render(*viewport,view);
        settings.Shadows.Enabled=true;sun->SetSettings(settings);const auto rotated=Render(*viewport,view);
        EffectiveShadow(rotatedBaseline,rotated,"Rotated light parent");
        const auto rotatedRegion=Darkened(rotatedBaseline,rotated);
        Check(rotated.Statistics.ShadowMapUpdates>0&&std::fabs(rotatedRegion.CenterX-originalRegion.CenterX)>25,
            "Parent rotation left the old light-space projection/sampling coordinates");

        lightParent->GetTransform()->SetLocalRotation({});const auto beforeResource=Render(*viewport,view);
        provider.CubeHalfSize=.65f;++provider.Revision;const auto newResource=Render(*viewport,view);
        EffectiveShadow(baseline,newResource,"Changed provider mesh");
        Check(newResource.Statistics.ShadowMapUpdates>0&&Difference(beforeResource,newResource)>100&&
            Darkened(baseline,newResource).Count>Darkened(baseline,beforeResource).Count,
            "Resource revision retained old casting geometry/derived bounds/atlas");
        caster->GetTransform()->SetLocalPosition({3,0,2});const auto moved=Render(*viewport,view);
        Check(moved.Statistics.ShadowMapUpdates>0&&Difference(newResource,moved)>100,
            "Caster transform mutation did not update the atlas and projected shadow");

        view.Camera.Position={.25f,0,5};Check(TryMakeLookAt(view.Camera.Position,{.25f,0,0},{0,1,0},view.Camera.View),"Cannot move shadow camera");
        view.ReuseShadowsWhileNavigating=true;
        const auto navigating=Render(*viewport,view);
        Check(navigating.Statistics.ShadowMapUpdates==0&&navigating.Statistics.ShadowDrawCalls==0,
            "Interactive camera movement rebuilt an otherwise valid shadow atlas");
        EffectiveShadow(baseline,navigating,"Shadow atlas during camera navigation");
        view.ReuseShadowsWhileNavigating=false;
        const auto cameraChanged=Render(*viewport,view);
        Check(cameraChanged.Statistics.ShadowMapUpdates>0,"Ending navigation retained the old cascade fit");
        view.ReuseShadowsWhileNavigating=true;
        view.Camera.Projection.OrthographicHeight=4.25f;
        const auto projectionChanged=Render(*viewport,view);
        Check(projectionChanged.Statistics.ShadowMapUpdates>0,"Navigation reused shadows after a projection change");
        caster->GetTransform()->SetLocalPosition({2.8f,0,2});
        const auto casterChanged=Render(*viewport,view);
        Check(casterChanged.Statistics.ShadowMapUpdates>0,"Navigation reused shadows after a caster change");
        Check(viewport->Resize(192,256,error),error);
        const auto resizing=Render(*viewport,view);
        Check(resizing.Statistics.Width==192&&resizing.Statistics.Height==256&&resizing.Statistics.ShadowMapUpdates==0,
            "Interactive resize did not render at the new extent using cached shadows");
        view.ReuseShadowsWhileNavigating=false;
        const auto resized=Render(*viewport,view);
        Check(resized.Statistics.ShadowMapUpdates>0,"Ending resize retained the old cascade fit");
        Check(Render(*viewport,view).Statistics.ShadowMapUpdates==0,"Stable extent kept rebuilding shadows");

        Check(viewport->Resize(256,256,error),error);
        Check(receiver->SetStaticFlags(StaticFlags::ShadowCasterStatic)&&caster->SetStaticFlags(StaticFlags::ShadowCasterStatic),
            "Cannot mark the cascade retention fixture static");
        view.ReuseShadowsWhileNavigating=false;
        view.Camera.Projection={};
        view.Camera.Projection.FarPlane=50;
        const auto aim=[&](float x) {
            view.Camera.Position={x,0,20};
            Check(TryMakeLookAt(view.Camera.Position,{x,0,0},{0,1,0},view.Camera.View),"Cannot aim cascade retention camera");
        };
        settings.Shadows.Enabled=false;
        settings.Shadows.CacheStaticCasters=true;
        settings.Shadows.CascadeCount=4;
        settings.Shadows.Distance=50;
        settings.Shadows.Soft=true;
        Check(sun->SetSettings(settings),"Cannot configure cascade retention baseline");
        aim(3);
        const auto unshadowedShifted=Render(*viewport,view);
        settings.Shadows.Enabled=true;
        Check(sun->SetSettings(settings),"Cannot enable static cascade retention fixture");
        aim(0);
        const auto initialCascades=Render(*viewport,view);
        Check(initialCascades.Statistics.StaticShadowCascadesUpdated==4,"Initial atlas missed a static cascade");
        aim(3);
        const auto shiftedCascades=Render(*viewport,view);
        Check(shiftedCascades.Statistics.StaticShadowCascadesUpdated==1,
            "Small lateral camera motion rebuilt all static cascades");
        Check(Darkened(unshadowedShifted,shiftedCascades).Count>30,
            "Updating the nearest cascade erased the retained distant shadow");
        const auto cachedShifted=Render(*viewport,view);
        Check(cachedShifted.Statistics.StaticShadowCascadesUpdated==0&&Difference(shiftedCascades,cachedShifted)==0,
            "Partial update was not retained in the next unchanged frame");
        Check(caster->SetLayer(2),"Cannot exclude the cached static caster");
        const auto noStatic=Render(*viewport,view);
        // This shifted camera also sees the cube itself. Its own lighting
        // changes with the layer, so compare against cold extraction with
        // the same excluded cube and all fixture layers still in view.
        auto coldView=view;
        coldView.Camera.Projection.CullingMask=7;
        const auto coldExcluded=Render(*viewport,coldView);
        Check(!noStatic.Statistics.SceneSnapshotRebuilds&&coldExcluded.Statistics.SceneSnapshotRebuilds==1&&
              Difference(noStatic,coldExcluded)<16&&Difference(noStatic,shiftedCascades)>30,
              "Static light mask exit did not match cold extraction");
        Render(*viewport,view);
        Check(caster->SetLayer(1),"Cannot restore the cached static caster");
        const auto restoredStatic=Render(*viewport,view);
        Check(!restoredStatic.Statistics.SceneSnapshotRebuilds&&Darkened(unshadowedShifted,restoredStatic).Count>30,
            "Static caster did not return to the light mask");
        Check(Render(*viewport,view).Statistics.StaticShadowCascadesUpdated==0,
            "Restored static caster did not return to ordinary caching");
        sun->RequestShadowRefresh();
        const auto refreshedCascades=Render(*viewport,view);
        Check(refreshedCascades.Statistics.StaticShadowCascadesUpdated==4,
            "Manual refresh of a stationary view did not redraw all four cascades");
        Check(Render(*viewport,view).Statistics.StaticShadowCascadesUpdated==0,
            "Manual refresh did not return to ordinary cascade caching");
        for(const Vector3 direction: {Vector3{1,.2f,0},Vector3{0,-.3f,1},Vector3{-1,0,0},Vector3{0,0,-1}}) {
            Check(TryMakeLookAt(view.Camera.Position,view.Camera.Position+direction,{0,1,0},view.Camera.View),
                "Cannot rotate cascade retention camera");
            const auto turned=Render(*viewport,view);
            Check(turned.Statistics.StaticShadowCascadesUpdated==0,
                "Turning at a fixed camera position repainted a radial cascade");
        }

        CheckLayeredShadows(*runtime,*viewport,provider);
        CheckScrollingShadows(*runtime,*viewport,provider,ShadowFilterQuality::Medium);
        CheckScrollingShadows(*runtime,*viewport,provider,ShadowFilterQuality::High);
        CheckMixedCasterVisibility(*runtime,*viewport);
        CheckOpaqueShadowRanges(*runtime,*viewport);
        CheckObjectShadowControls(*runtime,*viewport,false);
        CheckObjectShadowControls(*runtime,*viewport,true);
        CheckSkinnedShadowInstancing(*runtime,*viewport,false);
        CheckSkinnedShadowInstancing(*runtime,*viewport,true);
        CheckMaskedVegetationShadows(*runtime,*viewport,false);
        CheckMaskedVegetationShadows(*runtime,*viewport,true);
        (void)receiver;delete viewport;viewport=nullptr;delete runtime;runtime=nullptr;
        std::cout<<"PASS directional shadows GPU: cast/receive controls for rigid, skinned and instanced meshes, cascade fitting, filter quality, fade, update policies, one-shot refresh and atlas reuse\n";
        return 0;
    }catch(const std::exception& failure){std::cerr<<"FAIL "<<failure.what()<<'\n';delete viewport;delete runtime;return 1;}
}
