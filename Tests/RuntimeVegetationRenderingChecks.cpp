#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "RuntimeVegetationEffectsApi.h"
#include "VegetationTestGeometry.h"
#include <bit>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

using namespace GRuntime;
namespace {
const std::string Guid="0123456789abcdef0123456789abcdef";
void Check(bool condition,const std::string& message) {
    if(!condition)throw std::runtime_error(message);
}
using VegetationTestGeometry::Append;
using VegetationTestGeometry::RoundedMesh;
class Resources final:public IRuntimeResourceProvider {
public:
    struct StreamCell {
        TerrainVegetationData Data;
        std::uint64_t Revision=1;
    };
    std::array<StreamCell,4> Cells;
    std::uint64_t PrototypeRevision=1;
    static ResourceReference CellKey(unsigned i) {
        auto guid=Guid;
        guid.front()=char('1'+i);
        return {guid,1};
    }
    std::uint64_t Revision=1;
    std::uint64_t MeshRevision=1;
    unsigned Rings=64;
    unsigned DeferredPrefetches=0;
    bool CustomRed=false;
    bool AlternateTint=false;
    std::uint64_t TintLoadRevision=0;
    std::uint64_t SurfaceRevision=1;
    unsigned SurfaceMaterialLoads=0,SurfaceTextureLoads=0;
    std::uint64_t GetRevision()const override{return Revision;}
    std::uint64_t GetResourceRevision(const ResourceReference& ref)const override {
        if(ref.Guid!=Guid) {
            for(unsigned i=0;i<Cells.size();++i)if(ref==CellKey(i))return Cells[i].Revision;
            if(ref==CellKey(4))return PrototypeRevision;
        }
        if(ref.LocalID==93)return SurfaceRevision;
        return ref.LocalID==4?MeshRevision:ref.LocalID==11?Revision:1;
    }
    bool LoadVegetationCell(const ResourceReference& ref,TerrainVegetationData& data,std::string& error) override {
        for(unsigned i=0;i<Cells.size();++i)if(ref==CellKey(i)) {
            data=Cells[i].Data;
            data.Prototype=CellKey(4);
            return true;
        }
        error="Unknown test vegetation cell";
        return false;
    }
    bool LoadMesh(const ResourceReference& ref,MeshRenderData& mesh,std::string&)override {
        if(ref.LocalID==4){mesh=RoundedMesh(Rings);return true;}
        if(ref.LocalID==5) {
            // More than 1440 boundary edges remain after every legal collapse.
            // The two derived meshes should be identical despite a real reduction.
            constexpr unsigned columns=768;
            mesh={};
            mesh.VertexStride=24;
            mesh.VertexCount=3*(columns+1);
            for(unsigned row=0;row<3;++row)for(unsigned i=0;i<=columns;++i) {
                for(float value:{float(i)*4.f/columns-2.f,2.f*row-2.f,0.f,0.f,0.f,1.f})
                    Append(mesh.Bytes,std::bit_cast<std::uint32_t>(value));
            }
            mesh.IndexOffset=mesh.Bytes.size();
            for(unsigned row=0;row<2;++row)for(unsigned i=0;i<columns;++i) {
                const auto a=row*(columns+1)+i,b=a+columns+1;
                for(unsigned v:{a,a+1,b,b,a+1,b+1})Append(mesh.Bytes,v);
            }
            mesh.IndexCount=columns*12;
            mesh.Sections={{0,mesh.IndexCount,0}};
            mesh.LocalBounds={{},{2,2,.01f}};
            return true;
        }
        mesh={};
        // Two adjacent quads make both material slots visible in every plant.
        // Mesh 1 is the ordinary receiving plane painted with one material.
        const bool receiver=ref.LocalID==1;
        mesh.VertexStride=24;
        if(ref.LocalID==6){mesh.VertexStride=32;mesh.UVOffset=24;}
        mesh.VertexCount=receiver?4:8;
        for(unsigned i=0;i<mesh.VertexCount;++i) {
            const float x=(i%4==0||i%4==3)?-1.f:1.f;
            const float y=(i%4<2)?-1.f:1.f;
            const float px=receiver?x*4.f:x*.18f+(i<4?-.18f:.18f);
            for(float value:{px,y*(receiver?4.f:.28f),0.f,0.f,0.f,1.f})
                Append(mesh.Bytes,std::bit_cast<std::uint32_t>(value));
            if(ref.LocalID==6)for(float value:{(x+1)*.5f,(y+1)*.5f})
                Append(mesh.Bytes,std::bit_cast<std::uint32_t>(value));
        }
        mesh.IndexOffset=mesh.Bytes.size();
        for(unsigned quad=0;quad<mesh.VertexCount/4;++quad) {
            // Mesh 3 leaves the upper-left triangle of its second quad empty.
            const unsigned count=ref.LocalID==3&&quad==1?3:6;
            const unsigned corners[]={0,1,2,0,2,3};
            mesh.Sections.push_back({mesh.IndexCount,count,quad});
            for(unsigned i=0;i<count;++i)Append(mesh.Bytes,quad*4+corners[i]);
            mesh.IndexCount+=count;
        }
        mesh.LocalBounds={{},{receiver?4.f:.36f,receiver?4.f:.28f,0.f}};
        return true;
    }
    bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& material,std::string&)override {
        material={};
        material.EnableGPUInstancing=false;
        material.ShadingModel=MaterialShadingModel::Lit;
        material.SpecularHighlights=false;
        material.Roughness=1;
        material.DoubleSided=true;
        if(ref.LocalID==11) {
            TintLoadRevision=Revision;
            material.BaseColor=AlternateTint?Color{.02f,.08f,.85f,1}:Color{.85f,.02f,.01f,1};
            if(CustomRed) {
                material.ShadingModel=MaterialShadingModel::Preview;
                material.Shader={Guid,90};
            }
        } else if(ref.LocalID==12)material.BaseColor={.02f,.8f,.02f,1};
        else if(ref.LocalID==13) {
            ++SurfaceMaterialLoads;
            material.BaseColor={.9f,.9f,.9f,1};
            material.Textures.push_back({"ORMTexture",{Guid,93}});
        }
        else if(ref.LocalID==14||ref.LocalID==15) {
            material.EnableGPUInstancing=true;
            material.BaseColor=ref.LocalID==14?Color{.8f,.1f,.1f,1}:Color{.1f,.8f,.1f,1};
        }
        else if(ref.LocalID==91)material.BaseColorTexture={Guid,92};
        else material.BaseColor={.5f,.5f,.5f,1};
        return true;
    }
    bool ResolveTexturePrefetch(const ResourceReference& reference,TexturePrefetchSource&)override {
        if(reference==ResourceReference{Guid,92})++DeferredPrefetches;
        return false;
    }
    bool LoadTexture(const ResourceReference& ref,TextureRenderData& texture,std::string& error)override {
        if(ref==ResourceReference{Guid,93}) {
            ++SurfaceTextureLoads;
            texture={};texture.Width=texture.Height=1;texture.SRGB=false;
            texture.Pixels={std::uint8_t(SurfaceRevision%2?255:0),255,0,255};
            return true;
        }
        texture={};error="Unexpected texture request";return false;
    }
};

Mat4 Translation(float x,float y,float z) {
    Mat4 transform;transform(0,3)=x;transform(1,3)=y;transform(2,3)=z;return transform;
}
struct Frame {
    RenderStatistics Stats;
    std::vector<std::uint8_t> Pixels;
};
Frame Render(IRuntimeViewport& viewport,const RenderView& view) {
    const bool rendered=viewport.Render(view);Check(rendered,viewport.GetLastError());
    Frame frame{viewport.GetStatistics(),{}};
    std::string error;
    const bool read=viewport.ReadPixels(frame.Pixels,error);Check(read,error);
    Check(frame.Pixels.size()==128*128*4,"Wrong vegetation readback extent");
    return frame;
}

