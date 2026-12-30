#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

using namespace GRuntime;
namespace {
const char* Guid="0123456789abcdef0123456789abcdef";
void Check(bool condition,const std::string& message){if(!condition)throw std::runtime_error(message);}
MeshRenderData TriangleMesh(float offset) {
    MeshRenderData data;
    data.VertexCount=3;
    data.VertexStride=24;
    data.IndexCount=3;
    const float vertices[]={
        -.2f+offset,-.2f,0,0,0,1,
        .2f+offset,-.2f,0,0,0,1,
        offset,.2f,0,0,0,1
    };
    const std::uint32_t indices[]={0,1,2};
    data.IndexOffset=sizeof(vertices);
    data.Bytes.resize(sizeof(vertices)+sizeof(indices));
    std::memcpy(data.Bytes.data(),vertices,sizeof(vertices));
    std::memcpy(data.Bytes.data()+data.IndexOffset,indices,sizeof(indices));
    data.LocalBounds={{offset,0,0},{.2f,.2f,0}};
    return data;
}
MeshRenderData SkinnedTriangle() {
    auto data=TriangleMesh(0);
    const auto source=std::move(data.Bytes);
    data.VertexStride=56;
    data.BoneIndicesOffset=24;
    data.BoneWeightsOffset=40;
    data.Bones.push_back({"joint",{}});
    data.IndexOffset=data.VertexCount*data.VertexStride;
    data.Bytes.assign(data.IndexOffset+data.IndexCount*sizeof(std::uint32_t),0);
    const float weight=1;
    for(std::size_t i=0;i<data.VertexCount;++i) {
        auto* vertex=data.Bytes.data()+i*data.VertexStride;
        std::memcpy(vertex,source.data()+i*24,24);
        std::memcpy(vertex+data.BoneWeightsOffset,&weight,sizeof(weight));
    }
    std::memcpy(data.Bytes.data()+data.IndexOffset,source.data()+data.VertexCount*24,data.IndexCount*sizeof(std::uint32_t));
    return data;
}
class Provider final:public IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;
    const ResourceReference Cell{"1123456789abcdef0123456789abcdef",1};
    const ResourceReference Prototype{"2123456789abcdef0123456789abcdef",1};
    TerrainVegetationData CellData;
    std::uint64_t CellRevision=1,PrototypeRevision=1;
    unsigned MeshLoads=0,MaterialLoads=0;
    bool Green=false;
    float MeshOffset=0;
    std::uint64_t GetRevision() const override{return Revision;}
    std::uint64_t GetResourceRevision(const ResourceReference& ref) const override {
        return ref==Cell?CellRevision:ref==Prototype?PrototypeRevision:Revision;
    }
    bool LoadVegetationCell(const ResourceReference& ref,TerrainVegetationData& data,std::string& error) override {
        if(ref!=Cell){data={};error="Unknown snapshot vegetation cell";return false;}
        data=CellData;data.Prototype=Prototype;return true;
    }
    bool LoadMesh(const ResourceReference& reference,MeshRenderData& data,std::string&) override {
        ++MeshLoads;
        data=reference.LocalID==3?SkinnedTriangle():TriangleMesh(MeshOffset+(reference.LocalID==2?.7f:0));
        return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override{return false;}
    bool LoadMaterial(const ResourceReference& reference,MaterialRenderData& data,std::string&) override {
        ++MaterialLoads;data={};
        if(reference.LocalID==11)data.BaseColor={1,0,0,1};
        else if(reference.LocalID==12)data.BaseColor=Green?Color{0,1,0,1}:Color{0,0,1,1};
        else {data.ShadingModel=MaterialShadingModel::Lit;data.Roughness=1;}
        return true;
    }
    bool LoadSkeleton(const ResourceReference&,SkeletonData& data,std::string&) override {
        data={};data.Nodes={{"/parent","Parent",-1,{}}};return true;
    }
    bool LoadAnimationClip(const ResourceReference&,AnimationClipData& data,std::string&) override {
        data={};data.Duration=1;data.SampleRate=1;data.Tracks={"/parent"};
        AnimationFrame first,last;last.Time=1;
        first.Poses.resize(1);last.Poses.resize(1);last.Poses[0].Position.X=.75f;
        data.Frames={first,last};return true;
    }
};
RenderView View(IScene* scene){
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};view.Camera.Position={0,0,3};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;view.Camera.Projection.OrthographicHeight=2;
    view.Camera.Projection.NearPlane=.1f;view.Camera.Projection.FarPlane=10;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim snapshot camera");return view;
}
RenderStatistics Render(IRuntimeViewport& viewport,const RenderView& view){
    Check(viewport.Render(view),viewport.GetLastError());return viewport.GetStatistics();
}
std::array<int,3> Pixel(IRuntimeViewport& viewport,float worldX=0){
    std::vector<std::uint8_t> pixels;std::string error;Check(viewport.ReadPixels(pixels,error),error);
    const auto& stats=viewport.GetStatistics();
    const float extent=2.f*stats.Width/stats.Height;
    // The +Z-side Unity camera looks toward -Z; its local right is world -X.
    const auto x=std::uint32_t((.5f-worldX/extent)*stats.Width);
    Check(x<stats.Width,"Snapshot test sample outside target");
    const auto offset=(std::size_t(stats.Height/2)*stats.Width+x)*4;
    return {pixels[offset],pixels[offset+1],pixels[offset+2]};
}
IGameObject* Object(IScene& scene,IGameObject* parent=nullptr){
    auto* object=scene.CreateGameObject("Triangle",parent);Check(object,"Cannot create snapshot triangle");
    object->AddComponent<IMeshComponent>()->SetMesh({Guid,1});
    Check(object->AddComponent<IMeshRendererComponent>()->SetMaterials({{Guid,11}}),"Cannot assign snapshot material");return object;
}
void Rebuilt(const RenderStatistics& stats,const char* operation){
    Check(stats.SceneSnapshotRebuilds==1,std::string(operation)+": object snapshot was stale");
}

void CheckVegetationRebuilds(IGRuntime& runtime,IRuntimeViewport& first,IRuntimeViewport& second,Provider& provider) {
    auto* scene=runtime.CreateScene("Retained vegetation ranges");
    auto* prefix=Object(*scene);
    prefix->GetTransform()->SetLocalPosition({4,0,0});
    auto* host=scene->CreateGameObject("Inline group");
    auto* group=host->AddComponent<ITerrainVegetationComponent>();
    TerrainVegetationData data;
    data.Source={Guid,1};
    auto& part=data.Parts.emplace_back();
    part.Mesh=data.Source;part.Materials={{Guid,11}};part.Casting=ShadowCastingMode::Off;
    data.Instances={{1,{}},{2,{}}};
    for(auto& instance:data.Instances)instance.LocalTransform(0,3)=-.55f;
    data.Instances[1].LocalTransform(1,3)=.55f;
    std::string error;
    Check(group&&group->SetData(data,error),error);
    auto* tail=Object(*scene);
    tail->GetTransform()->SetLocalPosition({.55,0,0});
    const auto view=View(scene);
    for(auto* viewport:{&first,&second})
        Check(Render(*viewport,view).VisibleVegetationInstances==2&&Pixel(*viewport,-.55f)[0]>100&&
              Pixel(*viewport,.55f)[0]>100,"Cannot prime mixed vegetation snapshot");
    Check(scene->DestroyGameObject(tail),"Cannot retire trailing mesh");
    const auto stats=Render(first,view);
    Rebuilt(stats,"Retire trailing mesh");
    Check(stats.VisibleVegetationInstances==2&&!stats.InstanceTransformUploadBytes&&
          Pixel(first,-.55f)[0]>100&&Pixel(first,.55f)[0]<5,"Stable plants were lost or uploaded again");

    // The second viewport missed the intervening rebuild. A material change
    // must invalidate its previous bindings even at the same dense offset.
    part.Materials={{Guid,12}};
    Check(group->SetData(data,error),error);
    for(auto* viewport:{&second,&first})
        Check(Render(*viewport,view).VisibleVegetationInstances==2&&Pixel(*viewport,-.55f)[1]>100&&
              Pixel(*viewport,.55f)[0]<5,"Old material or removed mesh survived a mixed rebuild");
    data.Instances[0].LocalTransform(0,3)=0;
    Check(group->SetData(data,error),error);
    Check(Render(first,view).VisibleVegetationInstances==2&&Pixel(first)[1]>100&&
          Pixel(first,-.55f)[1]<5,"Inline placement change retained the previous transform");
    host->GetTransform()->SetLocalPosition({.55,0,0});
    Check(scene->DestroyGameObject(prefix),"Cannot retire leading mesh");
    for(auto* viewport:{&first,&second})
        Check(Render(*viewport,view).VisibleVegetationInstances==2&&Pixel(*viewport,.55f)[1]>100&&
              Pixel(*viewport)[1]<5,"Host move or earlier mesh removal left stale instance slots");
    host->SetActive(false);
    Check(!Render(first,view).DrawCalls,"Inactive group left stale draws");
    host->SetActive(true);
    Check(Render(first,view).VisibleVegetationInstances==2&&Pixel(first,.55f)[1]>100,
          "Reactivated group lost its material or placement");

    // Streamed data is owned by the viewport. A revision can coincide with
    // an unrelated retirement, before the second reader refreshes its cache.
    provider.CellData=data;
    TerrainVegetationData binding;
    binding.Cell=provider.Cell;
    binding.BoundsMin={-1,-1,-1};binding.BoundsMax={1,1,1};binding.StreamDistance=6;
    Check(group->SetData(binding,error),error);
    tail=Object(*scene);
    for(auto* viewport:{&first,&second})
        Check(Render(*viewport,view).VisibleVegetationInstances==2&&Pixel(*viewport,.55f)[1]>100,
              "Cannot replace inline vegetation with a streamed cell");
    Check(scene->DestroyGameObject(tail),"Cannot retire mesh behind streamed plants");
    Check(Render(first,view).VisibleVegetationInstances==2&&Pixel(first,.55f)[1]>100&&Pixel(first)[0]<5,
          "Streamed group was lost after mesh retirement");
    provider.CellData.Parts[0].Materials={{Guid,11}};
    ++provider.PrototypeRevision;
    Check(Render(second,view).VisibleVegetationInstances==2&&Pixel(second,.55f)[0]>100,
          "Rebuild reused a stale prototype material");
    provider.CellData.Instances[0].LocalTransform(0,3)=-.55f;
    ++provider.CellRevision;
    for(auto* viewport:{&first,&second})
        Check(Render(*viewport,view).VisibleVegetationInstances==2&&Pixel(*viewport)[0]>100&&
              Pixel(*viewport,.55f)[0]<5,"Reader retained an obsolete streamed placement");
}

