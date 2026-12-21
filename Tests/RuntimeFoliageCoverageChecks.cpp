#include <string_view>
#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "RuntimeVegetationEffectsApi.h"
#include "TranslatedRenderChecks.h"
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

using namespace GRuntime;
namespace {
constexpr char Guid[] = "cda3c1e042414c409fb5b5947ebec89d";
const ResourceReference Quad{Guid, 1}, SideCard{Guid, 2}, TopCard{Guid, 3}, WrongSide{Guid, 4};
const ResourceReference Fan{Guid,5};
const ResourceReference Wall{Guid, 10}, Leaves{Guid, 11}, Side{Guid, 12}, Top{Guid, 13}, Wrong{Guid, 14};
const ResourceReference LitLeaf{Guid,15};
const ResourceReference Cell{"cda3c1e042414c409fb5b5947ebec811",1};
const ResourceReference Prototype{"cda3c1e042414c409fb5b5947ebec812",1};
const WorldPoint Origin{100000.0005, -100000.0005, 100000.0005};
void Check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
template<class T> void Append(std::vector<std::uint8_t>& bytes, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    bytes.insert(bytes.end(), p, p + sizeof(v));
}
struct Provider final : IRuntimeResourceProvider {
    std::uint64_t Revision = 1;
    std::uint64_t CellRevision=1,PrototypeRevision=1;
    unsigned CellLoads=0;
    bool Clip = true;
    float Cutoff = .5f;
    float TintAlpha = 1;
    float VertexAlpha = 1;
    bool Flip = false;
    std::uint64_t GetRevision() const override { return Revision; }
    std::uint64_t GetResourceRevision(const ResourceReference& ref) const override {
        return ref==Cell?CellRevision:ref==Prototype?PrototypeRevision:Revision;
    }
    bool LoadVegetationCell(const ResourceReference& ref,TerrainVegetationData& data,std::string& error) override {
        if(ref!=Cell){error="Unexpected external vegetation cell";return false;}
        ++CellLoads;
        data={};
        data.Prototype=Prototype;
        data.Source={Guid,30};
        TerrainVegetationPart part;
        part.Mesh=SideCard;
        part.Materials={PrototypeRevision==1?Wall:Side};
        data.Parts={part};
        data.Instances={{80+CellRevision,Mat4{}}};
        return true;
    }
    bool LoadMesh(const ResourceReference& ref, MeshRenderData& mesh, std::string&) override {
        mesh = {};
        mesh.VertexStride = 48;
        mesh.VertexCount = 4;
        mesh.ColorOffset = 24;
        mesh.UVOffset = 40;
        if(ref==Fan) {
            // Eight baked faces, with slightly noisy normals like the source
            // atlas. Green and red are adjacent. All other views are blue.
            mesh.VertexCount=32;
            for(unsigned face=0;face<8;++face) {
                const float a=face*.7853981634f;
                const float n=a+(face%2?.08f:-.08f);
                for(unsigned i=0;i<4;++i) {
                    const float x=i==0||i==3?-1.f:1.f;
                    Append(mesh.Bytes,Vector3{x*std::cos(a),i<2?-1.f:1.f,x*std::sin(a)});
                    Append(mesh.Bytes,Vector3{std::sin(n),.02f,-std::cos(n)});
                    Append(mesh.Bytes,Vector4{1,1,1,1});
                    Append(mesh.Bytes,Vector2{});
                }
            }
            mesh.IndexOffset=mesh.Bytes.size();
            for(unsigned face=0;face<8;++face) {
                for(auto i:{0u,2u,1u,0u,3u,2u})Append(mesh.Bytes,face*4+i);
                mesh.Sections.push_back({face*6,6,std::min(face,2u)});
            }
            mesh.IndexCount=48;
            mesh.LocalBounds={{},{1,1,1}};
            return true;
        }
        const bool top = ref == TopCard;
        for (int i = 0; i < 4; ++i) {
            const float x = (i == 0 || i == 3) ? -1.f : 1.f;
            const float y = i < 2 ? -1.f : 1.f;
            Append(mesh.Bytes, top ? Vector3{x, 0, y} : Vector3{x, y, 0});
            Append(mesh.Bytes, top ? Vector3{0, 1, 0} : ref == WrongSide ? Vector3{1, 0, 0} : Vector3{0, 0, -1});
            Append(mesh.Bytes, Vector4{1, 1, 1, ref == Quad ? VertexAlpha : 1.f});
            Append(mesh.Bytes, Vector2{.5f * x + .5f, .5f * y + .5f});
        }
        mesh.IndexOffset = mesh.Bytes.size();
        for (std::uint32_t i : {0u, 2u, 1u, 0u, 3u, 2u}) Append(mesh.Bytes, i);
        mesh.IndexCount = 6;
        mesh.Sections = {{0, 6, 0}};
        mesh.LocalBounds = {{}, top ? Vector3{1, 0, 1} : Vector3{1, 1, 0}};
        return true;
    }
    bool LoadMaterial(const ResourceReference& ref, MaterialRenderData& material, std::string&) override {
        material = {};
        material.ShadingModel = MaterialShadingModel::Lit;
        material.SpecularHighlights = material.EnvironmentReflections = false;
        material.DoubleSided = true;
        material.BaseColor = {0, 0, 0, 1};
        if (ref == Wall) {
            material.EmissionColor = {1, 0, 0, 1};
            material.SortingPriority = 5; // Draw behind the leaf after it wrote depth.
        } else if(ref==LitLeaf) {
            material.BaseColor={.5f,.5f,.5f,1};
            material.AlphaClip=true;
        } else if (ref == Leaves) {
            material.EmissionColor = {0, 1, 0, 1};
            material.AlphaClip = Clip;
            material.AlphaCutoff = Cutoff;
            material.BaseColor.A = TintAlpha;
            material.BaseColorTexture = {Guid, 20};
            if (Flip) material.BaseColorTextureST = {-1, 1, 1, 0};
        } else {
            material.Billboard = true;
            material.EmissionColor = ref == Side ? Color{0, 1, 0, 1} :
                                     ref == Top ? Color{1, 0, 0, 1} : Color{0, 0, 1, 1};
        }
        return true;
    }
    bool LoadTexture(const ResourceReference&, TextureRenderData& texture, std::string&) override {
        texture = {};
        texture.Width = 4;
        texture.Height = 1;
        texture.SRGB = false;
        texture.Sampler.MinFilter = texture.Sampler.MagFilter = TextureFilter::Nearest;
        texture.Pixels = {255, 255, 255, 0, 255, 255, 255, 127, 255, 255, 255, 128, 255, 255, 255, 255};
        return true;
    }
};
IGameObject* MakeObject(IScene& scene, ResourceReference mesh, ResourceReference material, double z) {
    auto* node = scene.CreateGameObject("Mesh");
    node->GetTransform()->SetLocalPosition((Origin - WorldPoint{}) + Vector3d{0, 0, z});
    node->AddComponent<IMeshComponent>()->SetMesh(mesh);
    Check(node->AddComponent<IMeshRendererComponent>()->SetMaterials({material}), "Material");
    return node;
}
TerrainVegetationPart Part(ResourceReference mesh, ResourceReference material, float z = 0) {
    TerrainVegetationPart part;
    part.Mesh = mesh;
    part.Materials = {material};
    part.LocalTransform(2, 3) = z;
    return part;
}
IGameObject* MakeGroup(IScene& scene, std::vector<TerrainVegetationPart> parts) {
    auto* node = scene.CreateGameObject("Vegetation");
    node->GetTransform()->SetLocalPosition(Origin - WorldPoint{});
    TerrainVegetationData data;
    data.Source = {Guid, 30};
    data.Parts = std::move(parts);
    data.Instances = {{83, Mat4{}}};
    // A second plant at the right edge exercises the multi-instance draw.
    Mat4 right;
    right(0, 3) = 2.25f;
    data.Instances.push_back({84, right});
    std::string error;
    if (!node->AddComponent<ITerrainVegetationComponent>()->SetData(data, error)) throw std::runtime_error(error);
    return node;
}
std::vector<std::uint8_t> Render(IRuntimeViewport& viewport, IScene* scene, Vector3d eye, const std::string& label) {
    RenderView view;
    view.Scene = scene;
    view.DrawGrid = false;
    view.ClearColor = {0, 0, 0, 1};
    view.Camera.Position = Origin + eye;
    view.Camera.Projection.Projection = CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight = 4;
    Check(TryMakeLookAt(view.Camera.Position, Origin, {0, 1, 0}, view.Camera.View), "Probe view");
    if (!viewport.Render(view)) throw std::runtime_error(viewport.GetLastError());
    std::vector<std::uint8_t> pixels;
    std::string error;
    if (!viewport.ReadPixels(pixels, error)) throw std::runtime_error(error);
    Check(pixels.size() == 128 * 128 * 4, "Missing readback");
    Test::CapturePrecisionFrame(label, pixels);
    return pixels;
}
void CheckAlpha(IGRuntime& runtime, IRuntimeViewport& viewport, Provider& provider, bool instanced) {
    auto* scene = runtime.CreateScene("Lit alpha coverage");
    auto* wall = MakeObject(*scene, SideCard, Wall, .25);
    auto* leaf = instanced ? MakeGroup(*scene, {Part(Quad, Leaves)}) : MakeObject(*scene, Quad, Leaves, 0);
    auto verify = [&](const char* name, unsigned expected) {
        ++provider.Revision;
        const std::string label = std::string(instanced ? "instanced-" : "single-") + name;
        auto pixels = Render(viewport, scene, {0, 0, -5}, label);
        Check(viewport.GetStatistics().InstancedDrawCalls == (instanced ? 1u : 0u), "Missing draw " + label);
        for (int i = 0; i < 4; ++i) {
            const bool solid = expected & (1u << i);
            const int x = 40 + i * 16;
            const auto* rgb = pixels.data() + (64 * 128 + x) * 4;
            Check(rgb[solid ? 1 : 0] > 180 && rgb[solid ? 0 : 1] < 10,
                  label + " wrong coverage/depth at " + std::to_string(x));
            SceneRaycastHit hit;
            const WorldRay ray{Origin + Vector3d{(x + .5 - 64) / 32, -.5 / 32, -5}, {0, 0, 1}};
            Check(viewport.Raycast(scene, ray, hit) && hit.ObjectID == (solid ? leaf : wall)->GetInstanceID() &&
                  hit.InstanceID == (solid && instanced ? 83u : 0u), label + " wrong pick at " + std::to_string(x));
        }
    };
    provider.Clip = true;
    provider.Flip = false;
    provider.TintAlpha = provider.VertexAlpha = 1;
    provider.Cutoff = .5f;
    verify("threshold", 0b1100);
    provider.Flip = true;
    verify("mirrored", 0b0011);
    provider.Flip = false;
    provider.TintAlpha = provider.VertexAlpha = .5f;
    provider.Cutoff = .25f;
    verify("equal", 0b1000);
    provider.Clip = false;
    verify("opaque", 0b1111);
    Check(runtime.DestroyScene(scene), "Destroy coverage scene");
}
void CheckStream(IGRuntime& runtime,IRuntimeViewport& viewport,Provider& provider) {
    auto* scene=runtime.CreateScene("Camera-local vegetation residency");
    auto* group=scene->CreateGameObject("Cell");
    group->GetTransform()->SetLocalPosition(Origin-WorldPoint{});
    TerrainVegetationData binding;
    binding.Cell=Cell;
    binding.BoundsMin={-1,-1,0};binding.BoundsMax={1,1,0};binding.StreamDistance=5;
    std::string error;
    auto* vegetation=group->AddComponent<ITerrainVegetationComponent>();
    Check(vegetation->SetData(binding,error),error);
    auto* actor=MakeObject(*scene,SideCard,Wall,1);
    actor->GetTransform()->SetLocalPosition(Origin-WorldPoint{}+Vector3d{5,0,1});
    const auto capture=[&](double z,unsigned loads,bool visible) {
        const auto image=Render(viewport,scene,{0,0,-z},"stream-"+std::to_string(loads));
        Check(provider.CellLoads==loads&&viewport.GetStatistics().VisibleVegetationInstances==unsigned(visible),
              "Unexpected vegetation residency or reload count");
        const auto* pixel=image.data()+4*(64*128+64);
        Check((pixel[provider.PrototypeRevision==1?0:1]>180)==visible,"Streamed color is stale");
        WorldBounds bounds;
        Check(viewport.GetWorldBounds(scene,group->GetInstanceID(),bounds)==visible,"Stale cell bounds");
        SceneRaycastHit hit;
        Check(viewport.Raycast(scene,{Origin+Vector3d{0,0,-z},{0,0,1}},hit)==visible&&
              (!visible||(hit.ObjectID==group->GetInstanceID()&&hit.InstanceID==80+provider.CellRevision)),
              "Stale cell picking");
    };
    capture(5.0005,0,false);
    capture(5,1,true);
    actor->GetTransform()->SetLocalPosition(Origin-WorldPoint{}+Vector3d{6,0,1});
    capture(5,1,true);
    Check(!viewport.GetStatistics().SceneSnapshotRebuilds,"Unrelated actor motion rebuilt streamed vegetation");
    Check(actor->GetComponent<IMeshRendererComponent>()->SetMaterial(0,Side),"Change actor material");
    capture(5,1,true);
    Check(!viewport.GetStatistics().SceneSnapshotRebuilds,"Unrelated material rebuilt streamed vegetation");
    ++provider.PrototypeRevision;
    capture(5,2,true);
    ++provider.CellRevision;
    capture(5,3,true);
    group->GetTransform()->SetLocalPosition(Origin-WorldPoint{}+Vector3d{0,0,.0005});
    capture(5,3,false);
    group->GetTransform()->SetLocalPosition(Origin-WorldPoint{});
    capture(5,4,true);
    capture(5.0005,4,false);
    Check(vegetation->GetData().Instances.empty()&&vegetation->GetData().Parts.empty(),"Leaked residency into binding");
    std::cout<<"Stream 100km boundary +/-0.5mm, 4 loads, unrelated motion and material rebuilds=0\n";
    Check(runtime.DestroyScene(scene),"Destroy streamed group");
}
void SetSampling(IGRuntime& runtime,AntiAliasingMode mode) {
    auto project=runtime.GetProjectSettings();
    project.AntiAliasing=mode;
    std::string error;
    Check(runtime.SetProjectSettings(project,error),error);
}
void CheckResolve(IGRuntime& runtime,IRuntimeViewport& viewport,IScene* scene,IVegetationEffectsView& effects,bool uhd) {
    RenderView view;
    view.Scene=scene;
    view.DrawGrid=false;
    view.ClearColor={0,0,0,1};
    view.Camera.Position=Origin+Vector3d{0,0,-13};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=4;
    Check(TryMakeLookAt(view.Camera.Position,Origin,{0,1,0},view.Camera.View),"Resolve view");
    std::vector<std::uint8_t> pixels;
    std::string error;
    auto render=[&](unsigned width=128,unsigned height=128) {
        if(!viewport.Render(view))throw std::runtime_error(viewport.GetLastError());
        RenderedCamera camera;
        Check(viewport.GetRenderedCamera(camera)&&camera.Width==width&&camera.Height==height&&
              camera.Camera.Projection.OrthographicHeight==view.Camera.Projection.OrthographicHeight,
              "Scene sampling resolution leaked into the host projection");
        Check(viewport.ReadPixels(pixels,error),error);
        Check(pixels.size()==4ull*width*height,"Unexpected scene readback extent");
        return viewport.GetStatistics().DrawCalls;
    };
    auto color=[&](unsigned x,unsigned y=64){return pixels.data()+4*(128*y+x);};
    auto settings=effects.GetVegetationEffects();
    SetSampling(runtime,AntiAliasingMode::Off);
    settings.DistanceAAStrength=0;
    Check(effects.SetVegetationEffects(settings),"Disable foliage AA");
    const auto native=render();
    Check(!color(56)[1]&&color(72)[1]==255,"Disabled AA affected native coverage");
    settings.DistanceAAStrength=.5f;
    Check(effects.SetVegetationEffects(settings),"Enable foliage AA");
    Check(render()==native&&!color(56)[1]&&color(72)[1]==255,"Leaf filtering enabled scene SSAA");
    for(auto mode:{AntiAliasingMode::SSAA2x,AntiAliasingMode::SSAA4x}) {
        SetSampling(runtime,mode);
        settings.DistanceAAStrength=0;
        Check(effects.SetVegetationEffects(settings),"Disable foliage filter");
        Check(render()==native+1&&!color(56)[1]&&color(72)[1]==255,"Leaf filtering disabled scene SSAA");
        settings.DistanceAAStrength=.5f;
        Check(effects.SetVegetationEffects(settings),"Enable foliage filter");
        Check(render()==native+1&&color(56)[1]>=127&&color(56)[1]<=128&&
              color(72)[1]>=127&&color(72)[1]<=128,"Missing filtered foliage coverage");
    }
    view.Camera.Projection.OrthographicHeight=100;
    Check(render()==native+1,"A few distant pixels disabled scene SSAA");
    view.Camera.Projection.OrthographicHeight=4;
    // Depth-tested editor geometry behind the card must survive a hole and
    // disappear behind every pixel with coverage, including half-covered ones.
    DebugDrawList debug;
    UIDebugDrawList ui;
    ui.Triangles.push_back({{6,6},{6,22},{22,6},{0,0,1,1}});
    view.DebugDraw=&debug;
    view.UIScreenDebugDraw=&ui;
    for(auto mode:{AntiAliasingMode::SSAA2x,AntiAliasingMode::SSAA4x})for(double z:{.25,-.25}) {
        SetSampling(runtime,mode);
        debug.Triangles={{Origin+Vector3d{-2,-2,z},Origin+Vector3d{0,2,z},Origin+Vector3d{2,-2,z},{1,0,0,1},true}};
        render();
        Check(color(40)[0]>180&&(color(56)[0]>180)==(z<0)&&(color(87)[0]>180)==(z<0),
              "Wrong reverse-Z depth for editor overlays");
        Check(color(8,8)[2]>180&&!color(16,16)[2],"UI coordinates changed with sampling");
    }
    view.DebugDraw=nullptr;
    view.UIScreenDebugDraw=nullptr;
    view.CaptureLinearColor=true;
    render();
    Check(viewport.ReadLinearColorHalf(pixels,error)&&pixels.size()==128*128*8,"Resized linear capture");
    const auto linearGreen=[&](unsigned x) {
        const auto offset=(128*64+x)*8+2;
        return pixels[offset]|(pixels[offset+1]<<8);
    };
    Check(linearGreen(56)==0&&linearGreen(72)==0x3c00,"Linear capture used supersampled alpha coverage");
    view.CaptureLinearColor=false;
    Check(render()==native+1&&!viewport.ReadLinearColorHalf(pixels,error)&&pixels.empty(),"Stale capture after SSAA resumed");
    std::cout<<"Native, sparse, fractional AA, reverse-Z, UI and linear color passed\n";
    if(!uhd)return;
    // The 192 MiB budget permits 2x2 at QHD, 2x1 at UHD. Width above
    // 4096 exceeds the per-axis cap and must fall back to native.
    for(unsigned width:{2560u,3840u,4097u}) {
        const unsigned height=width==2560?1440:2160;
        Check(viewport.Resize(width,height,error),error);
        const auto draws=render(width,height);
        const auto middle=width*(height/2)+width/2;
        const auto left=pixels[4*(middle-99)+1],right=pixels[4*(middle+99)+1];
        Check(width>4096?(draws==native&&!left&&right==255):
              (draws==native+1&&left>=127&&left<=128&&right>=127&&right<=128),"Wrong SSAA budget fallback");
        std::cout<<"AA "<<width<<'x'<<height<<" green="<<int(left)<<'/'<<int(right)<<" draws="<<draws<<"\n";
    }
    Check(viewport.Resize(128,128,error),error);
}
void CheckEffects(IGRuntime& runtime,IRuntimeViewport& viewport,Provider& provider,bool uhd) {
    auto* effects=dynamic_cast<IVegetationEffectsView*>(&viewport);
    Check(effects,"Missing vegetation effects API");
    const auto original=effects->GetVegetationEffects();
    Check(original.WindStrength==0&&original.LeafTransmission==0&&original.DistanceAAStrength==0&&
          original.SeasonTint.G==1&&original.SmoothBillboards&&original.LODTransitionWidth==4,"Unexpected defaults");
    auto settings=original;
    settings.UseFixedTime=true;
    settings.FixedTimeSeconds=std::numeric_limits<double>::quiet_NaN();
    Check(!effects->SetVegetationEffects(settings)&&!effects->GetVegetationEffects().UseFixedTime,"Invalid time accepted");
    settings.FixedTimeSeconds=0;
    settings.WindDirection={};
    Check(!effects->SetVegetationEffects(settings),"Invalid wind direction accepted");
    settings.WindDirection={1,0};
    auto apply=[&]{Check(effects->SetVegetationEffects(settings),"Valid settings rejected");};

    auto* scene=runtime.CreateScene("Vegetation leaf lighting");
    MakeGroup(*scene,{Part(Quad,LitLeaf)});
    auto* lightNode=scene->CreateGameObject("Sun");
    auto* sun=lightNode->AddComponent<ILightComponent>();
    Check(sun&&sun->SetIntensity(.5f),"Cannot configure sun");
    auto center=[&](const char* label) {
        apply();
        auto image=Render(viewport,scene,{0,0,-5},label);
        const auto* p=image.data()+4*(64*128+64);
        return std::array<int,3>{p[0],p[1],p[2]};
    };
    const auto summer=center("summer");
    settings.SeasonTint={1,.5f,.25f,0};
    const auto autumn=center("autumn");
    Check(summer[0]>30&&autumn[0]==summer[0]&&std::abs(2*autumn[1]-summer[1])<=2&&
        std::abs(4*autumn[2]-summer[2])<=3,"Season tint did not scale linear leaf RGB");
    Check(lightNode->GetTransform()->SetLocalRotation({0,1,0,0}),"Cannot rotate backlight");
    const auto dark=center("no-transmission");
    settings.LeafTransmission=.5f;
    const auto half=center("half-transmission");
    settings.LeafTransmission=1;
    const auto full=center("full-transmission");
    Check(dark[0]==0&&half[0]>15&&std::abs(2*half[0]-full[0])<=2&&full[0]>full[1]&&full[1]>full[2],
        "Leaf backlight did not respond to strength or tint");
    std::cout<<"Season RGB "<<summer[0]<<','<<summer[1]<<','<<summer[2]<<" -> "<<autumn[0]<<','<<autumn[1]<<','
             <<autumn[2]<<", backlight red "<<dark[0]<<'/'<<half[0]<<'/'<<full[0]<<"\n";
    Check(runtime.DestroyScene(scene),"Destroy leaf lighting scene");

    scene=runtime.CreateScene("Vegetation alpha coverage AA");
    provider.Clip=true;provider.Cutoff=.5f;provider.TintAlpha=provider.VertexAlpha=1;provider.Flip=false;
    ++provider.Revision;
    auto* leafGroup=MakeGroup(*scene,{Part(Quad,Leaves)})->GetComponent<ITerrainVegetationComponent>();
    const auto sparse=leafGroup->GetData();
    auto dense=sparse;
    dense.Instances.clear();
    for(unsigned i=0;i<256;++i) {
        Mat4 pose;
        pose(0,0)=pose(1,1)=.125f;
        pose(0,3)=float(i%16)*.25f-1.875f;
        pose(1,3)=float(i/16)*.25f-1.875f;
        dense.Instances.push_back({1+i,pose});
    }
    std::string error;
    Check(leafGroup->SetData(dense,error),error);
    const auto native=Render(viewport,scene,{0,0,-100},"dense-default");
    Check(viewport.GetStatistics().VisibleVegetationInstances==256&&viewport.GetStatistics().DrawCalls==1,
          "Dense distant foliage triggered a full-screen resolve by default");
    settings=original;settings.DistanceAAStrength=1;settings.DistanceAAStart=6;settings.DistanceAAEnd=10;
    apply();
    Check(Render(viewport,scene,{0,0,-100},"dense-native")==native&&viewport.GetStatistics().DrawCalls==1,
          "Leaf filtering alone changed the native-resolution view");
    Check(leafGroup->SetData(sparse,error),error);
    SetSampling(runtime,AntiAliasingMode::SSAA4x);
    for(int distance:{5,13,5}) {
        const auto pixels=Render(viewport,scene,{0,0,-double(distance)},"distance-aa-"+std::to_string(distance));
        unsigned hits=0;
        // The two middle texels have 127 and 128 alpha. At distance both
        // should integrate to half coverage within every pixel (no point
        // stipple). A centre ray breaks that tie using the authored cutoff.
        for(unsigned y=56;y<72;++y)for(unsigned x=48;x<80;++x) {
            const auto green=pixels[4*(y*128+x)+1];
            const bool solid=x>=64;
            Check(distance==5?green==(solid?255:0):(green==127||green==128),
                  "Distant foliage has unresolved screen-door noise or near alpha changed");
            const WorldRay ray{Origin+Vector3d{(x-63.5)/32,(63.5-y)/32,-double(distance)},{0,0,1}};
            SceneRaycastHit hit;
            Check(viewport.Raycast(scene,ray,hit)==solid,"Filtered alpha and picking disagree");
            hits+=solid;
        }
        Check(hits==256,"Wrong near/far selection on alpha 127/255 and 128/255");
        std::cout<<"Distance AA "<<distance<<"m "<<hits<<"/512, 512 matching centre picks\n";
    }
    CheckResolve(runtime,viewport,scene,*effects,uhd);
    SetSampling(runtime,AntiAliasingMode::Off);
    Check(runtime.DestroyScene(scene),"Destroy AA scene");

    scene=runtime.CreateScene("Vegetation wind");
    auto* group=MakeGroup(*scene,{Part(SideCard,Wall)});
    settings=original;settings.UseFixedTime=true;
    apply();
    const auto still=Render(viewport,scene,{0,0,-5},"wind-still");
    settings.WindStrength=.6f;
    std::vector<std::uint8_t> previous;
    for(double time:{0.,.5,0.}) {
        settings.FixedTimeSeconds=time;
        apply();
        const auto pixels=Render(viewport,scene,{0,0,-5},time==0?"wind-a":"wind-b");
        Check(!viewport.GetStatistics().RequiresContinuousRendering&&!viewport.GetStatistics().InstanceTransformUploadBytes,
              "Fixed wind continuously renders or uploads resident transforms");
        Check(still!=pixels&&pixels==Render(viewport,scene,{0,0,-5},"wind-repeat"),"Wind missing or nondeterministic");
        if(time==0&&!previous.empty())Check(previous==pixels,"Replayed time did not restore exact pixels");
        if(time==.5)Check(previous!=pixels,"Phase change did not move leaves");
        if(time==0)previous=pixels;
        WorldBounds bounds;
        Check(viewport.GetWorldBounds(scene,group->GetInstanceID(),bounds)&&bounds.Extents.X>2.3,
            "Wind displacement missing from group bounds");
        unsigned changed=0;
        for(unsigned y=34;y<94;y+=3)for(unsigned x=12;x<54;++x) {
            const WorldRay ray{Origin+Vector3d{(x-63.5)/32,(63.5-y)/32,-5},{0,0,1}};
            const auto offset=4*(y*128+x);
            SceneRaycastHit hit;
            Check(viewport.Raycast(scene,ray,hit)==(pixels[offset]>180),"Wind silhouette and picking disagree");
            changed+=pixels[offset]!=still[offset];
        }
        Check(changed>80,"Insufficient visible displacement");
        std::cout<<"Wind time "<<time<<" displaced="<<changed<<"/840, 840 matching picks, no transform upload\n";
    }
    settings.UseFixedTime=false;
    apply();
    Render(viewport,scene,{0,0,-5},"wind-realtime");
    Check(viewport.GetStatistics().RequiresContinuousRendering,"Animated wind did not request new frames");
    Check(effects->SetVegetationEffects(original),"Cannot restore effects");
    Check(Render(viewport,scene,{0,0,-5},"wind-reset")==still,"Disabling effects changed neutral rendering");
    // The nearest static edge is 10 cm beyond the right frustum plane.
    // Motion must expand both the cell and the per-draw culling boxes.
    group->GetTransform()->SetLocalPosition(Origin-WorldPoint{}+Vector3d{3.1,0,0});
    Render(viewport,scene,{0,0,-5},"wind-outside");
    Check(viewport.GetStatistics().VisibleVegetationInstances==0,"Static group was not outside");
    settings.UseFixedTime=true;
    settings.FixedTimeSeconds=.25;
    apply();
    const auto edge=Render(viewport,scene,{0,0,-5},"wind-enter");
    SceneRaycastHit edgeHit;
    Check(viewport.GetStatistics().VisibleVegetationInstances==1&&edge[4*(36*128+126)]>180&&
        viewport.Raycast(scene,{Origin+Vector3d{62.5/32,27.5/32,-5},{0,0,1}},edgeHit)&&edgeHit.InstanceID==83,
        "Wind failed to carry geometry into the frustum");
    Check(effects->SetVegetationEffects(original),"Cannot restore still air");
    Render(viewport,scene,{0,0,-5},"wind-leave");
    Check(viewport.GetStatistics().VisibleVegetationInstances==0,"Wind envelope did not shrink");
    Check(runtime.DestroyScene(scene),"Destroy wind scene");
}
void CheckCards(IGRuntime& runtime, IRuntimeViewport& viewport) {
    auto* scene = runtime.CreateScene("Authored side and top cards");
    auto* cards = MakeGroup(*scene, {Part(SideCard, Side), Part(TopCard, Top), Part(WrongSide, Wrong, -.2f)});
    for (bool above : {false, true, false}) {
        const Vector3d eye = above ? Vector3d{0, 5, -1} : Vector3d{0, 0, -5};
        auto pixels = Render(viewport, scene, eye, above ? "cards-top" : "cards-side");
        const auto* rgb = pixels.data() + (64 * 128 + 64) * 4;
        Check(rgb[above ? 0 : 1] > 180 && rgb[2] < 10, "Wrong card normal/top selection");
        Vector3d direction;
        Check((-eye).TryNormalize(direction), "Card ray");
        SceneRaycastHit hit;
        Check(viewport.Raycast(scene, {Origin + eye, direction}, hit) && hit.ObjectID == cards->GetInstanceID() &&
              hit.InstanceID == 83 && hit.PartIndex == (above ? 1u : 0u), "Billboard pick disagrees with color");
    }
    const auto checkBand=[&](Vector3d eye,const std::string& label,bool fan) {
        const auto pixels=Render(viewport,scene,eye,label);
        Check(pixels==Render(viewport,scene,eye,label+"-repeat"),"Unstable stationary card transition");
        const Vector3d right=fan?Vector3d{-eye.Z/5,0,eye.X/5}:Vector3d{1,0,0};
        const Vector3d up=fan?Vector3d{0,1,0}:Vector3d{0,-eye.Z/5,eye.Y/5};
        unsigned red=0;
        for(unsigned y=56;y<72;++y)for(unsigned x=56;x<72;++x) {
            const auto* rgb=pixels.data()+(y*128+x)*4;
            Check((rgb[0]>180)!=(rgb[1]>180)&&rgb[2]<10,label+" gap or wrong side");
            const bool incoming=rgb[0]>180;
            red+=incoming;
            SceneRaycastHit hit;
            const WorldRay ray{Origin+eye+right*((x+.5-64)/32)+up*((63.5-y)/32),-eye/5};
            Check(viewport.Raycast(scene,ray,hit)&&hit.InstanceID==83&&
                (fan?hit.SectionIndex:hit.PartIndex)==unsigned(incoming),label+" pixel/pick mismatch at "+
                    std::to_string(x)+","+std::to_string(y));
        }
        std::cout<<label<<" incoming="<<red<<"/256, stable, 256 matching picks\n";
        return red;
    };
    Check(checkBand({0,3,-4},"top-blend",false)==128,"Top blend at 60 percent elevation");
    Check(runtime.DestroyScene(scene), "Destroy billboard scene");
    scene=runtime.CreateScene("Eight-direction card fan");
    auto face=Part(Fan,Side);
    face.Materials={Side,Top,Wrong};
    MakeGroup(*scene,{face});
    for(unsigned i=0;i<=4;++i) {
        const double a=i*.1963495408493621;
        const auto red=checkBand({5*std::sin(a),0,-5*std::cos(a)},"fan-"+std::to_string(i),true);
        constexpr unsigned expected[]{0,40,128,216,256};
        Check(red==expected[i],"Incorrect complementary fan coverage");
    }
    Check(runtime.DestroyScene(scene),"Destroy fan scene");
}
}
int main(int argc, char** argv) {
    try {
        Check(argc==2||(argc==3&&std::string_view(argv[2])=="--uhd"),"Pass Runtime binary directory [--uhd]");
        Provider provider;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime), "Load Runtime");
        std::string error;
        std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(128, 128, &provider, error));
        if (!viewport) { std::cout << "SKIP: " << error << '\n'; return 77; }
        CheckAlpha(*runtime, *viewport, provider, false);
        CheckAlpha(*runtime, *viewport, provider, true);
        CheckCards(*runtime, *viewport);
        CheckEffects(*runtime,*viewport,provider,argc==3);
        CheckStream(*runtime,*viewport,provider);
        std::cout << "PASS Lit RGBA cutout, transformed UV, tint and vertex alpha, depth and picks, side/top cards at 100 km\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