void CheckStreamSlots(IGRuntime& runtime,IRuntimeViewport& viewport,Resources& resources) {
    auto* scene=runtime.CreateScene("Mixed streaming slots");
    constexpr double anchor=100000.0005;
    std::array<IGameObject*,4> hosts{};
    std::string error;
    const auto addHost=[&](unsigned i) {
        auto* node=hosts[i]=scene->CreateGameObject("Cell "+std::to_string(i));
        node->GetTransform()->SetLocalPosition({anchor+i-1.5,0,0});
        TerrainVegetationData binding;
        binding.Cell=Resources::CellKey(i);
        binding.BoundsMin={-.4f,-1,1};
        binding.BoundsMax={.4f,1,1};
        binding.StreamDistance=std::sqrt(17.f);
        auto& data=resources.Cells[i].Data;
        data.Source={Guid,20};
        TerrainVegetationPart part;
        part.Mesh={Guid,2};part.Materials={{Guid,11},{Guid,12}};
        data.Parts={part};
        data.Instances={{i*10+1,Translation(0,-.55f,1)},{i*10+2,Translation(0,.55f,1)}};
        Check(node->AddComponent<ITerrainVegetationComponent>()->SetData(binding,error),error);
    };
    addHost(0);
    // Interleave the ordinary mesh and inline group with streamed blocks so
    // both of their CPU addresses change when the front cell is evicted.
    auto* floor=scene->CreateGameObject("Receiver");
    floor->GetTransform()->SetLocalPosition({anchor,0,0});
    floor->AddComponent<IMeshComponent>()->SetMesh({Guid,1});
    auto* renderer=floor->AddComponent<IMeshRendererComponent>();
    Check(renderer->SetMaterials({{Guid,10}})&&renderer->SetShadowCastingMode(ShadowCastingMode::Off),"Set receiver");
    addHost(1);
    auto* permanent=scene->CreateGameObject("Inline");
    permanent->GetTransform()->SetLocalPosition({anchor,0,0});
    auto inlineData=resources.Cells[1].Data;
    inlineData.Instances={{99,Translation(0,1.4f,1)}};
    Check(permanent->AddComponent<ITerrainVegetationComponent>()->SetData(inlineData,error),error);
    addHost(2);addHost(3);
    auto* sun=scene->CreateGameObject("Sun");
    const float angle=DegreesToRadians(203.f)*.5f;
    sun->GetTransform()->SetLocalRotation({0,std::sin(angle),0,std::cos(angle)});
    auto* light=sun->AddComponent<ILightComponent>();
    auto settings=light->GetSettings();
    settings.Intensity=.5f;settings.Shadows.Enabled=true;settings.Shadows.CacheStaticCasters=true;
    settings.Shadows.Distance=14;settings.Shadows.CascadeCount=1;settings.Shadows.Resolution=512;
    Check(light->SetSettings(settings),"Set streaming shadow light");
    RenderView view;view.Scene=scene;view.DrawGrid=false;
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;
    unsigned frames=0;
    const auto step=[&](const char* label,double x,int writes) {
        view.Camera.Position={anchor+x,0,5};
        Check(TryMakeLookAt(view.Camera.Position,{anchor+x,0,0},{0,1,0},view.Camera.View),"Aim stream camera");
        const auto frame=Render(viewport,view);
        const auto& stats=frame.Stats;
        if(writes>=0)Check(stats.InstanceTransformUploadBytes==128u*writes&&!stats.SceneSnapshotRebuilds,
            std::string(label)+" unexpected upload="+std::to_string(stats.InstanceTransformUploadBytes)+
            " rebuilds="+std::to_string(stats.SceneSnapshotRebuilds));
        // A new viewport has no previously assigned slots, cached color draws
        // or shadow atlas. Compare the entire result with this cold reference.
        std::unique_ptr<IRuntimeViewport> fresh(runtime.CreateOffscreenRenderer(128,128,&resources,error));
        Check(bool(fresh),error);
        const auto cold=Render(*fresh,view);
        Check(frame.Pixels==cold.Pixels&&stats.VisibleVegetationInstances==cold.Stats.VisibleVegetationInstances&&
              stats.VisibleObjects==cold.Stats.VisibleObjects&&stats.SkippedObjects==cold.Stats.SkippedObjects&&
              stats.InstancedDrawCalls==cold.Stats.InstancedDrawCalls&&stats.Triangles==cold.Stats.Triangles,
              std::string(label)+" stale resident geometry, shadow, or statistics");
        for(int i=0;i<4;++i) {
            WorldBounds a,b;
            const auto id=hosts[i]->GetInstanceID();
            const bool loaded=fresh->GetWorldBounds(scene,id,b);
            Check(viewport.GetWorldBounds(scene,id,a)==loaded&&(!loaded||a.Center==b.Center),
                std::string(label)+" stale group bounds");
            const WorldRay ray{{anchor+i-1.55,.55,5},{0,0,-1}};
            SceneRaycastHit hit,expected;
            Check(viewport.Raycast(scene,ray,hit)&&fresh->Raycast(scene,ray,expected)&&
                hit.ObjectID==expected.ObjectID&&hit.InstanceID==expected.InstanceID&&hit.PartIndex==expected.PartIndex,
                std::string(label)+" stale CPU pick indices");
        }
        const auto idle=Render(viewport,view);
        Check(idle.Pixels==frame.Pixels&&!idle.Stats.InstanceTransformUploadBytes&&!idle.Stats.SceneSnapshotRebuilds,
            std::string(label)+" unstable idle draw");
        ++frames;
        return stats.SceneSnapshotRebuilds;
    };
    step("initial",-.5,-1);
    step("evict first",0,0);
    step("reuse freed range",.5,2);
    auto& cell=resources.Cells[1];
    cell.Data.Instances[1].LocalTransform(1,3)=.35f;
    ++cell.Revision;
    step("same count edit",.5,1);
    cell.Data.Instances[1].ID=1001;
    ++cell.Revision;
    step("identity change",.5,0);
    std::swap(cell.Data.Instances[0],cell.Data.Instances[1]);
    ++cell.Revision;
    step("instance reorder",.5,2);
    for(auto& source:resources.Cells)std::swap(source.Data.Parts[0].Materials[0],source.Data.Parts[0].Materials[1]);
    ++resources.PrototypeRevision;
    step("material change",.5,0);
    floor->GetTransform()->SetLocalPosition({anchor,.05,0});
    step("simultaneous actor motion and eviction",0,1);
    step("return",-.5,2);
    hosts[1]->GetTransform()->SetLocalPosition({anchor-.5,.1,0});
    step("move occupied cell",-.5,2);
    cell.Data.Instances.push_back({77,Translation(.02f,0,1.1f)});
    ++cell.Revision;
    step("changed size",-.5,-1);
    step("all streamed cells out",3.5,0);
    step("reload",.5,-1);
    step("evict after reload",0,0);
    auto* marker=runtime.CreateGameObject("Between stream hosts");
    marker->AddComponent<IMeshComponent>()->SetMesh({Guid,2});
    auto* markerRenderer=marker->AddComponent<IMeshRendererComponent>();
    Check(markerRenderer->SetMaterials({{Guid,11},{Guid,12}}),"Marker materials");
    marker->GetTransform()->SetLocalPosition({0,.15,1});
    Check(floor->AddChild(marker,false),"Cannot insert between stream hosts");
    for(unsigned i=0;i<2200;++i) {
        marker->GetTransform()->SetLocalPosition({0,i%2?.15:.25,1});
        floor->GetTransform()->SetLocalPosition({anchor,i%2?.05:0,0});
    }
    Check(!step("insert while streaming",.5,-1),"Inserted mesh lost stream membership");
    step("evict across inserted mesh",0,0);
    step("reload across inserted mesh",-.5,-1);
    Check(runtime.DestroyScene(scene),"Release streaming fixture");
    std::cout<<"Mixed stream 100km frames="<<frames<<" cold RGBA/visibility/picking differences=0\n";
}