void CheckSkinCommandBatches(IGRuntime& runtime,IRuntimeViewport& first,IRuntimeViewport& second) {
    auto* scene=runtime.CreateScene("Skin binding lifetime");
    auto* parent=scene->CreateGameObject("Rig");
    auto* object=Object(*scene,parent);
    auto* mesh=object->GetComponent<IMeshComponent>();
    mesh->SetMesh({Guid,3});
    auto* skin=object->AddComponent<ISkinnedMeshRendererComponent>();
    std::array<Mat4,1> pose{};
    const auto view=View(scene);
    Check(skin&&skin->SetSkinPose(pose),"Cannot prime override pose");
    // Exercise a full worker batch on enabled builds. Only the first mesh
    // intersects the camera, so its pose remains identifiable in each view.
    for(unsigned i=1;i<128;++i) {
        auto* extra=Object(*scene,parent);
        extra->GetTransform()->SetLocalPosition({3.0+i,0,0});
        extra->GetComponent<IMeshComponent>()->SetMesh({Guid,3});
        auto* extraSkin=extra->AddComponent<ISkinnedMeshRendererComponent>();
        Check(extraSkin&&extraSkin->SetSkinPose(pose),"Cannot prime batch skin");
    }
    Check(object->AddComponent<IRectTransformComponent>(),"Cannot add a temporary skin companion");
    Check(Render(first,view).DrawCalls==1&&Render(second,view).DrawCalls==1,"Cannot prime skin snapshots");
    // Retiring a non-drawing component does not invalidate render structure.
    // The first viewport sees its exact removal record. The second misses
    // that record and sees the same component count after a replacement.
    Check(object->RemoveComponent<IRectTransformComponent>(),"Cannot retire a skin companion");
    Check(object->AddComponent<IRectTransformComponent>(),"Cannot replace a skin companion");
    pose[0](0,3)=.375f;
    Check(skin->SetSkinPose(pose)&&!Render(first,view).SceneSnapshotRebuilds&&
          Pixel(first,.375f)[0]>100&&Pixel(first)[0]<5,"Single-owner refresh lost its skin");
    for(int i=0;i<2200;++i)parent->SetName(i%2?"Near":"Far");
    Check(!Render(second,view).SceneSnapshotRebuilds&&Pixel(second,.375f)[0]>100&&
          Pixel(second)[0]<5,"A lost companion removal broke the delayed reader");
    Check(object->RemoveComponent<IRectTransformComponent>(),"Cannot remove the replacement companion");
    std::string batchError;
    Check(runtime.BeginConstruction(batchError)&&runtime.EndConstruction(batchError),batchError);
    for(int i=0;i<2200;++i)parent->SetName(i%2?"Forward":"Back");
    pose[0](0,3)=-.375f;
    Check(skin->SetSkinPose(pose),"Cannot update an override after a construction batch");
    for(auto* viewport:{&second,&first})
        Check(!Render(*viewport,view).SceneSnapshotRebuilds&&Pixel(*viewport,-.375f)[0]>100&&
              Pixel(*viewport,.375f)[0]<5,"A command gap lost the live owner or retained a stale palette");
    auto* transient=scene->CreateGameObject("Unrelated");
    Check(scene->DestroyGameObject(transient),"Cannot retire unrelated node");
    pose[0](0,3)=.5f;
    Check(skin->SetSkinPose(pose)&&!Render(first,view).SceneSnapshotRebuilds&&
          Pixel(first,.5f)[0]>100&&Pixel(first)[0]<5,"Unrelated batch lost the updated override");

    // Force the other reader past the retained authoring history without
    // changing render membership. Both readers still need the newest pose.
    for(int i=0;i<2200;++i)parent->SetName(i%2?"Rig A":"Rig B");
    transient=scene->CreateGameObject("Temporary");
    Check(scene->DestroyGameObject(transient),"Cannot advance command batch");
    pose[0](0,3)=-.5f;
    pose[0](2,0)=.5f;
    pose[0](2,3)=-.125f;
    Check(skin->SetSkinPose(pose),"Cannot move skin after journal overflow");
    for(auto* viewport:{&first,&second}) {
        Check(!Render(*viewport,view).SceneSnapshotRebuilds&&Pixel(*viewport,-.5f)[0]>100&&
              Pixel(*viewport,.5f)[0]<5&&mesh->GetLocalBounds().Center.X<-.49f,"Skin rebind lost pose or local bounds");
        const auto bounds=mesh->GetLocalBounds();
        Check(std::abs(bounds.Center.Z+.125f)<1e-5f&&std::abs(bounds.Extents.Z-.1f)<1e-5f,
              "Skin bounds lost the transformed depth axis");
    }
    Check(object->RemoveComponent<ISkinnedMeshRendererComponent>(),"Cannot release bound skin");
    skin=object->AddComponent<ISkinnedMeshRendererComponent>();
    pose[0](0,3)=.25f;
    Check(skin&&skin->SetSkinPose(pose),"Cannot bind replacement skin");
    for(auto* viewport:{&first,&second})
        Check(Render(*viewport,view).SceneSnapshotRebuilds==1&&Pixel(*viewport,.25f)[0]>100&&
              Pixel(*viewport,-.5f)[0]<5,"Replacement skin reused the retired pose");

    // Insert a fully configured skin into the warm snapshot. Change the
    // parent, camera and both poses before the second reader catches up.
    auto* added=runtime.CreateGameObject("Attached skin");
    Check(added,"Cannot allocate detached skin");
    auto* addedMesh=added->AddComponent<IMeshComponent>();
    addedMesh->SetMesh({Guid,3});
    Check(added->AddComponent<IMeshRendererComponent>()->SetMaterials({{Guid,11}}),"Cannot set attached material");
    auto* addedSkin=added->AddComponent<ISkinnedMeshRendererComponent>();
    pose[0](0,3)=-.6f;
    Check(addedSkin&&addedSkin->SetSkinPose(pose)&&parent->AddChild(added,false),"Cannot attach configured skin");
    Check(!Render(first,view).SceneSnapshotRebuilds&&Pixel(first,-.6f)[0]>100&&Pixel(first,.25f)[0]>100,
          "Inserted skin was missing or displaced an existing draw");
    parent->GetTransform()->SetLocalPosition({3,0,0});
    auto moved=view;
    moved.Camera.Position={3,0,3};
    Check(TryMakeLookAt(moved.Camera.Position,{3,0,0},{0,1,0},moved.Camera.View),"Cannot track skin hierarchy");
    pose[0](0,3)=.65f;
    Check(addedSkin->SetSkinPose(pose),"Cannot move inserted skin");
    pose[0](0,3)=-.25f;
    Check(skin->SetSkinPose(pose),"Cannot move replacement skin");
    for(auto* viewport:{&first,&second}) {
        Check(!Render(*viewport,moved).SceneSnapshotRebuilds&&Pixel(*viewport,.65f)[0]>100&&
              Pixel(*viewport,-.25f)[0]>100&&Pixel(*viewport,-.6f)[0]<5&&Pixel(*viewport,.25f)[0]<5&&
              addedMesh->GetLocalBounds().Center.X>.64f&&mesh->GetLocalBounds().Center.X<-.24f,
              "Moving view lost a pose or used the wrong skin binding");
        Check(Render(*viewport,view).DrawCalls==0,"Old camera saw a stale skin transform");
    }

    // Removing the first draw shifts every survivor into a different slot.
    // Rebuild with a new material and pose, then reactivate the same mesh
    // after an ancestor moved while its renderer was dormant.
    Check(scene->DestroyGameObject(object),"Cannot retire the first skin");
    parent->GetTransform()->SetLocalPosition({});
    pose[0](0,3)=-.45f;
    Check(addedSkin->SetSkinPose(pose)&&added->GetComponent<IMeshRendererComponent>()->SetMaterial(0,{Guid,12}),
          "Cannot update shifted skin bindings");
    for(auto* viewport:{&first,&second}) {
        const auto stats=Render(*viewport,view);
        const auto sample=Pixel(*viewport,-.45f);
        Check(stats.SceneSnapshotRebuilds==1&&stats.DrawCalls==1&&sample[0]<5&&sample[1]+sample[2]>100&&
              Pixel(*viewport,.65f)[0]<5&&addedMesh->GetLocalBounds().Center.X<-.44f,
              "A shifted skin retained a previous slot's material, bounds or pose");
    }
    // An already resident plain mesh must still report a failed skin binding.
    addedMesh->SetMesh({Guid,1});
    for(auto* viewport:{&first,&second}) {
        const auto stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.DrawCalls&&
              viewport->GetLastError().find("no complete prepared bone bindings")!=std::string::npos,
              "Resident mesh replacement bypassed the skin diagnostic");
    }
    added->SetActive(false);
    addedMesh->SetMesh({Guid,3});
    for(auto* viewport:{&first,&second})
        Check(Render(*viewport,view).DrawCalls==0&&viewport->GetLastError().empty(),
              "Dormant mesh retained a failed binding or draw");
    parent->GetTransform()->SetLocalPosition({.2,0,0});
    pose[0](0,3)=.3f;
    Check(addedSkin->SetSkinPose(pose),"Cannot update dormant skin");
    added->SetActive(true);
    for(auto* viewport:{&second,&first}) {
        const auto stats=Render(*viewport,view);
        const auto sample=Pixel(*viewport,.5f);
        Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==1&&sample[1]+sample[2]>100&&viewport->GetLastError().empty()&&
              addedMesh->GetLocalBounds().Center.X>.29f,"Reactivated skin lost its ancestor transform or pose");
    }
    Check(scene->DestroyGameObject(parent),"Cannot retire bound hierarchy");
    Check(Render(first,view).DrawCalls==0&&Render(second,view).DrawCalls==0,"Retired skin remained bound");
    Check(runtime.DestroyScene(scene),"Cannot retire skin test scene");
}

