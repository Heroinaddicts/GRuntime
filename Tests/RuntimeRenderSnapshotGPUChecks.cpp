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
class Provider final:public IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;
    unsigned MeshLoads=0,MaterialLoads=0;
    bool Green=false;
    float MeshOffset=0;
    std::uint64_t GetRevision() const override{return Revision;}
    bool LoadMesh(const ResourceReference& reference,MeshRenderData& data,std::string&) override {
        ++MeshLoads;
        data=TriangleMesh(MeshOffset+(reference.LocalID==2?.7f:0));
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

    // A dormant world transform can be finite in double but outside the
    // GPU's float range. Neither extraction nor a camera rebase may narrow it.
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
        if(argc>=3&&(std::string_view(argv[2])=="--benchmark"||std::string_view(argv[2])=="--benchmark-layer")) {
            MeasureSnapshotEdits(*runtime,*viewport,std::string_view(argv[2])=="--benchmark-layer");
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
        CheckLayerChanges(*runtime,*viewport,*second);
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

        CheckDormantMesh(*runtime,*viewport);
        delete viewport;viewport=nullptr;delete runtime;runtime=nullptr;
        std::cout<<"PASS render snapshots: idle/camera/resize reuse, animation and physics poses, synchronous setters, hierarchy/layer/visibility, resource revisions, lights/environment, mesh preview and viewport isolation, scene transfers and component removal\n";return 0;
    }catch(const std::exception& failure){std::cerr<<"FAIL "<<failure.what()<<'\n';delete second;delete viewport;delete runtime;return 1;}
}