void CheckDistanceLOD(IGRuntime& runtime,IRuntimeViewport& viewport,Resources& resources) {
    auto* lod=dynamic_cast<IVegetationLODView*>(&viewport);
    Check(lod,"Viewport did not expose vegetation LOD control");
    auto* scene=runtime.CreateScene("Vegetation distance LOD");
    auto* owner=scene->CreateGameObject("Group");
    auto* group=owner->AddComponent<ITerrainVegetationComponent>();
    TerrainVegetationData data;data.Source={Guid,20};
    TerrainVegetationPart part;part.Mesh={Guid,4};part.Materials={{Guid,11},{Guid,12}};
    data.Parts.push_back(part);
    data.Instances={{1,Translation(-2,0,0)},{2,Translation(2,0,0)}};
    std::string error;
    const auto published=group->SetData(data,error);Check(published,error);
    RenderView view;view.Scene=scene;view.DrawGrid=false;
    const auto aim=[&](float z) {
        view.Camera.Position={0,0,z};
        Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"LOD camera");
    };
    using Levels=std::array<std::uint32_t,3>;
    const auto levels=[&]{return lod->GetVegetationLODStatistics().VisibleInstances;};
    aim(25);
    lod->SetVegetationLODEnabled(false);
    const auto reference=Render(viewport,view);
    Check(reference.Stats.Triangles==2*4*resources.Rings*resources.Rings,"Full detail triangle count");
    lod->SetVegetationLODEnabled(true);
    Check(Render(viewport,view).Pixels==reference.Pixels&&levels()==Levels{2,0,0},"Near LOD must reproduce the source frame");
    aim(70);
    const auto middle=Render(viewport,view);
    Check(levels()==Levels{0,2,0}&&middle.Stats.VisibleVegetationInstances==2&&middle.Stats.Triangles<reference.Stats.Triangles,
        "The camera did not switch both plants to medium detail");
    const auto transition=[&](float distance,Levels primary,std::uint64_t triangles) {
        aim(distance);
        const auto frame=Render(viewport,view);
        Check(levels()==primary&&frame.Stats.VisibleVegetationInstances==2&&frame.Stats.Triangles==triangles&&
            !frame.Stats.InstanceTransformUploadBytes,"Automatic transition lost an LOD, double counted a plant, or uploaded poses");
    };
    transition(59,{2,0,0},reference.Stats.Triangles+middle.Stats.Triangles);
    transition(61,{0,2,0},reference.Stats.Triangles+middle.Stats.Triangles);
    aim(95);
    const auto far=Render(viewport,view);
    Check(levels()==Levels{0,0,2}&&far.Stats.VisibleVegetationInstances==2&&far.Stats.Triangles<middle.Stats.Triangles,
        "The camera did not switch both plants to far detail");
    Check(Render(viewport,view).Pixels==far.Pixels&&levels()==Levels{0,0,2},"Idle far-detail counters or pixels changed");
    transition(79,{0,2,0},middle.Stats.Triangles+far.Stats.Triangles);
    transition(81,{0,0,2},middle.Stats.Triangles+far.Stats.Triangles);
    // Moving through solid bands and complementary fades must select
    // exactly the same material sections as an uncached camera.
    for(float z:{84.f,81.25f,80.25f,79.75f,77.f,62.5f,60.25f,60.f,59.5f,56.f}) {
        aim(z);
        const auto warm=Render(viewport,view);
        const auto selected=levels();
        std::unique_ptr<IRuntimeViewport> fresh(runtime.CreateOffscreenRenderer(128,128,&resources,error));
        Check(bool(fresh),error);
        auto* freshLOD=dynamic_cast<IVegetationLODView*>(fresh.get());
        Check(freshLOD,"Cold renderer lacks LOD controls");
        freshLOD->SetVegetationLODEnabled(true);
        const auto cold=Render(*fresh,view);
        Check(warm.Pixels==cold.Pixels&&warm.Stats.Triangles==cold.Stats.Triangles&&
            warm.Stats.DrawCalls==cold.Stats.DrawCalls&&warm.Stats.InstancedInstances==cold.Stats.InstancedInstances&&
            selected==freshLOD->GetVegetationLODStatistics().VisibleInstances&&!warm.Stats.InstanceTransformUploadBytes,
            "Moving LOD selection or material grouping diverged from a cold viewport");
    }
    aim(95);
    Check(Render(viewport,view).Pixels==far.Pixels,"Far frame changed after leaving a transition");
    SceneRaycastHit hit;
    // Reduced facets need not cover the centre seam of the original sphere.
    // Sample the equatorial region, then cast the same ray against the source.
    WorldRay ray{{2,.17,95},{0,0,-1}};
    bool picked=false;
    for(double x:{2.,1.83,2.17,2.31,1.62}) {
        ray.Origin.X=x;
        if(viewport.Raycast(scene,ray,hit)){picked=true;break;}
    }
    Check(picked&&hit.ObjectID==owner->GetInstanceID()&&hit.InstanceID==2&&
          hit.TriangleIndex<far.Stats.Triangles/2,"Far pick did not address a displayed triangle");
    lod->SetVegetationLODEnabled(false);
    Check(Render(viewport,view).Stats.Triangles==reference.Stats.Triangles&&viewport.Raycast(scene,ray,hit)&&
        hit.InstanceID==2&&hit.TriangleIndex>=far.Stats.Triangles/2&&hit.TriangleIndex<reference.Stats.Triangles/2,
        "Disabling simplification did not switch picking to the source equator");
    lod->SetVegetationLODEnabled(true);
    // The same camera observes different LODs when the group moves. The other
    // viewport shares mesh resources but owns its camera and LOD preference.
    owner->GetTransform()->SetLocalPosition({0,0,25});
    Check(Render(viewport,view).Stats.Triangles==middle.Stats.Triangles&&levels()==Levels{0,2,0},"Group move retained an old LOD");
    std::unique_ptr<IRuntimeViewport> other(runtime.CreateOffscreenRenderer(128,128,&resources,error));
    Check(bool(other),error);
    auto* otherLOD=dynamic_cast<IVegetationLODView*>(other.get());
    Check(otherLOD,"Second viewport has no LOD control");
    otherLOD->SetVegetationLODEnabled(false);
    Check(Render(*other,view).Stats.Triangles==reference.Stats.Triangles&&Render(viewport,view).Stats.Triangles==middle.Stats.Triangles,
        "One viewport overwrote another viewport's selected LOD");
    data.Instances[0].LocalTransform=Translation(-2,0,25);
    data.Instances[1].LocalTransform=Translation(2,0,-25);
    const auto moved=group->SetData(data,error);Check(moved,error);
    const auto split=Render(viewport,view);
    Check(levels()==Levels{1,0,1}&&split.Stats.Triangles==(reference.Stats.Triangles+far.Stats.Triangles)/2,
        "Plants on opposite sides of a cell selected a shared LOD");
    Check(TryMakeLookAt(view.Camera.Position,{3,0,25},{0,1,0},view.Camera.View),"Turn LOD camera");
    Check(Render(viewport,view).Stats.Triangles==split.Stats.Triangles&&levels()==Levels{1,0,1},
        "Rotating in place changed the distance LOD");
    // Replacing the source under the same reference retires both derived meshes.
    resources.Rings=2;++resources.MeshRevision;++resources.Revision;
    const auto revised=Render(viewport,view);
    Check(revised.Stats.Triangles==32&&levels()==Levels{}&&Render(*other,view).Pixels==revised.Pixels,
        "A shared derived mesh survived its source revision");
    resources.Rings=64;++resources.MeshRevision;++resources.Revision;
    Check(Render(viewport,view).Stats.Triangles==split.Stats.Triangles&&levels()==Levels{1,0,1},"Reload failed to restore derived detail");
    auto* sun=scene->CreateGameObject("LOD shadows")->AddComponent<ILightComponent>();
    auto lighting=sun->GetSettings();
    lighting.Shadows.Enabled=true;lighting.Shadows.CascadeCount=1;
    lighting.Shadows.Resolution=256;lighting.Shadows.Distance=200;
    Check(sun->SetSettings(lighting),"Configure LOD shadow receiver volume");
    view.ReuseShadowsWhileNavigating=true;
    lod->SetVegetationLODEnabled(false);
    const auto originalShadow=Render(viewport,view);
    lod->SetVegetationLODEnabled(true);
    const auto reducedShadow=Render(viewport,view);
    Check(originalShadow.Stats.ShadowDrawCalls==2&&reducedShadow.Stats.ShadowDrawCalls==4,
        "Shadow pass did not separate close and far material sections after LOD invalidated the navigation cache");
    Check(Render(viewport,view).Stats.ShadowMapUpdates==0,"Stationary shadow map failed to cache after LOD change");
    view.DrawScene=false;Render(viewport,view);
    Check(levels()==Levels{},"A UI-only frame reported stale LOD counts");
    std::cout<<"LOD GPU: source/middle/far triangles per plant "<<reference.Stats.Triangles/2<<'/'
        <<middle.Stats.Triangles/2<<'/'<<far.Stats.Triangles/2<<", source/mixed shadow submissions "
        <<originalShadow.Stats.ShadowDrawCalls<<'/'<<reducedShadow.Stats.ShadowDrawCalls<<'\n';
    // A protected outline can leave both budgets at the same mesh. Verify
    // that neither colour nor shadow submits it twice in the transition.
    view.DrawScene=true;
    owner->GetTransform()->SetLocalPosition({0,0,0});
    data.Parts[0].Mesh={Guid,5};
    data.Parts[0].Materials={{Guid,11}};
    data.Instances={{1,Translation(0,0,0)}};
    Check(group->SetData(data,error),error);
    view.ReuseShadowsWhileNavigating=false;
    aim(70);
    const auto protectedMiddle=Render(viewport,view);
    Check(protectedMiddle.Stats.Triangles<3072&&protectedMiddle.Stats.Triangles>1440&&levels()==Levels{0,1,0},
        "Open sheet did not retain its perimeter");
    for(float d:{79.f,81.f,96.f}) {
        aim(d);
        const auto frame=Render(viewport,view);
        Check(frame.Stats.Triangles==protectedMiddle.Stats.Triangles&&frame.Stats.ShadowDrawCalls==1&&
            levels()==(d<80?Levels{0,1,0}:Levels{0,0,1}),"A repeated LOD was submitted twice or lost its level");
        const WorldRay sheetRay{{.325,.43,d},{0,0,-1}};
        Check(viewport.Raycast(scene,sheetRay,hit)&&hit.InstanceID==1&&hit.TriangleIndex<frame.Stats.Triangles,
            "Identical LOD picking diverged from drawing");
    }
    Check(runtime.DestroyScene(scene),"Destroy LOD fixture");
}
void CheckAuthoredRanges(IGRuntime& runtime,IRuntimeViewport& viewport,const Resources& resources) {
    auto* lod=dynamic_cast<IVegetationLODView*>(&viewport);
    Check(lod,"Missing automatic LOD control");
    auto* effects=dynamic_cast<IVegetationEffectsView*>(&viewport);
    Check(effects,"Missing vegetation effects");
    const auto defaults=effects->GetVegetationEffects();
    Check(defaults.LODTransitionWidth==4,"Expected a four metre transition band");
    auto hard=defaults;
    hard.LODTransitionWidth=0;
    Check(effects->SetVegetationEffects(hard),"Cannot request hard LOD boundaries");
    auto* scene=runtime.CreateScene("Authored vegetation ranges");
    auto ambient=scene->GetEnvironmentLighting();
    ambient.Mode=AmbientLightMode::Color;
    ambient.AmbientColor={.65f,.65f,.65f,1};
    Check(scene->SetEnvironmentLighting(ambient),"Set range fixture ambient light");
    auto* sun=scene->CreateGameObject("Shadow caster switch")->AddComponent<ILightComponent>();
    auto light=sun->GetSettings();
    light.Shadows.Enabled=true;light.Shadows.CascadeCount=1;
    light.Shadows.Resolution=256;light.Shadows.Distance=200;
    Check(sun->SetSettings(light),"Configure range fixture shadows");
    auto* owner=scene->CreateGameObject("Group");
    auto* group=owner->AddComponent<ITerrainVegetationComponent>();
    const Vector3d offset{100000.0005,0,0};
    owner->GetTransform()->SetLocalPosition(offset);
    TerrainVegetationData data;data.Source={Guid,20};
    // Mesh 4 already has cached automatic levels from CheckDistanceLOD.
    // Offset the parts in opposite directions: only the plant origin can
    // select a single representation at the shared boundary.
    TerrainVegetationPart detailed;
    detailed.Mesh={Guid,4};detailed.Materials={{Guid,11},{Guid,11}};
    detailed.LocalTransform=Translation(.1f,.05f,1.5f);detailed.MaxDistance=95;
    TerrainVegetationPart distant;
    distant.Mesh={Guid,2};distant.Materials={{Guid,12},{Guid,12}};
    distant.LocalTransform=Translation(.1f,.05f,-2);distant.MinDistance=95;
    distant.Casting=ShadowCastingMode::Off;
    TerrainVegetationPart shared;
    shared.Mesh={Guid,3};shared.Materials={{Guid,11},{Guid,12}};
    shared.LocalTransform=Translation(2,0,0);shared.Casting=ShadowCastingMode::Off;
    data.Parts={detailed,distant,shared};
    data.Instances={{99,Translation(0,0,0)}};
    std::string error;
    const auto publish=[&] {const bool ok=group->SetData(data,error);Check(ok,error);};
    publish();
    for(const auto invalid : {std::pair{-1.f,0.f},std::pair{0.f,-1.f},std::pair{4.f,4.f},std::pair{5.f,4.f},
                             std::pair{std::numeric_limits<float>::quiet_NaN(),0.f},
                             std::pair{0.f,std::numeric_limits<float>::infinity()}}) {
        auto bad=data;
        bad.Parts[0].MinDistance=invalid.first;bad.Parts[0].MaxDistance=invalid.second;
        Check(!group->SetData(bad,error)&&!error.empty()&&group->GetData().Parts.size()==data.Parts.size()&&
            group->GetData().Parts[0].MinDistance==0&&group->GetData().Parts[0].MaxDistance==95,
            "Bad part range replaced the current vegetation");
    }
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.ReuseShadowsWhileNavigating=true;
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=8;
    const auto aim=[&](double distance) {
        view.Camera.Position=WorldPoint{}+offset+Vector3d{0,0,distance};
        Check(TryMakeLookAt(view.Camera.Position,WorldPoint{}+offset,{0,1,0},view.Camera.View),"Range camera");
    };
    const auto fullTriangles=4*resources.Rings*resources.Rings+3;
    constexpr unsigned distantTriangles=4+3;
    constexpr unsigned center=(64*128+64)*4;
    // At 95 m the two camera positions round to the same tile-local float.
    // A prepared-frame cache hit must not hide the exact range transition.
    aim(95.-1.e-7);
    const auto before=Render(viewport,view);
    Check(before.Stats.VisibleVegetationInstances==1&&before.Stats.Triangles==fullTriangles&&
        before.Pixels[center]>before.Pixels[center+1]+16&&before.Stats.ShadowDrawCalls==2,
        "Authored source geometry, shared part, or shadow was lost before MaxDistance");
    aim(95);
    const auto at=Render(viewport,view);
    Check(at.Stats.VisibleVegetationInstances==1&&at.Stats.Triangles==distantTriangles&&
        at.Pixels[center+1]>at.Pixels[center]+16&&!at.Stats.InstanceTransformUploadBytes&&
        at.Stats.ShadowDrawCalls==0,"Boundary should switch geometry without uploading plant transforms");
    Check(lod->GetVegetationLODStatistics().VisibleInstances==std::array<std::uint32_t,3>{},
        "Explicit part ranges incorrectly reported automatic simplification");
    // A mesh can start dormant, switch resources and disappear while the
    // color pass keeps the same vegetation slots and the shadow pass skips
    // the entire distant cell. Cross multiple render-origin boundaries.
    auto* marker=scene->CreateGameObject("Map marker");
    marker->GetTransform()->SetLocalPosition(offset+Vector3d{-2,0,1});
    auto* mesh=marker->AddComponent<IMeshComponent>();
    mesh->SetMesh({Guid,2});
    auto* renderer=marker->AddComponent<IMeshRendererComponent>();
    Check(renderer->SetMaterials({{Guid,11},{Guid,12}})&&renderer->SetShadowCastingMode(ShadowCastingMode::Off),
        "Set up dormant marker");
    marker->SetActive(false);
    aim(240);
    Check(Render(viewport,view).Stats.Triangles==distantTriangles,"Inactive marker was drawn");
    aim(236);
    marker->SetActive(true);
    const auto shown=Render(viewport,view);
    Check(!shown.Stats.SceneSnapshotRebuilds&&shown.Stats.Triangles==distantTriangles+4&&
        !shown.Stats.ShadowDrawCalls,"Activating a marker disturbed the distant cell");
    mesh->SetMesh({Guid,3});
    const auto swapped=Render(viewport,view);
    Check(!swapped.Stats.SceneSnapshotRebuilds&&swapped.Stats.Triangles==distantTriangles+3&&
        !swapped.Stats.InstanceTransformUploadBytes,"Changing a marker mesh rebuilt resident vegetation");
    marker->SetActive(false);
    aim(95.-1.e-7);
    const auto returned=Render(viewport,view);
    Check(!returned.Stats.SceneSnapshotRebuilds&&returned.Pixels==before.Pixels&&returned.Stats.ShadowDrawCalls==2,
        "Returning from the far range failed to restore near geometry or shadows");
    aim(95);
    Check(Render(viewport,view).Pixels==at.Pixels,"Range re-entry changed distant pixels");
    SceneRaycastHit hit;
    const WorldRay ray{WorldPoint{}+offset+Vector3d{0,0,15},{0,0,-1}};
    Check(viewport.Raycast(scene,ray,hit)&&hit.InstanceID==99&&hit.PartIndex==1,
        "Picking used the ray origin or intercepted a hidden range");
    lod->SetVegetationLODEnabled(false);
    Check(Render(viewport,view).Pixels==at.Pixels,"Turning off automatic LOD changed authored ranges");
    owner->GetTransform()->SetLocalPosition(offset+Vector3d{0,0,1});
    const auto moved=Render(viewport,view);
    Check(moved.Stats.Triangles==fullTriangles&&moved.Stats.ShadowDrawCalls==2&&
        viewport.Raycast(scene,ray,hit)&&hit.PartIndex==0,"Group motion retained an old range or cached its shadow");
    lod->SetVegetationLODEnabled(true);
    data.Instances.push_back({100,Translation(0,0,-3)});
    publish();
    const auto mixed=Render(viewport,view);
    Check(mixed.Stats.VisibleVegetationInstances==2&&mixed.Stats.Triangles==fullTriangles+distantTriangles,
        "Two plants in one group shared a range choice");
    std::cout<<"Authored ranges at 95 m: source="<<before.Stats.Triangles<<" distant="<<at.Stats.Triangles
             <<" mixed="<<mixed.Stats.Triangles<<" upload_bytes="<<at.Stats.InstanceTransformUploadBytes<<'\n';
    // Two opaque cards have the same screen footprint but different depths,
    // colours and material batches. Every transition pixel must belong to
    // exactly one card, including in the two-sided CPU picking path.
    owner->GetTransform()->SetLocalPosition(offset);
    Check(effects->SetVegetationEffects(defaults),"Cannot re-enable LOD transitions");
    light.Shadows.Enabled=false;
    Check(sun->SetSettings(light),"Disable range fixture shadows");
    detailed.Mesh=distant.Mesh;
    detailed.LocalTransform=Translation(0,0,1);
    distant.LocalTransform=Translation(0,0,-1);
    for(auto* card:{&detailed,&distant})card->LocalTransform(0,0)=card->LocalTransform(1,1)=6;
    data.Parts={detailed,distant};
    data.Instances.resize(1);
    publish();
    const auto coverage=[&](double distance,int greenExpected,bool first) {
        aim(distance);
        const auto frame=Render(viewport,view);
        const bool partial=greenExpected>0&&greenExpected<1024;
        Check(frame.Stats.VisibleVegetationInstances==1&&frame.Stats.Triangles==(partial?8u:4u)&&
              (first||!frame.Stats.InstanceTransformUploadBytes),"Authored transition submitted the wrong geometry or uploaded poses");
        int red=0,green=0;
        for(int y=48;y<80;++y)for(int x=48;x<80;++x) {
            const auto* pixel=frame.Pixels.data()+4*(y*128+x);
            const bool incoming=pixel[1]>pixel[0]+16;
            green+=incoming;
            red+=pixel[0]>pixel[1]+16;
            if(distance==95&&x>=60&&x<68&&y>=60&&y<68) {
                const WorldRay pixelRay{view.Camera.Position+Vector3d{(63.5-x)/16.,(63.5-y)/16.,0},{0,0,-1}};
                Check(viewport.Raycast(scene,pixelRay,hit)&&hit.InstanceID==99&&hit.PartIndex==(incoming?1u:0u),
                      "Transition pixel selected the other representation");
            }
        }
        std::cout<<"Authored fade distance="<<distance<<" red="<<red<<" green="<<green<<'\n';
        Check(green==greenExpected&&red==1024-greenExpected,"Wrong complementary fade coverage");
    };
    coverage(93,0,true);
    coverage(94,256,false);
    coverage(95,512,false);
    coverage(96,768,false);
    coverage(97,1024,false);
    coverage(95,512,false);
    // Non-adjacent part endpoints intentionally leave a visibility gap.
    data.Parts[1].MinDistance=97;
    publish();
    coverage(94.5,0,true);
    aim(96);
    Check(!Render(viewport,view).Stats.VisibleVegetationInstances,"A transition bridged a deliberate range gap");
    coverage(97,1024,false);
    Check(runtime.DestroyScene(scene),"Destroy authored range fixture");
}
unsigned DarkerPixels(const Frame& light,const Frame& shadow) {
    unsigned count=0;
    for(std::size_t i=0;i<shadow.Pixels.size();i+=4)
        if(int(light.Pixels[i])-shadow.Pixels[i]>16)++count;
    return count;
}