void CheckNonDrawingComponents(IGRuntime& runtime,IRuntimeViewport& viewport,const RenderView& view) {
    auto* scene=view.Scene;
    auto* node=scene->CreateGameObject("Logic");
    const auto reference=Pixel(viewport);
    unsigned rebuilds=0;
    const auto unchanged=[&] {
        const auto stats=Render(viewport,view);
        rebuilds+=stats.SceneSnapshotRebuilds;
        Check(stats.DrawCalls==1&&Pixel(viewport)==reference,"Logic edit changed the source draw");
    };
    unchanged();
    auto* body=node->AddComponent<IRigidbodyComponent>();
    auto* shape=node->AddComponent<ICapsuleColliderComponent>();
    auto* camera=node->AddComponent<ICameraComponent>();
    std::string error;
    auto* script=runtime.AddScriptComponent(node,"Observer",{Guid,1},0,error);
    Check(body&&shape&&camera&&script,"Cannot create non-drawing components: "+error);
    unchanged();
    Check(body->SetGravityFactor(0),"Cannot change gravity");unchanged();
    auto capsule=shape->GetShape();capsule.Height+=1;
    Check(shape->SetShape(capsule),"Cannot change shape");unchanged();
    auto cameraView=view;
    node->GetTransform()->SetLocalPosition(view.Camera.Position-WorldPoint{});
    Check(camera->LookAt({0,0,0})&&camera->GetPresentationViewMatrix(cameraView.Camera.View),
          "Cannot aim component camera");
    auto projection=view.Camera.Projection;projection.FarPlane=2;
    Check(camera->SetSettings(projection),"Cannot clip the source with component camera");
    cameraView.Camera.Projection=camera->GetSettings();
    const auto clipped=Render(viewport,cameraView);
    rebuilds+=clipped.SceneSnapshotRebuilds;
    Check(!clipped.DrawCalls&&!Pixel(viewport)[0],"Camera far plane retained the source draw");
    Check(camera->SetSettings(view.Camera.Projection),"Cannot restore camera settings");
    cameraView.Camera.Projection=camera->GetSettings();
    const auto restored=Render(viewport,cameraView);
    rebuilds+=restored.SceneSnapshotRebuilds;
    Check(restored.DrawCalls==1&&Pixel(viewport)==reference,"Restored camera left stale projection");
    projection.CullingMask=0;
    projection.FarPlane=view.Camera.Projection.FarPlane;
    Check(camera->SetSettings(projection),"Cannot set camera layer mask");
    cameraView.Camera.Projection=camera->GetSettings();
    Rebuilt(Render(viewport,cameraView),"Component camera mask");
    Check(!Pixel(viewport)[0],"Excluded layer still visible");
    Rebuilt(Render(viewport,view),"Restored camera mask");
    script->SetEnabled(false);unchanged();
    node->SetActive(false);unchanged();
    Check(runtime.RemoveScriptComponent(node,script->GetScriptInstanceID(),error)&&
          node->RemoveComponent<ICameraComponent>()&&node->RemoveComponent<ICapsuleColliderComponent>()&&
          node->RemoveComponent<IRigidbodyComponent>(),"Cannot remove non-drawing components");
    unchanged();
    Check(scene->DestroyGameObject(node),"Cannot retire logic node");unchanged();
    Check(!rebuilds,"Non-drawing edits rebuilt the object snapshot "+std::to_string(rebuilds)+" times");
}

void CheckMeshMembership(IRuntimeViewport& viewport,const RenderView& view,IGameObject& mesh) {
    const auto reference=Pixel(viewport);
    auto* camera=mesh.AddComponent<ICameraComponent>();
    Check(camera,"Cannot add a camera to a mesh");
    mesh.SetActive(false);
    Rebuilt(Render(viewport,view),"Inactive mixed mesh");
    Check(!Pixel(viewport)[0],"Inactive mixed mesh is visible");
    Check(mesh.RemoveComponent<ICameraComponent>(),"Cannot restore dormant mesh eligibility");
    Rebuilt(Render(viewport,view),"Restore dormant slot");
    mesh.SetActive(true);
    Check(!Render(viewport,view).SceneSnapshotRebuilds&&Pixel(viewport)==reference,
          "Removing the camera from a dormant mesh lost its slot");
}

void CheckAnimatorLayers(IGRuntime& runtime,IRuntimeViewport& all,IRuntimeViewport& subset) {
    auto* scene=runtime.CreateScene("Animator layers");
    auto* rig=scene->CreateGameObject("Rig");
    auto* driver=scene->CreateGameObject("Animated parent",rig);
    auto* joint=scene->CreateGameObject("Joint",driver);
    auto* child=Object(*scene,rig);
    child->GetComponent<IMeshComponent>()->SetMesh({Guid,3});
    auto* animator=rig->AddComponent<IAnimatorComponent>();
    animator->SetSkeleton({Guid,21});
    auto* skin=child->AddComponent<ISkinnedMeshRendererComponent>();
    Check(animator->SetNodeBindings({{"/parent",driver->GetInstanceID()},{"joint",joint->GetInstanceID()}})&&
          skin&&skin->SetAnimatorObjectID(rig->GetInstanceID()),"Cannot bind layered skin");
    Check(animator->PlayClip({Guid,22},0,1,false),animator->GetLastError());
    auto view=View(scene),filtered=view;
    filtered.Camera.Projection.CullingMask=1;
    Render(all,view);Render(subset,filtered);
    const auto red=Pixel(all);
    Check(red[0]>100&&Pixel(subset)==red,"Missing layered skin baseline");

    runtime.ProcessPendingEvents();
    struct Probe final:IRuntimeListener,IRuntimePropertyObserver {
        std::uint64_t SceneID=0,ObjectID=0;
        unsigned Layers=0,Visuals=0,Properties=0;
        void OnSceneNodeEvent(const SceneNodeEvent& event) override {
            if(event.Type==SceneNodeEventType::LayerChanged&&event.SceneID==SceneID&&event.ObjectID==ObjectID)++Layers;
        }
        void OnSceneVisualChanged(std::uint64_t sceneID) override {if(sceneID==SceneID)++Visuals;}
        void OnRuntimeObjectPropertiesChanged(std::uint64_t sceneID,std::uint64_t objectID) override {
            if(sceneID==SceneID&&objectID==ObjectID)++Properties;
        }
    } probe;
    probe.SceneID=scene->GetInstanceID();
    probe.ObjectID=rig->GetInstanceID();
    const auto revision=scene->GetAuthoringRevision();
    const bool listening=runtime.RegisterListener(&probe);
    const bool observing=runtime.RegisterObjectPropertyObserver(probe.ObjectID,&probe);
    const bool changed=rig->SetLayer(31);
    runtime.ProcessPendingEvents();
    runtime.UnregisterObjectPropertyObserver(probe.ObjectID,&probe);
    runtime.UnregisterListener(&probe);
    std::vector<SceneAuthoringChange> changes;
    Check(listening&&observing&&changed&&probe.Layers==1&&probe.Visuals==1&&probe.Properties==1&&
          scene->GetAuthoringChanges(revision,changes)&&changes.size()==1&&changes[0].ObjectID==probe.ObjectID&&
          changes[0].Type==SceneNodeEventType::LayerChanged,"Animator layer edit lost or duplicated notifications");
    for(auto* reader:{&subset,&all}) {
        const auto stats=Render(*reader,reader==&all?view:filtered);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*reader)==red,
              "Animator layer rebuilt snapshots or masked a child");
    }

    Check(animator->SeekClip(.5f),animator->GetLastError());
    constexpr float x=.375f;
    WorldBounds bounds;
    SceneRaycastHit hit;
    const WorldRay ray{{x,0,3},{0,0,-1}};
    Check(subset.GetWorldBounds(scene,child->GetInstanceID(),bounds)&&std::abs(bounds.Center.X-x)<1e-5&&
          subset.Raycast(scene,ray,hit,1)&&hit.ObjectID==child->GetInstanceID()&&!subset.Raycast(scene,ray,hit,1u<<31),
          "Skin bounds or picking used the Animator layer or an old pose");
    for(auto* reader:{&all,&subset})
        Check(!Render(*reader,reader==&all?view:filtered).SceneSnapshotRebuilds&&Pixel(*reader,x)==red&&!Pixel(*reader)[0],
              "Changing Animator layer lost the next pose");
    Check(child->SetLayer(1),"Cannot change the skinned child's layer");
    Rebuilt(Render(subset,filtered),"Skinned child leaving mask");
    Check(!Pixel(subset,x)[0]&&!subset.Raycast(scene,ray,hit,1)&&subset.Raycast(scene,ray,hit,2)&&
          hit.ObjectID==child->GetInstanceID()&&!Render(all,view).SceneSnapshotRebuilds&&Pixel(all,x)==red,
          "Child layer change left stale picking or affected the unfiltered view");
    filtered.Camera.Projection.CullingMask=2;
    Rebuilt(Render(subset,filtered),"Camera including skinned child");
    Check(Pixel(subset,x)==red&&rig->SetLayer(0)&&!Render(subset,filtered).SceneSnapshotRebuilds&&
          Pixel(subset,x)==red,"Camera mask or repeated parent layer change lost the child");

    // The same Animator now owns a draw. Its own layer must affect membership.
    rig->AddComponent<IMeshComponent>()->SetMesh({Guid,1});
    Check(rig->AddComponent<IMeshRendererComponent>()->SetMaterials({{Guid,11}}),"Cannot add an Animator mesh");
    Render(all,view);Render(subset,filtered);
    Check(Pixel(all)==red&&!Pixel(subset)[0]&&Pixel(subset,x)==red,"Mixed Animator ignored camera mask");
    Check(rig->SetLayer(1),"Cannot include Animator mesh");
    Rebuilt(Render(subset,filtered),"Animator mesh entering mask");
    Check(Pixel(subset)==red&&Pixel(subset,x)==red,"Animator mesh or its child failed to enter mask");
    Check(runtime.DestroyScene(scene),"Cannot retire Animator layer test scene");
}