void CheckPicking(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("Vegetation picking before any frame");
    auto* parent=scene->CreateGameObject("Mirrored parent");
    parent->GetTransform()->SetLocalPosition({4,0,0});
    parent->GetTransform()->SetLocalScale({-2,1.5f,2});
    auto* owner=scene->CreateGameObject("Vegetation cell",parent);
    owner->GetTransform()->SetLocalPosition({1,0,0});
    Check(owner->SetLayer(31),"Set picking layer");
    auto* group=owner->AddComponent<ITerrainVegetationComponent>();
    TerrainVegetationData data;data.Source={Guid,20};
    TerrainVegetationPart part;part.Mesh={Guid,3};part.Materials={{Guid,11},{Guid,12}};
    for(float z:{-.25f,.25f,.75f}) {
        part.LocalTransform=Translation(.5f,0,z);
        part.Casting=z==.75f?ShadowCastingMode::ShadowsOnly:ShadowCastingMode::Off;
        data.Parts.push_back(part);
    }
    auto plant=Translation(.5f,0,.2f);
    plant(0,0)=plant(1,1)=0;plant(0,1)=-1;plant(1,0)=1;
    data.Instances.push_back({1,plant});
    plant(2,3)=1;data.Instances.push_back({2,plant});
    std::string error;
    const auto publish=[&] {const bool ok=group->SetData(data,error);Check(ok,error);};
    publish();
    auto* building=scene->CreateGameObject("Independent building");
    building->AddComponent<IMeshComponent>()->SetMesh({Guid,1});
    building->AddComponent<IMeshRendererComponent>();
    // The second slot is a single triangle. Both rays cross its transformed bound.
    const WorldRay solid{{.8f,1.14f,6},{0,0,-5}},hole{{1.24f,.87f,6},{0,0,-5}};
    constexpr auto groupMask=std::uint32_t{1}<<31;
    SceneRaycastHit hit;
    const auto picks=[&](const WorldRay& ray,IGameObject* object,std::uint32_t mask=~0u) {
        return viewport.Raycast(scene,ray,hit,mask)&&hit.ObjectID==object->GetInstanceID();
    };
    // The offset is deliberately not representable in a float at either far location.
    for(const Vector3d anchor:{Vector3d{},Vector3d{-10000,0,0},Vector3d{10000,-10000,10000},
                               Vector3d{0,-100000,0},Vector3d{100000,-100000,100000}}) {
        const Vector3d offset=anchor+Vector3d{.0005,.00025,-.00075};
        parent->GetTransform()->SetLocalPosition(offset+Vector3d{4,0,0});
        building->GetTransform()->SetLocalPosition(offset);
        double pointError=0,distanceError=0;
        for(unsigned sample=0;sample<100;++sample) {
            const bool throughGap=(sample%2)==1;
            WorldRay ray=throughGap?hole:solid;
            ray.Origin=ray.Origin+offset+Vector3d{(double(sample%10)-4.5)*.002,(double(sample/10)-4.5)*.002,0};
            const double expectedDistance=throughGap?6.0:3.5;
            if(throughGap) {
                Check(picks(ray,building)&&hit.InstanceID==0&&hit.SectionIndex==0&&hit.TriangleIndex==0,
                    "Translated gap did not select the independent building triangle");
            } else {
                Check(picks(ray,owner)&&hit.InstanceID==2&&hit.PartIndex==1&&hit.SectionIndex==1&&
                    hit.TriangleIndex==2&&hit.Normal.Z<-.999f,"Translated plant lost stable identity, section or winding");
            }
            const auto expected=ray.Origin+Vector3d{0,0,-expectedDistance};
            pointError=std::max(pointError,(hit.Position-expected).Length());
            distanceError=std::max(distanceError,std::abs(hit.Distance-expectedDistance));
        }
        const WorldRay gap{hole.Origin+offset,hole.Direction};
        WorldBounds bounds;
        Check(picks(gap,building)&&!viewport.Raycast(scene,gap,hit,groupMask),"Translated gap obscured the building");
        Check(viewport.GetWorldBounds(scene,building->GetInstanceID(),bounds)&&
              (bounds.Center-(WorldPoint{}+offset)).Length()<.0001,"Translated mesh bounds lost precision");
        Check(viewport.GetWorldBounds(scene,owner->GetInstanceID(),bounds)&&
              bounds.Min().Z<=offset.Z-.099&&bounds.Max().Z>=offset.Z+3.499,
              "Translated group bounds did not encompass all prototype parts");
        std::cout<<"picking anchor_m="<<anchor.X<<','<<anchor.Y<<','<<anchor.Z<<" rays=100 max_point_mm="<<pointError*1000
                 <<" max_distance_mm="<<distanceError*1000<<'\n';
        Check(pointError<=.0001&&distanceError<=.0001,"World pick error exceeds 0.1 mm");
    }
    parent->GetTransform()->SetLocalPosition({4,0,0});
    building->GetTransform()->SetLocalPosition({});
    Check(picks(solid,owner)&&std::abs(hit.Distance-3.5f)<1e-5f&&
        (hit.Position-WorldPoint{.8f,1.14f,2.5f}).Length()<1e-5f&&hit.Normal.Z<-.999f&&hit.TriangleIndex==2,
        "Cold pick lost group identity, nearest instance/part, winding, distance or source triangle");
    Check(picks(hole,building)&&!viewport.Raycast(scene,hole,hit,groupMask)&&!hit.ObjectID,
        "A triangle gap stopped a pick at a vegetation bound");
    Check(picks(solid,building,1u),"A masked plant intercepted a building pick");
    parent->SetActive(false);
    Check(picks(solid,building),"An inactive parent left vegetation pickable");
    parent->SetActive(true);
    building->GetTransform()->SetLocalPosition({0,0,3});
    Check(picks(solid,building)&&picks(solid,owner,groupMask),"Foreground building did not occlude plants");
    data.Instances.pop_back();publish();
    Check(picks(solid,owner,groupMask)&&std::abs(hit.Distance-5.1f)<1e-5f,"Pick retained an erased foreground plant");
    data.Instances.clear();publish();
    Check(!viewport.Raycast(scene,solid,hit,groupMask)&&!hit.ObjectID,"Empty vegetation remained pickable");
    Check(runtime.DestroyScene(scene),"Destroy picking fixture");
}

void CheckDistantPrefetch(IGRuntime& runtime,IRuntimeViewport& viewport,Resources& resources) {
    auto* scene=runtime.CreateScene("Deferred vegetation material");
    auto* group=scene->CreateGameObject("Mixed cell")->AddComponent<ITerrainVegetationComponent>();
    TerrainVegetationData data;data.Source={Guid,20};
    TerrainVegetationPart part;
    part.Mesh={Guid,2};part.Materials={{Guid,11},{Guid,12}};
    data.Parts.push_back(part);
    part.LocalTransform=Translation(80.5f,0,0);
    part.Materials={{Guid,91},{Guid,12}};
    data.Parts.push_back(part);
    data.Instances={{1,Translation(0,0,1)}};
    std::string error;
    Check(group&&group->SetData(data,error),error);
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.EnableTexturePrefetch=true;
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;
    const auto move=[&](double x) {
        view.Camera.Position={x,0,5};
        Check(TryMakeLookAt(view.Camera.Position,{x,0,0},{0,1,0},view.Camera.View),"Aim prefetch camera");
        const auto frame=Render(viewport,view);
        Check(frame.Stats.VisibleVegetationInstances==1&&frame.Stats.Triangles==4,
            "A deferred texture affected the two visible material slots");
    };
    move(0);move(.01);move(.010002);
    Check(resources.DeferredPrefetches==0,"Distant material crossed the prefetch boundary early");
    move(1);move(1.000002);
    Check(resources.DeferredPrefetches==1,"Retesting visible slots missed or repeated a nearby texture request");
    // The first pass resolves shadow materials even for an offscreen cell.
    // A new camera must count the whole skipped cell on the normal traversal.
    data.Parts.resize(1);
    data.Parts.front().Casting=ShadowCastingMode::ShadowsOnly;
    data.Instances.front().LocalTransform=Translation(40,0,0);
    Check(group->SetData(data,error),error);
    Render(viewport,view);
    view.Camera.Position={1.01,0,5};
    Check(TryMakeLookAt(view.Camera.Position,{1.01,0,0},{0,1,0},view.Camera.View),"Aim offscreen cell view");
    const auto hidden=Render(viewport,view);
    Check(hidden.Stats.SkippedObjects==1&&!hidden.Stats.VisibleObjects&&!hidden.Stats.VisibleVegetationInstances,
        "A new camera reused the layout pass count for an offscreen shadow-only part");
    Check(runtime.DestroyScene(scene),"Destroy prefetch fixture");
}