void CheckMixedParentLayers(IGRuntime& runtime,IRuntimeViewport& all,IRuntimeViewport& subset) {
    // Single-backend SDKs can omit the platform default. Exercise the collider
    // query with the available backend without skipping the rendering checks.
    std::string error;
    auto settings=runtime.GetProjectSettings();
    if(!dynamic_cast<const IPhysicsBackendProbe&>(runtime).IsPhysicsBackendAvailable(settings.PhysicsBackend,error)) {
        settings.PhysicsBackend=settings.PhysicsBackend==PhysicsBackend::PhysX?PhysicsBackend::Jolt:PhysicsBackend::PhysX;
        Check(runtime.SetProjectSettings(settings,error),error);
    }
    for(bool animatorFirst:{true,false}) {
        auto* scene=runtime.CreateScene("Mixed parent layers");
        auto* parent=scene->CreateGameObject("Driver");
        if(animatorFirst)Check(parent->AddComponent<IAnimatorComponent>(),"Cannot add leading Animator");
        Check(runtime.AddScriptComponent(parent,"Observer",{Guid,1},0,error),error);
        Check(parent->AddComponent<IBoxColliderComponent>()&&parent->AddComponent<ICameraComponent>(),
              "Cannot add non-drawing components");
        if(!animatorFirst)Check(parent->AddComponent<IAnimatorComponent>(),"Cannot add trailing Animator");
        auto* child=Object(*scene,parent);
        // The renderer precedes the Animator here, opposite to CheckAnimatorLayers.
        Check(child->AddComponent<IAnimatorComponent>(),"Cannot add Animator after renderer");
        const auto view=View(scene);
        auto filtered=view;filtered.Camera.Projection.CullingMask=1;
        const WorldRay ray{{0,0,3},{0,0,-1}};
        const auto colliderHit=[&](std::uint32_t mask) {
            PhysicsRaycastHit hit;
            PhysicsQuerySettings query;query.CollisionMask=mask;
            const bool found=runtime.Raycast(scene,ray,10,hit,query,error);
            Check(error.empty()&&(!found||hit.Collider.ObjectID==parent->GetInstanceID()),
                  "Unexpected mixed parent physics query result: "+error);
            return found;
        };
        Check(colliderHit(1),"Missing parent collider before layer edit");
        Render(all,view);Render(subset,filtered);
        const auto reference=Pixel(all);
        Check(reference[0]>100&&Pixel(subset)==reference,"Missing mixed parent baseline");
        Check(parent->SetLayer(31)&&!colliderHit(1)&&colliderHit(1u<<31),
              "Non-drawing parent layer change did not update its collider");
        for(auto* reader:{&subset,&all}) {
            const auto stats=Render(*reader,reader==&all?view:filtered);
            Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*reader)==reference,
                  "Mixed parent layer rebuilt snapshots or hid the child");
        }
        Check(child->SetLayer(31)&&Render(all,view).DrawCalls==1&&Pixel(all)==reference&&
              !Render(subset,filtered).DrawCalls&&!Pixel(subset)[0],
              "A trailing Animator concealed the renderer's layer change");
        Check(runtime.DestroyScene(scene),"Cannot retire mixed parent scene");
    }
}

void CheckLayerChanges(IGRuntime& runtime,IRuntimeViewport& all,IRuntimeViewport& subset) {
    auto* scene=runtime.CreateScene("Layers");
    auto* mesh=Object(*scene);
    auto view=View(scene),filtered=view;
    filtered.Camera.Projection.CullingMask=1;
    Render(all,view);Render(subset,filtered);
    const auto reference=Pixel(all);
    Check(reference[0]>100&&Pixel(subset)==reference,"Missing layer baseline");
    Check(mesh->SetLayer(31),"Cannot change layer");
    Rebuilt(Render(subset,filtered),"Leaving layer mask");
    Check(!Pixel(subset)[0],"Filtered view retained an excluded mesh");
    Check(!Render(all,view).SceneSnapshotRebuilds&&Pixel(all)==reference,"Layer change rebuilt unfiltered view");
    Check(mesh->SetLayer(1),"Cannot move between excluded layers");
    Check(!Render(subset,filtered).SceneSnapshotRebuilds&&!Pixel(subset)[0],"Excluded mesh affected filtered view");
    mesh->SetActive(false);
    Check(mesh->SetLayer(0),"Cannot change hidden layer");
    Check(!Render(all,view).SceneSnapshotRebuilds&&!Pixel(all)[0],"Hidden mesh became visible");
    Rebuilt(Render(subset,filtered),"Re-entering mask while dormant");
    mesh->SetActive(true);
    Check(!Render(subset,filtered).SceneSnapshotRebuilds&&Pixel(subset)==reference&&
          !Render(all,view).SceneSnapshotRebuilds&&Pixel(all)==reference,"Dormant layer re-entry lost its draw");
    // A slow reader can miss either the transform log alone or both logs.
    Check(mesh->SetLayer(2),"Cannot change layer before animation burst");
    auto* other=scene->CreateGameObject("Other");
    for(unsigned i=0;i<2100;++i) {
        mesh->GetTransform()->SetLocalPosition({0,0,double(i&1)});
        other->GetTransform()->SetLocalPosition({0,0,double(i&1)});
    }
    mesh->GetTransform()->SetLocalPosition({});
    Check(!Render(all,view).SceneSnapshotRebuilds&&Pixel(all)==reference,"Lost layer edit after transform overflow");
    Check(!Render(subset,filtered).DrawCalls&&!Pixel(subset)[0],"Transform overflow lost mask exclusion");
    Check(mesh->SetLayer(0),"Cannot change layer before binding burst");
    auto* renderer=mesh->GetComponent<IMeshRendererComponent>();
    for(unsigned i=0;i<2100;++i) {
        mesh->SetActive(false);
        Check(renderer->SetMaterial(0,{Guid,12}),"Cannot change dormant material");
        mesh->SetActive(true);
        Check(renderer->SetMaterial(0,{Guid,11}),"Cannot restore material");
        mesh->GetComponent<IMeshComponent>()->SetMesh({Guid,2});
        mesh->GetComponent<IMeshComponent>()->SetMesh({Guid,1});
    }
    Check(Render(subset,filtered).DrawCalls==1&&Pixel(subset)==reference,"Lost layer re-entry after binding overflow");
    Check(Render(all,view).DrawCalls==1&&Pixel(all)==reference,"Slow reader lost the last layer or binding");
}