void CheckMovingCells(IGRuntime& runtime,IRuntimeViewport& viewport,Resources& resources) {
    auto* scene=runtime.CreateScene("Moving vegetation visibility");
    // The default scene has no lighting. Give both Lit sections a visible
    // response so a material change cannot pass through identical black pixels.
    auto ambient=scene->GetEnvironmentLighting();
    ambient.Mode=AmbientLightMode::Color;
    ambient.AmbientColor={.65f,.65f,.65f,1};
    Check(scene->SetEnvironmentLighting(ambient),"Set moving cell ambient light");
    std::string error;
    auto* parent=scene->CreateGameObject("Cell roots");
    std::array<IGameObject*,24> props{};
    for(unsigned i=0;i<props.size();++i) {
        auto* node=props[i]=scene->CreateGameObject("Moving prop");
        node->GetTransform()->SetLocalPosition({(int(i%8)-4)*.8,(int(i/8)-1)*.75,1.7});
        if(i%4==0)node->GetTransform()->SetLocalScale({-1,1,1});
        node->AddComponent<IMeshComponent>()->SetMesh({Guid,6});
        auto* renderer=node->AddComponent<IMeshRendererComponent>();
        Check(renderer->SetMaterials({{Guid,13},{Guid,i%3?11u:12u}}),"Set mixed prop sections");
    }
    for(unsigned index=0;index<2;++index) {
        auto* node=scene->CreateGameObject("Mixed ranges",parent);
        node->GetTransform()->SetLocalPosition({index?5.0:-5.0,0,0});
        auto* group=node->AddComponent<ITerrainVegetationComponent>();
        TerrainVegetationData data;data.Source={Guid,20};
        TerrainVegetationPart near;near.Mesh={Guid,2};near.Materials={{Guid,11},{Guid,12}};
        near.MaxDistance=12;
        auto far=near;far.MinDistance=12;far.MaxDistance=0;far.Mesh={Guid,3};
        auto common=near;common.MaxDistance=0;common.LocalTransform=Translation(.15f,.32f,-.2f);
        data.Parts={near,far,common};
        // Three parts per plant split across worker blocks, with two states
        // for winding and several simultaneous distance transitions.
        for(unsigned i=0;i<529;++i) {
            auto m=Translation((int(i%23)-11)*.55f,(int(i/23)-11)*.45f,-float(i%5)*.1f);
            if(i%5==0)m(0,0)=-1;
            data.Instances.push_back({i+1,m});
        }
        Check(group&&group->SetData(data,error),error);
    }
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.EnableTexturePrefetch=true;
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=10;
    const auto compare=[&](double x,double z,double turn) {
        view.Camera.Position={x,0,z};
        Check(TryMakeLookAt(view.Camera.Position,{x+turn,0,0},{0,1,0},view.Camera.View),"Aim moving cell view");
        const auto warm=Render(viewport,view);
        Check(resources.TintLoadRevision==resources.Revision,"Warm viewport missed the revised vegetation material");
        std::unique_ptr<IRuntimeViewport> cold(runtime.CreateOffscreenRenderer(128,128,&resources,error));
        Check(bool(cold),error);
        const auto baseline=Render(*cold,view);
        const auto& a=warm.Stats;const auto& b=baseline.Stats;
        Check(warm.Pixels==baseline.Pixels&&a.Triangles==b.Triangles&&a.DrawCalls==b.DrawCalls&&
              a.VisibleObjects==b.VisibleObjects&&a.SkippedObjects==b.SkippedObjects&&
              a.VisibleVegetationInstances==b.VisibleVegetationInstances&&a.InstancedInstances==b.InstancedInstances&&
              a.InstancedDrawCalls==b.InstancedDrawCalls&&a.SavedDrawCalls==b.SavedDrawCalls,
              "Moving cell visibility, coverage, or counters diverged from a cold viewport");
        return warm.Pixels;
    };
    compare(-2,9,0);compare(-1,10,.75);compare(0,11.9999999,1);compare(0,12,1);
    const auto stopped=compare(1,12.25,0);
    Check(compare(1,12.25,0)==stopped,"Standing still changed selected sections");
    const auto dominant=[](const auto& pixels,std::size_t i,unsigned channel) {
        return pixels[i+channel]>int(pixels[i+1])+16&&pixels[i+channel]>int(pixels[i+2-channel])+16;
    };
    unsigned red=0;
    for(std::size_t i=0;i<stopped.size();i+=4)red+=dominant(stopped,i,0);
    Check(red>100,"Moving cell fixture did not cover the target with lit red sections before reload");
    resources.AlternateTint=true;++resources.Revision;
    const auto recolored=compare(1,12.25,0);
    unsigned blue=0;
    for(std::size_t i=0;i<stopped.size();i+=4)
        if(dominant(stopped,i,0)&&dominant(recolored,i,2))++blue;
    Check(blue>100,"Material revision did not turn the visible red sections blue");
    resources.AlternateTint=false;++resources.Revision;
    Check(compare(1,12.25,0)==stopped,"Restoring the vegetation material did not restore the original image");
    const auto loads=resources.SurfaceMaterialLoads;
    const auto textures=resources.SurfaceTextureLoads;
    ++resources.SurfaceRevision;++resources.Revision;
    const auto occluded=compare(1,12.25,0);
    Check(occluded!=stopped&&resources.SurfaceTextureLoads==textures+1&&resources.SurfaceMaterialLoads==loads,
        "A texture revision did not refresh the shared linear map on a retained material");
    ++resources.SurfaceRevision;++resources.Revision;
    Check(compare(1,12.25,0)==stopped,"Restoring a shared linear map changed the mixed color order");
    props[0]->SetActive(false);
    props[5]->GetTransform()->SetLocalPosition({1,0,2});
    Check(props[7]->GetComponent<IMeshRendererComponent>()->SetMaterials({{Guid,12},{Guid,13}}),
        "Change one of several repeated prop bindings");
    compare(1.4,12.5,-1);compare(16,15,0);compare(0,11,0);
    parent->GetTransform()->SetLocalPosition({.5,0,-.75});
    compare(-.5,10.25,0);compare(0,10,.25);
    // With all cells outside, every ordinary section is in the tail of
    // the merge. Both mirrored and regular windings must keep their order.
    parent->GetTransform()->SetLocalPosition({160,0,0});
    props[0]->SetActive(true);
    for(auto* prop:props)Check(prop->GetComponent<IMeshRendererComponent>()->SetMaterials({{Guid,14},{Guid,15}}),
        "Bind repeated ordinary sections");
    compare(0,10,0);
    compare(.1,10,0);
    const auto& grouped=viewport.GetStatistics();
    Check(!grouped.VisibleVegetationInstances&&grouped.VisibleObjects==props.size()&&
          grouped.Triangles==4*props.size()&&grouped.InstancedInstances==2*props.size()&&grouped.InstancedDrawCalls==4,
          "A repeated ordinary section or winding was lost after the last plant");
    view.EnableGPUInstancing=false;
    compare(.1,10,0);
    Check(!viewport.GetStatistics().InstancedInstances&&viewport.GetStatistics().DrawCalls==2*props.size(),
        "Disabling instancing reused stale ordinary batches");
    view.EnableGPUInstancing=true;
    props[4]->GetTransform()->SetLocalScale({1,1,1});
    compare(.2,10,0);
    Check(props[7]->GetComponent<IMeshRendererComponent>()->SetMaterials({{Guid,15},{Guid,14}}),
        "Swap a repeated ordinary material pair");
    compare(.3,10,0);
    Check(runtime.DestroyScene(scene),"Destroy moving cell scene");
}

void CheckRendering(IGRuntime& runtime,IRuntimeViewport& viewport,Resources& resources) {
    auto* scene=runtime.CreateScene("Vegetation color and shadow");
    auto* receiver=scene->CreateGameObject("Ordinary receiving plane");
    receiver->AddComponent<IMeshComponent>()->SetMesh({Guid,1});
    auto* ground=receiver->AddComponent<IMeshRendererComponent>();
    Check(ground->SetMaterials({{Guid,10}})&&ground->SetShadowCastingMode(ShadowCastingMode::Off),"Receiver settings");
    auto* parent=scene->CreateGameObject("Group parent");
    auto* node=scene->CreateGameObject("Vegetation cell",parent);
    auto* group=node->AddComponent<ITerrainVegetationComponent>();
    Check(group,"Cannot create vegetation");
    auto* sunNode=scene->CreateGameObject("Sun");
    auto* sun=sunNode->AddComponent<ILightComponent>();
    const float halfAngle=DegreesToRadians(225.f)*.5f;
    sunNode->GetTransform()->SetLocalRotation({0,std::sin(halfAngle),0,std::cos(halfAngle)});
    auto light=sun->GetSettings();
    light.Intensity=.5f;light.Shadows.Enabled=false;light.Shadows.Resolution=512;
    light.Shadows.CascadeCount=1;light.Shadows.Soft=false;
    Check(sun->SetSettings(light),"Sun settings");

    RenderView view;view.Scene=scene;view.DrawGrid=false;view.Camera.Position={0,0,5};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;
    view.EnableGPUInstancing=false;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Camera");
    const auto plain=Render(viewport,view);
    Check(plain.Stats.DrawCalls==1&&plain.Stats.VisibleVegetationInstances==0&&plain.Pixels[(64*128+64)*4]>20,
        "Ordinary receiver did not draw");
    TerrainVegetationData data;data.Source={Guid,20};
    TerrainVegetationPart part;part.Mesh={Guid,2};part.Materials={{Guid,11},{Guid,12}};
    part.LocalTransform=Translation(0,.6f,0);data.Parts.push_back(part);
    part.LocalTransform=Translation(0,-.6f,0);data.Parts.push_back(part);
    data.Instances={{1,Translation(-.8f,0,1.4f)},{2,Translation(.8f,0,1.4f)}};
    std::string error;
    const auto publish=[&] {const bool ok=group->SetData(data,error);Check(ok,error);};
    publish();
    const auto full=Render(viewport,view);
    // Insert ahead of an existing multi-part cell. Both the GPU slot and
    // the per-plant CPU indices move, even for a newly attached dormant mesh.
    auto* marker=runtime.CreateGameObject("Dormant marker");
    marker->AddComponent<IMeshComponent>()->SetMesh({Guid,2});
    Check(marker->AddComponent<IMeshRendererComponent>()->SetMaterials({{Guid,11},{Guid,12}}),"Marker material");
    marker->SetActive(false);
    Check(receiver->AddChild(marker,false),"Cannot insert a mesh before vegetation");
    const auto shifted=Render(viewport,view);
    Check(!shifted.Stats.SceneSnapshotRebuilds&&shifted.Pixels==full.Pixels&&
        shifted.Stats.VisibleVegetationInstances==full.Stats.VisibleVegetationInstances,
        "Inserting a mesh changed a retained vegetation cell");
    SceneRaycastHit hit;
    const auto picks=[&](float x,IGameObject* expected) {
        return viewport.Raycast(scene,{{x,.6f,5},{0,0,-1}},hit)&&hit.ObjectID==expected->GetInstanceID();
    };
    Check(picks(-1,node)&&picks(0,receiver),"Resident plants or the gap between plants picked incorrectly");
    Check(full.Stats.VisibleVegetationInstances==2&&full.Stats.InstancedInstances==8&&full.Stats.InstancedDrawCalls==2,
        "Two plants with two parts and two material slots must submit two GPU batches");
    unsigned red=0,green=0;
    for(std::size_t i=0;i<full.Pixels.size();i+=4) {
        if(full.Pixels[i]>int(full.Pixels[i+1])+16)++red;
        if(full.Pixels[i+1]>int(full.Pixels[i])+16)++green;
    }
    Check(red>100&&green>100,"Painted plants lost a material slot");
    const auto idle=Render(viewport,view);
    Check(idle.Stats.VisibleVegetationInstances==2&&!idle.Stats.InstanceTransformUploadBytes&&idle.Pixels==full.Pixels,
        "An idle frame lost visible plants or reuploaded transforms");
    // Ordinary object activation rebuilds the color queue at a fixed camera.
    // Its offscreen slot must not change the retained plant sections or counts.
    marker->GetTransform()->SetLocalPosition({100,0,0});
    marker->SetActive(true);
    const auto mixed=Render(viewport,view);
    Check(mixed.Pixels==full.Pixels&&mixed.Stats.VisibleVegetationInstances==2&&
          mixed.Stats.VisibleObjects==idle.Stats.VisibleObjects&&mixed.Stats.Triangles==idle.Stats.Triangles,
          "A moving ordinary mesh changed retained vegetation packets");
    marker->SetActive(false);
    // A moving view can preserve the entire set, cut through the cell, then
    // restore both plants. Compare each warm result with a fresh viewport.
    const auto compareView=[&](double x) {
        auto moved=view;
        moved.Camera.Position={x,0,5};
        Check(TryMakeLookAt(moved.Camera.Position,{x,0,0},{0,1,0},moved.Camera.View),"Aim moving view");
        const auto warm=Render(viewport,moved);
        std::unique_ptr<IRuntimeViewport> fresh(runtime.CreateOffscreenRenderer(128,128,&resources,error));
        Check(bool(fresh),error);
        const auto cold=Render(*fresh,moved);
        Check(warm.Pixels==cold.Pixels&&warm.Stats.VisibleVegetationInstances==cold.Stats.VisibleVegetationInstances&&
              warm.Stats.Triangles==cold.Stats.Triangles&&warm.Stats.InstancedInstances==cold.Stats.InstancedInstances&&
              warm.Stats.ShadowDrawCalls==cold.Stats.ShadowDrawCalls,"Retained plant batches diverged from a cold view");
    };
    compareView(.05);compareView(2);compareView(0);
    // Only one of four parts intersects this point light. The fragment's
    // cluster must change its lighting without splitting a retained batch.
    auto point=light;point.Type=LightType::Point;point.Range=.75f;
    sunNode->GetTransform()->SetLocalPosition({-.8,.6,1.7});
    Check(sun->SetSettings(point),"Select one part with a point light");
    const auto local=Render(viewport,view);
    Check(local.Stats.InstancedInstances==8&&local.Stats.VisibleVegetationInstances==2&&
          local.Stats.LocalLightCount==1&&local.Stats.DepthPrepassDrawCalls==full.Stats.DepthPrepassDrawCalls,
          "A local light split retained plant batches or changed depth coverage");
    const auto litPart=[](const auto& frame) {
        unsigned quadrants=0,redPixels=0,greenPixels=0;
        for(unsigned y=0;y<128;++y)for(unsigned x=0;x<128;++x) {
            const unsigned offset=4*(128*y+x);
            const auto r=frame.Pixels[offset],g=frame.Pixels[offset+1];
            if(r<=16&&g<=16)continue;
            quadrants|=1u<<((x/64)+2*(y/64));
            redPixels+=r>g+16;greenPixels+=g>r+16;
        }
        Check(std::has_single_bit(quadrants)&&redPixels>50&&greenPixels>50,
            "A clustered point light failed to isolate both sections of a single planted part");
        return quadrants;
    };
    const auto firstPart=litPart(local);
    sunNode->GetTransform()->SetLocalPosition({.8,-.6,1.7});
    const auto movedLight=Render(viewport,view);
    Check(movedLight.Stats.InstancedInstances==8&&litPart(movedLight)!=firstPart,
          "Moving a point light reused stale vegetation lighting or changed batching");
    sunNode->GetTransform()->SetLocalPosition({0,0,0});
    Check(sun->SetSettings(light),"Restore directional light");
    const auto restored=Render(viewport,view);
    Check(restored.Pixels==full.Pixels&&restored.Stats.InstancedInstances==8,
          "Removing the local light failed to restore uniform vegetation batches");
    // Identical section resources can still require opposite winding. Each
    // mirrored part must retain its own resident slot as the camera turns.
    data.Instances[1].LocalTransform(0,0)=-1;
    publish();
    const auto mirrored=Render(viewport,view);
    Check(mirrored.Stats.VisibleVegetationInstances==2&&mirrored.Stats.InstancedInstances==8&&
          mirrored.Stats.InstancedDrawCalls==4&&mirrored.Pixels!=full.Pixels,
          "Compact vegetation entries lost mirrored section identity");
    compareView(.125);compareView(2);compareView(0);
    data.Instances[1].LocalTransform(0,0)=1;
    publish();
    Check(Render(viewport,view).Pixels==full.Pixels,"Restoring winding retained stale vegetation slots");
    parent->GetTransform()->SetLocalPosition({2,0,0});
    Check(picks(-1,receiver)&&picks(1,node),"Parent motion before Render retained old vegetation picking bounds");
    Check(Render(viewport,view).Stats.VisibleVegetationInstances==1,"The edge of a cell must cull individual plants");
    parent->GetTransform()->SetLocalPosition({4,0,0});
    // At x=3.2 or 4.8 the plants are outside the camera, but the sun projects
    // their silhouettes onto the visible receiver.
    for(auto& instance:data.Instances)instance.LocalTransform(2,3)=2.8f;
    publish();
    const auto away=Render(viewport,view);
    Check(away.Stats.VisibleVegetationInstances==0&&away.Pixels==plain.Pixels,"Offscreen vegetation still had color pixels");
    light.Shadows.Enabled=true;Check(sun->SetSettings(light),"Enable shadows");
    const auto shadow=Render(viewport,view);
    Check(shadow.Stats.VisibleVegetationInstances==0&&shadow.Stats.ShadowDrawCalls==2&&DarkerPixels(away,shadow)>100,
        "Offscreen plant shadows lost their instance batches or receiver pixels");
    marker->SetActive(true);
    sun->RequestShadowRefresh();
    const auto refreshed=Render(viewport,view);
    Check(refreshed.Pixels==shadow.Pixels&&refreshed.Stats.ShadowDrawCalls==shadow.Stats.ShadowDrawCalls,
          "Refreshing with an ordinary caster lost offscreen vegetation shadows");
    marker->SetActive(false);
    compareView(.125);compareView(2);compareView(0);
    parent->GetTransform()->SetLocalPosition({40,0,0});
    Check(Render(viewport,view).Pixels==away.Pixels,"Moving a retained cell left its old shadow behind");
    parent->GetTransform()->SetLocalPosition({4,0,0});
    Check(Render(viewport,view).Pixels==shadow.Pixels,"Restoring a retained cell lost its shadow");
    parent->GetTransform()->SetLocalPosition({0,0,0});
    for(auto& instance:data.Instances)instance.LocalTransform(2,3)=1.4f;
    publish();
    light.Shadows.Enabled=false;Check(sun->SetSettings(light),"Disable shadows");
    Check(Render(viewport,view).Pixels==full.Pixels,"Returning the parent and instances did not restore the image");
    resources.CustomRed=true;++resources.Revision;
    const auto filtered=Render(viewport,view);
    Check(filtered.Stats.VisibleVegetationInstances==2&&filtered.Stats.InstancedDrawCalls==1&&
        filtered.Pixels!=full.Pixels&&viewport.GetLastError().find("Vegetation")!=std::string::npos,
        "An unsupported shader section failed to report a diagnostic or suppressed the supported section");
    Check(picks(-1,receiver)&&picks(-.6f,node),"Undrawn vegetation material section intercepted picking");
    resources.CustomRed=false;++resources.Revision;
    Check(Render(viewport,view).Pixels==full.Pixels,"Material revision did not restore both sections");
    data.Instances.clear();publish();
    const auto empty=Render(viewport,view);
    Check(empty.Stats.VisibleVegetationInstances==0&&empty.Stats.DrawCalls==1&&empty.Pixels==plain.Pixels,
        "Erasing the last plants did not restore the plain MeshRenderer");
}
}