void CheckMixedLayerChanges(IGRuntime& runtime,IRuntimeViewport& all,IRuntimeViewport* subset,unsigned edits) {
    auto* scene=runtime.CreateScene("Layer changes beside resident vegetation");
    auto* mesh=Object(*scene);
    auto* neighbor=Object(*scene);
    neighbor->GetTransform()->SetLocalPosition({.55,0,0});
    // Both ordinary meshes can batch in color, but only the edited one casts.
    Check(neighbor->GetComponent<IMeshRendererComponent>()->SetShadowCastingMode(ShadowCastingMode::Off),
          "Cannot disable neighbor shadow");
    auto* host=scene->CreateGameObject("Resident plants");
    auto* group=host->AddComponent<ITerrainVegetationComponent>();
    TerrainVegetationData data;
    data.Source={Guid,1};
    auto& part=data.Parts.emplace_back();
    part.Mesh=data.Source;part.Materials={{Guid,11}};
    data.Instances={{1,{}},{2,{}}};
    for(auto& instance:data.Instances)instance.LocalTransform(0,3)=-.55f;
    data.Instances[1].LocalTransform(1,3)=.55f;
    std::string error;
    Check(group&&group->SetData(data,error),error);
    auto* sun=scene->CreateGameObject("Layer zero light")->AddComponent<ILightComponent>();
    auto light=sun->GetSettings();
    light.CullingMask=1;light.Shadows.Enabled=true;light.Shadows.CascadeCount=1;light.Shadows.Resolution=256;
    Check(sun->SetSettings(light),"Cannot configure layer shadows");
    const auto view=View(scene);
    auto filtered=view;filtered.Camera.Projection.CullingMask=1;
    const auto initial=Render(all,view);
    const auto reference=Pixel(all);
    Check(initial.DrawCalls==2&&initial.ShadowDrawCalls==2&&initial.VisibleVegetationInstances==2&&
          reference[0]>100&&Pixel(all,-.55f)==reference,"Missing mixed layer baseline");
    if(subset)Render(*subset,filtered);
    // With --benchmark-mixed-layer --frame-timing=<prefix>, every edit must
    // report two reused_vegetation_draws and two reused_vegetation_casters.
    for(unsigned i=0;i<edits;++i) {
        const bool outside=(i%2)==0;
        Check(mesh->SetLayer(outside?1:0),"Cannot edit mixed mesh layer");
        const auto stats=Render(all,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.InstanceTransformUploadBytes&&stats.VisibleObjects==4&&
              stats.VisibleVegetationInstances==2&&stats.DrawCalls==(outside?3u:2u),
              "Ordinary layer edit lost plants, uploaded transforms or failed to regroup meshes");
        Check(stats.ShadowMapUpdates==1&&stats.ShadowDrawCalls==(outside?1u:2u),
              "Ordinary caster did not leave or re-enter the light mask");
        if(subset) {
            Check(Pixel(all)==reference&&Pixel(all,-.55f)==reference,"Layer edit lost visible geometry");
            const auto masked=Render(*subset,filtered);
            Rebuilt(masked,"Mixed camera layer membership");
            Check(masked.VisibleVegetationInstances==2&&Pixel(*subset,-.55f)==reference&&
                  (outside?Pixel(*subset)[0]==0:Pixel(*subset)==reference),
                  "Filtered viewport lost plants or retained the wrong mesh layer");
        }
    }
    Check(Pixel(all,-.55f)==reference&&Pixel(all)==reference&&Pixel(all,.55f)==reference&&
          !Render(all,view).ShadowMapUpdates,"Layer edits changed pixels or prevented idle shadow reuse");
    if(subset) {
        // Editing the vegetation owner itself must still retire its packets.
        Check(host->SetLayer(1),"Cannot move plants out of layer zero");
        const auto moved=Render(all,view);
        Check(moved.VisibleVegetationInstances==2&&moved.ShadowDrawCalls==1&&Pixel(all,-.55f)==reference&&
              !Render(*subset,filtered).VisibleVegetationInstances&&!Pixel(*subset,-.55f)[0],
              "Plant layer edit retained obsolete shadow or color packets");
        Check(host->SetLayer(0)&&Render(all,view).ShadowDrawCalls==2&&
              Render(*subset,filtered).VisibleVegetationInstances==2&&Pixel(*subset,-.55f)==reference,
              "Plant packets did not return to the camera and light masks");

        // Later companions cannot hide the layer dependencies of earlier components.
        auto* lightOwner=sun->GetGameObject();
        Check(lightOwner->AddComponent<IAnimatorComponent>()&&host->AddComponent<IAnimatorComponent>(),
              "Cannot add companions to the light and vegetation");
        Render(all,view);Render(*subset,filtered);
        Check(lightOwner->SetLayer(3),"Cannot change mixed light layer");
        for(auto* reader:{subset,&all}) {
            const auto stats=Render(*reader,reader==&all?view:filtered);
            Check(stats.LightSnapshotRebuilds==1&&stats.ShadowDrawCalls==2&&Pixel(*reader,-.55f)==reference,
                  "Changing a mixed light owner lost the light or altered its culling mask");
        }
        Check(host->SetLayer(3)&&Render(all,view).ShadowDrawCalls==1&&Pixel(all,-.55f)==reference&&
              !Render(*subset,filtered).VisibleVegetationInstances&&!Pixel(*subset,-.55f)[0],
              "A trailing Animator concealed the vegetation layer change");
    }
}

void MeasureSnapshotEdits(IGRuntime& runtime,IRuntimeViewport& viewport,bool layers) {
    auto* scene=runtime.CreateScene("Branch refresh");
    constexpr unsigned meshes=4096,visible=32,frames=48;
    IGameObject* target=nullptr;
    for(unsigned i=0;i<meshes;++i) {
        auto* mesh=Object(*scene);
        if(!i)target=mesh;
        if(i>=visible)mesh->GetTransform()->SetLocalPosition({4,0,0});
    }
    auto* body=scene->CreateGameObject("Body")->AddComponent<IRigidbodyComponent>();
    Check(body&&body->SetGravityFactor(0),"Cannot prepare benchmark body");
    const auto view=View(scene);
    Render(viewport,view);
    Render(viewport,view);
    const auto reference=Pixel(viewport);
    Check(reference[0]>100,"Benchmark failed to draw source pixels");
    unsigned rebuilds=0;
    std::uint64_t bytes=0;
    const auto start=std::chrono::steady_clock::now();
    for(unsigned i=0;i<frames;++i) {
        if(layers)Check(target->SetLayer(i%2?0:1),"Cannot update benchmark layer");
        else Check(body->SetGravityFactor(i%2?0.f:1.f),"Cannot update benchmark body");
        const auto stats=Render(viewport,view);
        // A mesh on a distinct layer must leave the instance batch and
        // submit a separate draw, then rejoin on the next frame.
        const unsigned single=layers&&!(i%2)?1:0;
        Check(stats.VisibleObjects==visible&&stats.InstancedInstances==visible-single&&stats.DrawCalls==1+single,
              "Unexpected layer grouping or visible instance count");
        rebuilds+=stats.SceneSnapshotRebuilds;
        bytes+=stats.InstanceTransformUploadBytes;
    }
    const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    Check(Pixel(viewport)==reference,"Benchmark changed output pixels");
    std::cout<<"edit="<<(layers?"layer":"body")<<" meshes="<<meshes<<" visible="<<visible<<" frames="<<frames<<" rebuilds="<<rebuilds
             <<" transform_bytes="<<bytes<<" submit_ms_per_frame="<<elapsed/frames<<'\n';
}

void CheckMeshInsertion(IGRuntime& runtime,IRuntimeViewport& viewport,IRuntimeViewport& second) {
    auto* scene=runtime.CreateScene("Mesh insertion");
    auto* group=scene->CreateGameObject("Earlier group");
    auto* later=Object(*scene);
    const auto view=View(scene);
    Check(Render(viewport,view).DrawCalls==1&&Render(second,view).DrawCalls==1,"Cannot prime insertion snapshots");
    auto attach=[&](IGameObject& parent,double x) {
        auto* object=runtime.CreateGameObject("New mesh");
        Check(object,"Cannot allocate detached mesh");
        object->AddComponent<IMeshComponent>()->SetMesh({Guid,1});
        Check(object->AddComponent<IMeshRendererComponent>()->SetMaterials({{Guid,12}}),"Cannot bind inserted material");
        object->GetTransform()->SetLocalPosition({x,0,0});
        Check(parent.AddChild(object,false),"Cannot attach a configured mesh");
        return object;
    };
    auto* right=attach(*scene,.65);
    auto* left=attach(*group,-.65);
    const auto inserted=Render(viewport,view);
    Check(!inserted.SceneSnapshotRebuilds&&!inserted.LightSnapshotRebuilds&&inserted.VisibleObjects==3&&
        Pixel(viewport,-.65f)[1]>100&&Pixel(viewport)[0]>100&&Pixel(viewport,.65f)[1]>100,
        "Attaching configured meshes rebuilt the scene or lost an inserted draw");
    // Let the second reader fall behind the transform journal. The attachment
    // must remain discoverable and activation must use the final hierarchy.
    for(unsigned i=0;i<2200;++i) {
        group->GetTransform()->SetLocalPosition({i%2?.25:0.,0,0});
        later->GetTransform()->SetLocalPosition({i%2?0.:.1,0,0});
    }
    right->SetActive(false);
    for(auto* target:{&viewport,&second}) {
        const auto updated=Render(*target,view);
        Check(!updated.SceneSnapshotRebuilds&&updated.VisibleObjects==2&&Pixel(*target,-.4f)[1]>100&&
            Pixel(*target)[0]>100&&Pixel(*target,.65f)[1]==0,"Lagging reader lost an attachment or its final transform");
    }
    // Evict an insertion from the binding history. Only the reader which
    // never saw this mesh needs to rediscover membership. The other refreshes
    // its known draws, including the final state of dormant slots.
    auto* newest=attach(*group,-.95);
    Check(!Render(viewport,view).SceneSnapshotRebuilds,"Another insertion rebuilt the current view");
    for(unsigned i=0;i<2200;++i) {
        left->SetActive(i%2==0);
        right->SetActive(i%2!=0);
    }
    for(auto* target:{&viewport,&second}) {
        const auto refreshed=Render(*target,view);
        Check(refreshed.SceneSnapshotRebuilds==(target==&second?1u:0u)&&refreshed.VisibleObjects==3&&
            Pixel(*target,-.7f)[1]>100&&Pixel(*target,-.4f)[1]==0&&Pixel(*target,.65f)[1]>100,
            "Binding history overflow lost a mesh or rebuilt a reader with known membership");
    }
    Check(scene->DestroyGameObject(newest),"Cannot remove latest insertion");
    Check(scene->DestroyGameObject(left),"Cannot destroy inserted mesh");
    right->SetActive(true);
    for(auto* target:{&second,&viewport}) {
        const auto removed=Render(*target,view);
        Check(removed.VisibleObjects==2&&Pixel(*target,-.4f)[1]==0&&Pixel(*target,.65f)[1]>100,
            "Destroyed mesh survived or a different attachment failed to reactivate");
    }
}

void CheckMeshPreviews(IRuntimeViewport& viewport,IRuntimeViewport& second,IGameObject& object,const RenderView& view) {
    auto* mesh=object.GetComponent<IMeshComponent>();
    auto* renderer=object.GetComponent<IMeshRendererComponent>();
    Check(renderer->SetMaterial(0,{Guid,11}),"Cannot select the mesh preview test material");
    auto previewView=view;
    std::array<RenderMeshPreview,1> previews{
        RenderMeshPreview{object.GetInstanceID(),1,std::make_shared<MeshRenderData>(TriangleMesh(.65f))}
    };
    previewView.MeshPreviews=previews;

    auto stats=Render(viewport,previewView);
    const auto previewPixel=Pixel(viewport,.65f);
    Check(stats.DrawCalls==1&&previewPixel[0]>100&&previewPixel[1]==0&&previewPixel[2]==0&&Pixel(viewport)[0]==0,
        "Preview did not replace the visible mesh while keeping the original material");
    Check(mesh->GetMesh()==ResourceReference{Guid,1}&&renderer->GetMaterial(0)==ResourceReference{Guid,11},
        "Preview changed the scene's mesh or material binding");
    SceneRaycastHit hit;
    Check(viewport.Raycast(view.Scene,{{0,0,3},{0,0,-1}},hit)&&hit.ObjectID==object.GetInstanceID()&&
        !viewport.Raycast(view.Scene,{{.65f,0,3},{0,0,-1}},hit),
        "Preview changed the canonical mesh used by runtime raycasts");

    stats=Render(second,view);
    Check(stats.DrawCalls==1&&Pixel(second)[0]>100&&Pixel(second,.65f)[0]==0,
        "Preview leaked to another viewport");

    ++previews[0].Revision;
    previews[0].Mesh=std::make_shared<MeshRenderData>(TriangleMesh(-.65f));
    stats=Render(viewport,previewView);
    Check(stats.DrawCalls==1&&Pixel(viewport,-.65f)[0]>100&&Pixel(viewport,.65f)[0]==0,
        "A preview revision retained the previous geometry");

    stats=Render(viewport,view);
    Check(stats.DrawCalls==1&&Pixel(viewport)[0]>100&&Pixel(viewport,-.65f)[0]==0,
        "Removing the preview did not restore the canonical geometry in the same viewport");
}