int main(int argc,char** argv) try {
    Check(argc==2,"Pass the Runtime SDK binary directory");
    Resources resources;
    std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
    Check(bool(runtime),"Cannot load Runtime SDK");
    std::string error;
    std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(128,128,&resources,error));
    if(!viewport){std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
    CheckPicking(*runtime,*viewport);
    {
        std::unique_ptr<IGRuntime> other(Export(argv[1]));
        Check(bool(other),"Cannot load the second Runtime");
        std::unique_ptr<IRuntimeViewport> otherView(other->CreateOffscreenRenderer(128,128,&resources,error));
        Check(bool(otherView),error);
        RenderView clear;clear.DrawScene=false;clear.ClearColor={1,0,0,1};
        Check(Render(*otherView,clear).Pixels[0]==255,"The second Runtime failed to render");
    }
    // The first viewport still owns live graphics resources after the other
    // Runtime releases its last renderer and its device.
    CheckRendering(*runtime,*viewport,resources);
    CheckDistantPrefetch(*runtime,*viewport,resources);
    CheckMovingCells(*runtime,*viewport,resources);
    CheckDistanceLOD(*runtime,*viewport,resources);
    CheckAuthoredRanges(*runtime,*viewport,resources);
    CheckStreamSlots(*runtime,*viewport,resources);
    std::cout<<"PASS vegetation picking, instancing, section colors, group motion, frustum edges, offscreen shadows and erase\n";
    return 0;
} catch(const std::exception& error) {
    std::cerr<<"FAIL "<<error.what()<<'\n';return 1;
}