// A plain mesh can enter or leave the retained set without changing its
// material. Check actual pixels as well as the incremental frame counters.
void CheckMovingMeshGroup(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("Moving mesh group");
    auto* root=scene->CreateGameObject("Group");
    auto* left=Object(*scene,root);
    auto* right=Object(*scene,root);
    left->GetTransform()->SetLocalPosition({-.5,0,0});
    right->GetTransform()->SetLocalPosition({.5,0,0});
    Check(right->GetComponent<IMeshRendererComponent>()->SetMaterial(0,{Guid,12}),
          "Cannot assign group material");
    std::string error;
    auto* script=runtime.AddScriptComponent(left,"Observer",{Guid,1},0,error);
    Check(script,"Cannot add mesh observer: "+error);
    const auto view=View(scene);
    Check(Render(viewport,view).VisibleObjects==2&&Pixel(viewport,-.5f)[0]>100&&Pixel(viewport,.5f)[1]>100,
          "Scripted mesh lost its native bindings");
    // Same reflected basis, distinct translations. Reusing the first mesh's
    // normal must preserve both the second position and the new winding.
    root->GetTransform()->SetLocalScale({-1,.75f,1});
    const auto reflected=Render(viewport,view);
    Check(!reflected.SceneSnapshotRebuilds&&reflected.VisibleObjects==2&&
          Pixel(viewport,-.5f)[1]>100&&Pixel(viewport,.5f)[0]>100,"Reflected group lost a mesh or its position");
    right->GetTransform()->SetLocalScale({0,1,1});
    root->GetTransform()->SetLocalPosition({.125,0,0});
    Check(Render(viewport,view).VisibleObjects==1&&Pixel(viewport,.625f)[0]>100&&
          viewport.GetLastError().find("singular")!=std::string::npos,"Singular sibling reused a valid basis");
    right->GetTransform()->SetLocalScale({-1,1,1});
    Check(runtime.RemoveScriptComponent(left,script->GetScriptInstanceID(),error),error);
    Check(Render(viewport,view).VisibleObjects==2&&Pixel(viewport,-.375f)[1]>100&&
          Pixel(viewport,.625f)[0]>100&&viewport.GetLastError().empty(),"Mixed winding or script removal lost a draw");
    Check(runtime.DestroyScene(scene),"Cannot retire moving group");
}

void CheckDormantMesh(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("Dormant mesh snapshots");
    Check(scene,"Cannot create dormant mesh scene");
    auto* parent=scene->CreateGameObject("Parent");
    Check(parent,"Cannot create dormant mesh parent");
    auto* object=Object(*scene,parent);
    auto* transform=object->GetTransform();
    const auto view=View(scene);
    Check(Render(viewport,view).DrawCalls==1,"Dormant mesh fixture did not draw");
    const auto reference=Pixel(viewport);
    Check(reference[0]>100&&reference[1]==0&&reference[2]==0,"Expected a red reference triangle");

    for(unsigned pass=0;pass<2;++pass) {
        object->SetActive(false);
        Check(object->AddComponent<IRectTransformComponent>(),"Cannot add a temporary RectTransform");
        // Force cold extraction with four components. UI removal alone can
        // make this mesh eligible for the three-component activation path.
        Check(object->SetLayer(std::uint8_t(pass+1)),"Cannot change dormant mesh layer");
        const auto hidden=Render(viewport,view);
        Check(hidden.SceneSnapshotRebuilds==1&&!hidden.DrawCalls&&Pixel(viewport)[0]==0,
            "Inactive mesh with RectTransform remained visible");
        Check(object->RemoveComponent<IRectTransformComponent>(),"Cannot remove dormant RectTransform");
        object->SetActive(true);
        if(pass) {
            // Alternate two IDs so adjacent edits do not coalesce. Keep the
            // final world position unchanged across the 4096-entry journal.
            for(unsigned i=0;i<2200;++i) {
                const double x=i%2?0.:.25;
                transform->SetLocalPosition({x,0,0});
                parent->GetTransform()->SetLocalPosition({-x,0,0});
            }
        }
        Check(Render(viewport,view).DrawCalls==1&&Pixel(viewport)==reference,
            pass?"Journal overflow lost a reactivated mesh":"Removing UI left a reactivated mesh without a draw slot");
        const auto idle=Render(viewport,view);
        Check(!idle.SceneSnapshotRebuilds&&idle.DrawCalls==1&&Pixel(viewport)==reference,
            "Reactivated mesh did not survive its idle frame");
    }

    // A valid retained slot has no transform consumers while dormant.
    // The final parent and local transforms must both apply on activation.
    object->SetActive(false);
    Check(!Render(viewport,view).DrawCalls,"Cannot put a mesh to sleep");
    parent->GetTransform()->SetLocalPosition({.25,0,0});
    transform->SetLocalScale({0,1,1});
    const auto dormant=Render(viewport,view);
    Check(!dormant.DrawCalls&&!dormant.SceneSnapshotRebuilds&&viewport.GetLastError().empty(),
          "Dormant movement rebuilt a valid slot or emitted a diagnostic");
    transform->SetLocalScale({1,1,1});
    transform->SetLocalPosition({.25,0,0});
    Check(!Render(viewport,view).DrawCalls,"Dormant movement made a mesh visible");
    object->SetActive(true);
    Check(Render(viewport,view).DrawCalls==1&&Pixel(viewport,.5f)==reference&&Pixel(viewport)[0]<5,
          "Dormant movement lost the final hierarchy on activation");
    // A dormant world transform can be finite in double but outside the
    // GPU's float range. Move the parent first to force the ancestor edit
    // ahead of the child's deactivation in the same journal.
    parent->GetTransform()->SetLocalPosition({});
    object->SetActive(false);
    transform->SetLocalPosition({1.e39,0,0});
    Check(object->SetLayer(0),"Cannot reset dormant layer");
    Check(!Render(viewport,view).DrawCalls&&viewport.GetLastError().empty(),
        "Hidden out-of-range mesh produced a draw or diagnostic");
    auto shifted=view;
    shifted.Camera.Position={192,0,3};
    Check(TryMakeLookAt(shifted.Camera.Position,{192,0,0},{0,1,0},shifted.Camera.View),
        "Cannot rebase the dormant mesh camera");
    Check(!Render(viewport,shifted).DrawCalls&&viewport.GetLastError().empty(),
        "Camera rebase narrowed a hidden out-of-range mesh");
    transform->SetLocalPosition({0,0,0});
    object->SetActive(true);
    Check(Render(viewport,view).DrawCalls==1&&Pixel(viewport)==reference,
        "Returning from an out-of-range transform lost the mesh");

    transform->SetLocalPosition({1.e39,0,0});
    for(unsigned retry=0;retry<2;++retry)
        Check(!viewport.Render(view)&&viewport.GetLastError().find("GPU coordinate range")!=std::string::npos,
              "Visible out-of-range transform was accepted or lost its error on retry");
    transform->SetLocalPosition({});
    Check(Render(viewport,view).DrawCalls==1&&Pixel(viewport)==reference&&viewport.GetLastError().empty(),
          "A failed conversion poisoned the next valid frame");

    transform->SetLocalScale({0,1,1});
    Check(!Render(viewport,view).DrawCalls,"Singular mesh still rendered");
    const auto diagnostic=viewport.GetLastError();
    Check(diagnostic.find("singular")!=std::string::npos,"Missing singular mesh diagnostic");
    object->SetActive(false);
    Check(!Render(viewport,view).DrawCalls&&viewport.GetLastError().empty(),
        "Hiding the singular mesh left its diagnostic active");
    object->SetActive(true);
    Check(!Render(viewport,view).DrawCalls&&viewport.GetLastError()==diagnostic,
        "Reactivation failed to restore the singular mesh diagnostic");
    transform->SetLocalScale({1,1,1});
    Check(Render(viewport,view).DrawCalls==1&&viewport.GetLastError().empty()&&Pixel(viewport)==reference,
        "Valid transform failed to restore the mesh and clear its diagnostic");
}
}
int main(int argc,char** argv){
    IGRuntime* runtime=nullptr;IRuntimeViewport* viewport=nullptr;IRuntimeViewport* second=nullptr;
    Provider provider;std::string error;
    try {
        Check(argc>=2,"Pass Runtime binary directory");runtime=Export(argv[1]);Check(runtime,"Cannot load Runtime");
        viewport=runtime->CreateOffscreenRenderer(128,128,&provider,error);
        if(!viewport){delete runtime;std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
        const std::string_view mode=argc>=3?argv[2]:"";
        if(mode=="--benchmark"||mode=="--benchmark-layer"||mode=="--benchmark-mixed-layer") {
            if(mode=="--benchmark-mixed-layer")CheckMixedLayerChanges(*runtime,*viewport,nullptr,48);
            else MeasureSnapshotEdits(*runtime,*viewport,mode=="--benchmark-layer");
            delete viewport;delete runtime;
            return 0;
        }
        auto* scene=runtime->CreateScene("Render snapshots");auto* parent=scene->CreateGameObject("Parent");
        auto* object=Object(*scene,parent);auto view=View(scene);
        auto stats=Render(*viewport,view);
        Check(stats.SceneSnapshotRebuilds==1&&stats.LightSnapshotRebuilds==1&&stats.DrawCalls==1&&Pixel(*viewport)[0]>100,
            "First snapshot did not render the source state");
        const auto meshLoads=provider.MeshLoads,materialLoads=provider.MaterialLoads;
        stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&provider.MeshLoads==meshLoads&&provider.MaterialLoads==materialLoads,
            "Idle rendering rebuilt source snapshots or reloaded shared resources");
        Check(stats.VisibleObjects==1&&stats.DrawCalls==1&&Pixel(*viewport)[0]>100,"Reusing prepared draws lost statistics or source pixels");
        CheckNonDrawingComponents(*runtime,*viewport,view);
        CheckMeshMembership(*viewport,view,*object);
        object->SetName("Renamed triangle");
        stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*viewport)[0]>100,
            "Author metadata invalidated render snapshots");
        auto clearOnly=view;clearOnly.DrawScene=false;clearOnly.ClearColor={0,0,1,1};
        stats=Render(*viewport,clearOnly);Check(stats.DrawCalls==0&&Pixel(*viewport)[2]>100,"Clear-only render reused stale prepared geometry");
        stats=Render(*viewport,view);Check(stats.DrawCalls==1&&Pixel(*viewport)[0]>100,"Clear-only frame damaged the retained scene preparation");
        auto* initialRenderer=object->GetComponent<IMeshRendererComponent>();
        Check(initialRenderer->SetMaterials({}),"Cannot select default material");
        Render(*viewport,view);stats=Render(*viewport,view);
        const auto white=Pixel(*viewport);
        Check(stats.DrawCalls==1&&white[0]>100&&white[1]>100&&white[2]>100,"Retained default-material draw borrowed a previous call's stack storage");
        Check(initialRenderer->SetMaterials({{Guid,11}}),"Cannot restore source material");Render(*viewport,view);

        // Camera movement and target extent change the frustum, not the scene.
        view.Camera.Position={3,0,3};Check(TryMakeLookAt(view.Camera.Position,{3,0,0},{0,1,0},view.Camera.View),"Cannot move snapshot camera");
        stats=Render(*viewport,view);Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==0,"Camera movement retained old visibility or rebuilt scene data");
        view.Camera.Position={6,0,3};Check(TryMakeLookAt(view.Camera.Position,{6,0,0},{0,1,0},view.Camera.View),"Cannot track moving mesh");
        parent->GetTransform()->SetLocalPosition({6,0,0});
        stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==1&&Pixel(*viewport)[0]>100,
              "Camera and mesh movement reused the previous frustum");
        parent->GetTransform()->SetLocalPosition({});
        view=View(scene);Render(*viewport,view);
        parent->GetTransform()->SetLocalPosition({.5f,0,0});
        parent->GetTransform()->SetLocalPosition({.75f,0,0});stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&
            provider.MeshLoads==meshLoads&&provider.MaterialLoads==materialLoads,
            "Transform-only edits rebuilt scene or light snapshots or reloaded resources");
        Check(stats.DrawCalls==1&&Pixel(*viewport,.75f)[0]>100&&Pixel(*viewport)[0]==0,
            "Descendant world transform or cached frustum bounds were stale");
        parent->GetTransform()->SetLocalPosition({5,0,0});stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==0,"Moving out of the same camera left a prepared draw visible");
        parent->GetTransform()->SetLocalPosition({.75f,0,0});stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==1,"Moving back into the same camera did not restore the prepared draw");
        Check(viewport->Resize(64,128,error),error);stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==0,"Resize did not recull cached world data at actual aspect");
        Check(viewport->Resize(128,128,error),error);parent->GetTransform()->SetLocalPosition({0,0,0});Render(*viewport,view);

        // An evaluated pose must update descendants without rebuilding scene membership.
        runtime->SetResourceProvider(&provider);
        auto* animator=scene->CreateGameObject("Animation source")->AddComponent<IAnimatorComponent>();
        animator->SetSkeleton({Guid,21});
        Check(animator->SetNodeBindings({{"/parent",parent->GetInstanceID()}}),"Cannot bind the mesh's parent to animation");
        Render(*viewport,view);
        Check(animator->PlayClip({Guid,22},1,1,false),animator->GetLastError());
        stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*viewport,.75f)[0]>100&&Pixel(*viewport)[0]==0,
            "Evaluated animation rebuilt the scene or left its mesh descendant stale");
        animator->StopClip();stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*viewport)[0]>100,
            "Stopping animation rebuilt the scene or left the evaluated pose in the snapshot");
        Check(animator->PlayClip({Guid,22},0,1,false),animator->GetLastError());
        Render(*viewport,view);
        // An animation burst can overrun the bounded transform history. A
        // missing pose record must not discard cached geometry membership.
        auto* animationSource=animator->GetGameObject();
        for(unsigned write=0;write<2200;++write) {
            Check(animator->SeekClip(float(write%2)),animator->GetLastError());
            animationSource->GetTransform()->SetLocalPosition({float(write%2),0,0});
        }
        stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&Pixel(*viewport,.75f)[0]>100&&Pixel(*viewport)[0]==0&&
            provider.MeshLoads==meshLoads&&provider.MaterialLoads==materialLoads,
            "Overflowing pose history rebuilt the scene or retained a stale rendered transform");
        animator->StopClip();Render(*viewport,view);

        auto* body=parent->AddComponent<IRigidbodyComponent>();
        Check(body&&body->SetEnabled(true)&&body->SetGravityFactor(0),"Cannot initialize the mesh parent's Rigidbody");
        Check(runtime->BeginExecution(error),error);Render(*viewport,view);
        Check(body->Teleport({.75f,0,0},{}),"Cannot teleport the mesh parent's Rigidbody");
        runtime->FixedUpdate(1.f/60.f);stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*viewport,.75f)[0]>100&&Pixel(*viewport)[0]==0,
            "Physics pose rebuilt the scene or left its mesh descendant stale");
        Check(runtime->EndExecution(error),error);stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*viewport)[0]>100,
            "Stopping physics rebuilt the scene or left its simulated pose in the snapshot");
        Check(parent->RemoveComponent<IRigidbodyComponent>(),"Cannot remove the mesh parent's Rigidbody");
        Render(*viewport,view);

        parent->GetTransform()->SetLocalScale({0,1,1});stats=Render(*viewport,view);Rebuilt(stats,"Singular parent transform");
        Check(stats.DrawCalls==0&&stats.SkippedObjects==1,"Newly singular descendant remained in the snapshot");
        parent->GetTransform()->SetLocalScale({1,1,1});stats=Render(*viewport,view);Rebuilt(stats,"Recovered parent transform");
        Check(stats.DrawCalls==1&&Pixel(*viewport)[0]>100,"Recovered descendant was missing from the snapshot");
        view.Camera.Projection.CullingMask=2;stats=Render(*viewport,view);Rebuilt(stats,"Camera layer mask");Check(stats.DrawCalls==0,"Camera mask retained excluded objects");
        view.Camera.Projection.CullingMask=1;Render(*viewport,view);
        Check(object->SetLayer(1),"Cannot move object layer");stats=Render(*viewport,view);Rebuilt(stats,"Object layer");Check(stats.DrawCalls==0,"Object layer setter did not invalidate visibility");
        object->SetLayer(0);parent->SetActive(false);stats=Render(*viewport,view);Rebuilt(stats,"Parent active state");Check(stats.DrawCalls==0,"Inactive parent's cached child still rendered");
        parent->SetActive(true);stats=Render(*viewport,view);Check(stats.DrawCalls==1,"Reactivated child did not return");

        // No ProcessPendingEvents/Update between these setters and Render: the
        // cache must invalidate synchronously, independently of Editor dispatch.
        auto* mesh=object->GetComponent<IMeshComponent>();auto* renderer=object->GetComponent<IMeshRendererComponent>();
        const auto meshLoadsBeforeSwap=provider.MeshLoads;
        mesh->SetMesh({Guid,2});
        SceneRaycastHit hit;
        Check(!viewport->Raycast(scene,{{0,0,3},{0,0,-1}},hit)&&
            viewport->Raycast(scene,{{.7f,0,3},{0,0,-1}},hit)&&hit.ObjectID==object->GetInstanceID(),
            "Picking retained the old geometry before the next render");
        stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&provider.MeshLoads==meshLoadsBeforeSwap+1&&
            Pixel(*viewport)[0]==0&&Pixel(*viewport,.7f)[0]>100&&std::abs(mesh->GetLocalBounds().Center.X-.7f)<.001f,
            "Mesh binding rebuilt snapshots or retained stale geometry/bounds");
        Check(renderer->SetMaterials({{Guid,12}}),"Cannot replace the render material list");
        for(unsigned index=0;index<2200;++index) {
            mesh->SetMesh({Guid,1+index%2});
            object->GetTransform()->SetLocalPosition({0,0,float(index%2)});
        }
        object->GetTransform()->SetLocalPosition({0,0,0});
        mesh->SetMesh({});stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==0&&Pixel(*viewport,.7f)[0]==0,
            "Dense mesh changes must retain draw membership and clear the old geometry");
        mesh->SetMesh({Guid,2});stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&provider.MeshLoads==meshLoadsBeforeSwap+1&&Pixel(*viewport,.7f)[2]>100,
            "Restoring a mesh lost its existing upload or a material change evicted from the journal");
        mesh->SetMesh({Guid,1});renderer->SetMaterial(0,{Guid,11});stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*viewport)[0]>100&&Pixel(*viewport)[2]==0,
            "Combined mesh and material edits rebuilt the snapshot or retained stale draw data");
        renderer->SetMaterial(0,{Guid,12});stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds&&Pixel(*viewport)[2]>100&&Pixel(*viewport)[0]==0,
            "A material-only edit rebuilt the snapshot or retained stale draw data");
        provider.Green=true;++provider.Revision;stats=Render(*viewport,view);Rebuilt(stats,"Provider material revision");
        Check(Pixel(*viewport)[1]>100&&Pixel(*viewport)[2]==0,"Provider revision retained released/cached material pointers");
        provider.MeshOffset=.6f;++provider.Revision;stats=Render(*viewport,view);Rebuilt(stats,"Provider geometry revision");
        Check(Pixel(*viewport)[1]==0&&Pixel(*viewport,.6f)[1]>100,"Provider revision retained old geometry or derived bounds");
        provider.MeshOffset=0;++provider.Revision;Render(*viewport,view);
        object->SetActive(false);stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==0&&Pixel(*viewport)[1]==0,
            "Deactivating a mesh leaf retained its pixels or rebuilt the scene");
        object->SetActive(true);stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.DrawCalls==1&&Pixel(*viewport)[1]>100,
            "Activating a mesh leaf lost the draw or rebuilt the scene");
        renderer->SetVisible(false);stats=Render(*viewport,view);Rebuilt(stats,"Renderer visibility");Check(stats.DrawCalls==0,"Hidden renderer remained in snapshot");
        renderer->SetVisible(true);Render(*viewport,view);

        renderer->SetMaterial(0,{Guid,13});stats=Render(*viewport,view);Check(Pixel(*viewport)[0]==0,"Lit snapshot invented illumination");
        auto* sunParent=scene->CreateGameObject("Sun parent");
        auto* sunObject=scene->CreateGameObject("Sun",sunParent);sunObject->GetTransform()->SetLocalRotation({0,1,0,0});
        auto* sun=sunObject->AddComponent<ILightComponent>();
        stats=Render(*viewport,view);Check(stats.LightSnapshotRebuilds==1&&Pixel(*viewport)[0]>50,"New directional light was absent from cached lighting");
        Check(sun->SetColor({0,0,1,1}),"Cannot change snapshot light");stats=Render(*viewport,view);
        Check(stats.LightSnapshotRebuilds==1&&Pixel(*viewport)[2]>50&&Pixel(*viewport)[0]==0,"Light setter did not update the next render");
        sunParent->GetTransform()->SetLocalRotation({0,1,0,0});stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.LightSnapshotRebuilds==1&&Pixel(*viewport)[2]==0,
            "Transforming a light's ancestor left stale lighting or rebuilt unrelated mesh data");
        sunParent->GetTransform()->SetLocalRotation({});stats=Render(*viewport,view);
        Check(stats.LightSnapshotRebuilds==1&&Pixel(*viewport)[2]>50,"Restoring light ancestry did not restore its direction");
        sunParent->GetTransform()->SetLocalRotation({0,1,0,0});
        for(unsigned write=0;write<2200;++write)parent->GetTransform()->SetLocalPosition({(write%2)?.25f:0.f,0,0});
        parent->GetTransform()->SetLocalPosition({0,0,0});
        stats=Render(*viewport,view);
        Check(!stats.SceneSnapshotRebuilds&&stats.LightSnapshotRebuilds==1&&Pixel(*viewport)[2]==0,
            "Overflowing transform history lost an existing light's ancestor change");
        sunParent->GetTransform()->SetLocalRotation({});
        sunObject->SetActive(false);stats=Render(*viewport,view);Check(Pixel(*viewport)[2]==0,"Inactive light retained cached radiance");
        EnvironmentLightingSettings environment;environment.Mode=AmbientLightMode::Color;environment.AmbientColor={.1f,.2f,.3f};
        Check(scene->SetEnvironmentLighting(environment),"Cannot set snapshot environment");stats=Render(*viewport,view);
        Check(Pixel(*viewport)[2]>Pixel(*viewport)[1]&&Pixel(*viewport)[1]>20,"Environment setter did not affect cached objects");
        stats=Render(*viewport,view);Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds,"Idle lighting rebuilt its snapshots");

        // A separate viewport owns its own snapshots/resources; rendering it
        // must not invalidate this viewport or borrow another device's buffers.
        second=runtime->CreateOffscreenRenderer(128,128,&provider,error);Check(second,error);
        stats=Render(*second,view);Check(stats.SceneSnapshotRebuilds==1&&stats.LightSnapshotRebuilds==1,"New viewport inherited another viewport's snapshot flags");
        stats=Render(*viewport,view);Check(!stats.SceneSnapshotRebuilds&&!stats.LightSnapshotRebuilds,"Second viewport invalidated the first viewport");
        parent->GetTransform()->SetLocalPosition({.65f,0,0});
        stats=Render(*second,view);Check(!stats.SceneSnapshotRebuilds&&Pixel(*second,.65f)[2]>20,"First reader lost incremental transforms");
        stats=Render(*viewport,view);Check(!stats.SceneSnapshotRebuilds&&Pixel(*viewport,.65f)[2]>20,"One viewport consumed another viewport's transform changes");
        Check(parent->GetTransform()->SetLocalTRS({-.5,0,0},{0,0,2,0},{2,.75f,1}),"Cannot submit parent TRS");
        for(auto* reader:{viewport,second}) {
            const auto edited=Render(*reader,view);
            Check(!edited.SceneSnapshotRebuilds&&!edited.LightSnapshotRebuilds&&
                  Pixel(*reader,-.65f)[2]>20&&Pixel(*reader,.65f)[2]==0,
                  "Viewport lost the combined parent transform or retained the old pose");
        }
        Check(parent->GetTransform()->SetLocalTRS({.65f,0,0},{},{1,1,1}),"Cannot restore parent TRS");
        parent->SetActive(false);
        Check(Render(*second,view).DrawCalls==0&&Render(*viewport,view).DrawCalls==0,
            "Shared transform slots survived a structural invalidation");
        parent->SetActive(true);
        Check(Render(*viewport,view).DrawCalls==1&&Render(*second,view).DrawCalls==1,
            "Viewport failed to rebind its transform slots");
        parent->GetTransform()->SetLocalPosition({.35f,0,0});
        Check(!Render(*viewport,view).SceneSnapshotRebuilds&&Pixel(*viewport,.35f)[2]>20&&
            !Render(*second,view).SceneSnapshotRebuilds&&Pixel(*second,.35f)[2]>20,
            "Incremental transforms failed after two viewports rebound their slots");
        parent->GetTransform()->SetLocalPosition({0,0,0});
        CheckMeshPreviews(*viewport,*second,*object,view);
        CheckMeshInsertion(*runtime,*viewport,*second);
        CheckVegetationRebuilds(*runtime,*viewport,*second,provider);
        CheckSkinCommandBatches(*runtime,*viewport,*second);
        CheckLayerChanges(*runtime,*viewport,*second);
        CheckMixedLayerChanges(*runtime,*viewport,second,4);
        CheckAnimatorLayers(*runtime,*viewport,*second);
        CheckMixedParentLayers(*runtime,*viewport,*second);
        Render(*viewport,view);
        delete second;second=nullptr;

        renderer->SetMaterial(0,{Guid,12});Check(scene->AddChild(object,false),"Cannot reparent snapshot object");
        parent->GetTransform()->SetLocalPosition({5,0,0});stats=Render(*viewport,view);Rebuilt(stats,"Reparent");
        Check(stats.DrawCalls==1&&Pixel(*viewport)[1]>100,"Reparent retained old ancestor transform");
        auto* other=runtime->CreateScene("Second scene");auto otherView=View(other);
        Check(!other->AddChild(object,false),"Direct cross-scene attach violated the hierarchy contract");
        Check(object->SetParent(nullptr,false)&&other->AddChild(object,false),"Cannot move a detached runtime object to another scene");
        stats=Render(*viewport,view);Rebuilt(stats,"Detach from previous scene");Check(stats.DrawCalls==0,"Old scene snapshot retained a detached object");
        stats=Render(*viewport,otherView);Rebuilt(stats,"Switch scenes");Check(stats.DrawCalls==1&&Pixel(*viewport)[1]>100,"New scene did not render attached object");
        stats=Render(*viewport,view);Rebuilt(stats,"Return to previous scene");Check(stats.DrawCalls==0,"Returning to a scene reused another scene's objects");
        Check(object->SetParent(nullptr,false)&&scene->AddChild(object,false),"Cannot restore runtime object");
        Render(*viewport,view);Check(scene->DestroyGameObject(object),"Cannot delete cached object");object=nullptr;
        stats=Render(*viewport,view);Rebuilt(stats,"Destroy");Check(stats.DrawCalls==0,"Destroyed object's cached data was dereferenced or drawn");
        object=Object(*scene);stats=Render(*viewport,view);Rebuilt(stats,"Create");Check(stats.DrawCalls==1&&Pixel(*viewport)[0]>100,"Newly created object was omitted");
        Check(object->RemoveComponent<IMeshRendererComponent>(),"Cannot remove cached renderer");stats=Render(*viewport,view);Rebuilt(stats,"Remove renderer");
        Check(stats.DrawCalls==0,"Removed renderer still produced cached draws");
        object->AddComponent<IMeshRendererComponent>();Render(*viewport,view);
        Check(object->RemoveComponent<IMeshComponent>(),"Cannot remove cached mesh");stats=Render(*viewport,view);Rebuilt(stats,"Remove mesh");Check(stats.DrawCalls==0,"Removed mesh still produced cached draws");

        CheckMovingMeshGroup(*runtime,*viewport);
        CheckDormantMesh(*runtime,*viewport);
        delete viewport;viewport=nullptr;delete runtime;runtime=nullptr;
        std::cout<<"PASS render snapshots: idle/camera/resize reuse, animation and physics poses, synchronous setters, hierarchy/layer/visibility, resource revisions, lights/environment, mesh preview and viewport isolation, scene transfers and component removal\n";return 0;
    }catch(const std::exception& failure){std::cerr<<"FAIL "<<failure.what()<<'\n';delete second;delete viewport;delete runtime;return 1;}
}
