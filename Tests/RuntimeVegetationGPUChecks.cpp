#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi.h>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
void DescribeVegetationMetalAdapters();
#endif
#endif
#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "SceneDocument.h"
#include "VegetationBenchmarkAssets.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <utility>

namespace {
using namespace VegetationBenchmark;
using Clock=std::chrono::steady_clock;
constexpr unsigned Width=960,Height=540,Warmup=12,Batches=6,FramesPerBatch=10,PlantCount=10000;
constexpr float TileSize=16;
constexpr unsigned Columns=5,Rows=3;

void DescribeDevice() {
#if defined(_WIN32)
    std::cout<<"backend=D3D12";
    IDXGIFactory1* factory=nullptr;
    if(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for(UINT i=0;;++i) {
            IDXGIAdapter1* adapter=nullptr;
            if(FAILED(factory->EnumAdapters1(i,&adapter)))break;
            DXGI_ADAPTER_DESC1 info{};
            if(SUCCEEDED(adapter->GetDesc1(&info))&&!(info.Flags&DXGI_ADAPTER_FLAG_SOFTWARE))
                std::cout<<" dxgi_adapter["<<i<<"]="<<fs::path(info.Description).string();
            adapter->Release();
        }
        factory->Release();
    }
#elif defined(__APPLE__)
    std::cout<<"backend=Metal";
#if TARGET_OS_OSX
    DescribeVegetationMetalAdapters();
#endif
#else
    std::cout<<"backend=Vulkan";
#endif
    if(const char* hardware=std::getenv("GAMESPROUT_BENCHMARK_ADAPTER"))std::cout<<" host_adapter="<<hardware;
    std::cout<<'\n';
}

void WriteScene(IGRuntime& runtime,Assets& assets,const fs::path& path) {
    auto* scene=runtime.CreateScene("Ten thousand grass instances");
    Require(scene,"Cannot create benchmark scene");
    auto environment=scene->GetEnvironmentLighting();
    environment.Mode=AmbientLightMode::Color;environment.AmbientColor={1,1,1,1};environment.Intensity=1;
    Require(scene->SetEnvironmentLighting(environment),"Cannot configure ambient light");
    const auto center=assets.GrassBounds().Center;
    TerrainVegetationPart part;
    part.Mesh=assets.GrassMesh;part.Materials={assets.GrassMaterial};part.Casting=ShadowCastingMode::Off;
    part.LocalTransform(0,3)=-center.X;part.LocalTransform(2,3)=-center.Z;
    std::array<TerrainVegetationData,Columns*Rows> groups;
    for(auto& data:groups){data.Source=assets.GrassMesh;data.Parts.push_back(part);}
    for(unsigned row=0;row<100;++row) for(unsigned column=0;column<100;++column) {
        const float x=(column+.5f)*(Columns*TileSize/100),z=(row+.5f)*(Rows*TileSize/100);
        const unsigned tileX=unsigned(x/TileSize),tileZ=unsigned(z/TileSize);
        TerrainVegetationInstance instance;
        instance.ID=1+column+100*row;
        instance.LocalTransform(0,3)=x-tileX*TileSize;
        instance.LocalTransform(2,3)=z-tileZ*TileSize;
        groups[tileZ*Columns+tileX].Instances.push_back(instance);
    }
    std::string error;
    for(unsigned i=0;i<groups.size();++i) {
        auto* node=scene->CreateGameObject("Grass tile "+std::to_string(i));
        node->GetTransform()->SetLocalPosition({(i%Columns)*TileSize,0,(i/Columns)*TileSize});
        auto* group=node->AddComponent<ITerrainVegetationComponent>();
        Require(group,"Vegetation component unavailable");
        bool ok=group->SetData(groups[i],error);
        Require(ok,error);
    }
    SceneDocument::ObjectIDs ids;
    Json::Value document;
    const bool ok=SceneDocument::Serialize(*scene,ids,document,error);
    Require(ok,error);
    fs::create_directories(fs::absolute(path).parent_path());
    std::ofstream output(path,std::ios::binary);
    Json::StreamWriterBuilder writer;
    writer["indentation"]="";
    output<<Json::writeString(writer,document);
    output.close();
    Require(bool(output),"Cannot write benchmark scene");
}

struct Field {
    std::vector<IGameObject*> Groups;
    std::map<std::pair<std::string,std::uint64_t>,std::size_t> SourceCounts;
    std::size_t Plants=0,Nodes=0;
    double MinX=std::numeric_limits<double>::max(),MinY=MinX,MinZ=MinX,MaxX=-MinX,MaxY=-MinX,MaxZ=-MinX;
    void Visit(IGameObject& node) {
        ++Nodes;
        if(auto* group=node.GetComponent<ITerrainVegetationComponent>()) {
            Groups.push_back(&node);
            const auto& data=group->GetData();
            SourceCounts[{data.Source.Guid,data.Source.LocalID}]+=data.Instances.size();
            const auto world=node.GetTransform()->GetWorldMatrix();
            for(const auto& record:data.Instances) {
                auto position=(world*record.LocalTransform)*Vector4{0,0,0,1};
                MinX=std::min(MinX,position.X);MinY=std::min(MinY,position.Y);MinZ=std::min(MinZ,position.Z);
                MaxX=std::max(MaxX,position.X);MaxY=std::max(MaxY,position.Y);MaxZ=std::max(MaxZ,position.Z);
            }
            Plants+=data.Instances.size();
        }
        for(std::size_t i=0;i<node.GetChildCount();++i)Visit(*node.GetChild(i));
    }
    RenderView View(IScene* scene) const {
        const WorldPoint center{(MinX+MaxX)*.5f,(MinY+MaxY)*.5f,(MinZ+MaxZ)*.5f};
        RenderView view;
        view.Scene=scene;view.DrawGrid=false;view.DrawUI=false;
        view.Camera.Projection.Projection=CameraProjection::Orthographic;
        view.Camera.Projection.OrthographicHeight=std::max(MaxZ-MinZ+16,(MaxX-MinX+16)*Height/Width);
        view.Camera.Position=center+Vector3{0,90,-30};
        Require(TryMakeLookAt(view.Camera.Position,center,{0,1,0},view.Camera.View),"Invalid camera");
        return view;
    }
};

using Pixels=std::vector<std::uint8_t>;
struct Measurement {RenderStatistics Stats;Pixels Image;};
void ReportLOD(IRuntimeViewport& viewport,std::string_view stage) {
    if(auto* lod=dynamic_cast<IVegetationLODView*>(&viewport)) {
        const auto counts=lod->GetVegetationLODStatistics().VisibleInstances;
        std::cout<<"lod_frame="<<stage<<" source="<<counts[0]<<" middle="<<counts[1]<<" far="<<counts[2]<<'\n';
    }
}
Measurement Measure(IRuntimeViewport& viewport,const RenderView& view,const char* label) {
    const auto frame=[&](){const bool ok=viewport.Render(view);Require(ok,viewport.GetLastError());};
    std::string error;
    Measurement result;
    const auto sync=[&](){
        const bool ok=viewport.ReadPixels(result.Image,error);
        Require(ok,error);
        Require(result.Image.size()==std::size_t(Width)*Height*4,"Invalid measurement RGBA8 extent");
    };
    for(unsigned i=0;i<Warmup;++i)frame();
    sync();
    std::array<double,Batches> times{};
    for(auto& milliseconds:times) {
        const auto start=Clock::now();
        for(unsigned i=0;i<FramesPerBatch;++i)frame();
        sync(); // Drain the offscreen GPU queue and include one readback per ten frames.
        milliseconds=std::chrono::duration<double,std::milli>(Clock::now()-start).count()/FramesPerBatch;
    }
    Require(viewport.GetLastError().empty(),viewport.GetLastError());
    result.Stats=viewport.GetStatistics();
    const double average=std::accumulate(times.begin(),times.end(),0.0)/Batches;
    std::sort(times.begin(),times.end());
    const auto& stats=result.Stats;
    std::cout<<std::fixed<<std::setprecision(3)<<label<<" mean_ms="<<average<<" fps="<<1000/average
        <<" median_batch_ms_per_frame="<<(times[Batches/2-1]+times[Batches/2])*.5
        <<" min_batch_ms_per_frame="<<times.front()<<" max_batch_ms_per_frame="<<times.back()
        <<" draws="<<stats.DrawCalls<<" instanced_draws="<<stats.InstancedDrawCalls
        <<" instanced_sections="<<stats.InstancedInstances<<" visible_plants="<<stats.VisibleVegetationInstances
        <<" triangles="<<stats.Triangles<<" shadow_draws="<<stats.ShadowDrawCalls<<'\n';
    ReportLOD(viewport,label);
    return result;
}

void CheckTranslatedField(IRuntimeViewport& viewport,const RenderView& reference,const Measurement& original,
                          const Pixels& background) {
    const auto count=reference.Scene->GetChildCount();
    std::vector<Vector3d> positions;
    for(std::size_t i=0;i<count;++i)
        positions.push_back(reference.Scene->GetChild(i)->GetTransform()->GetLocalPosition());
    auto shiftRoots=[&](Vector3d shift) {
        for(std::size_t i=0;i<count;++i)
            reference.Scene->GetChild(i)->GetTransform()->SetLocalPosition(positions[i]+shift);
    };
    for(const Vector3d shift:{Vector3d{-10000.0005,0,0},Vector3d{100000.0005,-100000.0005,100000.0005}}) {
        shiftRoots(shift);
        RenderView view=reference;
        view.Camera.Position=view.Camera.Position+shift;
        Mat4d inverseShift;
        inverseShift(0,3)=-shift.X;inverseShift(1,3)=-shift.Y;inverseShift(2,3)=-shift.Z;
        view.Camera.View=reference.Camera.View*inverseShift;
        const std::string label="translated_"+std::to_string(std::lround(shift.X));
        const auto moved=Measure(viewport,view,label.c_str());
        Require(moved.Stats.VisibleVegetationInstances==PlantCount&&
                moved.Stats.DrawCalls==original.Stats.DrawCalls&&moved.Stats.Triangles==original.Stats.Triangles,
                "A translated vegetation field changed submission or visibility");
        // Compare interior pixels. Fractional native coverage at silhouettes is
        // reported by the independent precision fixture.
        std::size_t matched=0,foreground=0;
        for(unsigned y=1;y<Height-1;++y)for(unsigned x=1;x<Width-1;++x) {
            const auto pixel=(std::size_t(y)*Width+x)*4;
            const auto* from=original.Image.data()+pixel;
            bool flat=true;
            for(int delta:{-4,4,-int(Width)*4,int(Width)*4})
                flat&=std::equal(from,from+4,from+delta);
            if(!flat)continue;
            Require(std::equal(from,from+4,moved.Image.data()+pixel),"Translated vegetation changed an interior pixel");
            ++matched;
            if(!std::equal(from,from+3,background.data()+pixel))++foreground;
        }
        Require(foreground>0,"Vegetation fixture yielded no comparable grass interior pixels");
        // Move the eye by a full origin tile so this also exercises the frame change.
        view.Camera.Position.X+=64;
        Mat4d cameraMotion;cameraMotion(0,3)=-64;
        view.Camera.View=view.Camera.View*cameraMotion;
        Require(viewport.Render(view),viewport.GetLastError());
        const auto uploaded=viewport.GetStatistics().InstanceTransformUploadBytes;
        Require(uploaded==0,"Camera-only tile change uploaded resident plant transforms");
        std::cout<<"translated_x="<<shift.X<<" interior_pixels="<<matched<<" grass_interior_pixels="<<foreground
            <<" camera_only_instance_upload_bytes="<<uploaded<<'\n';
    }
    shiftRoots({});
}

Measurement CaptureFrame(IRuntimeViewport& viewport,const RenderView& view,const fs::path& directory,
                         const std::string& name) {
    Pixels previous,pixels;
    std::string error;
    for(unsigned attempt=0;attempt<30;++attempt) {
        const bool rendered=viewport.Render(view);
        Require(rendered,viewport.GetLastError());
        const bool read=viewport.ReadPixels(pixels,error);
        Require(read,error);
        Require(pixels.size()==std::size_t(Width)*Height*4,"Invalid offscreen RGBA8 extent");
        if(!viewport.GetStatistics().TexturePrefetchPending&&pixels==previous) {
            Require(viewport.GetLastError().empty(),viewport.GetLastError());
            if(!directory.empty()) {
                const auto output=directory/(name+".rgba");
                std::ofstream file(output,std::ios::binary);
                file.write(reinterpret_cast<const char*>(pixels.data()),pixels.size());
                file.close();
                Require(bool(file),"Cannot write "+output.string());
            }
            const auto& stats=viewport.GetStatistics();
            std::cout<<"capture="<<name<<" draws="<<stats.DrawCalls
                <<" triangles="<<stats.Triangles<<" visible_plants="<<stats.VisibleVegetationInstances<<'\n';
            ReportLOD(viewport,name);
            return {stats,std::move(pixels)};
        }
        previous.swap(pixels);
    }
    throw std::runtime_error("Consecutive RGBA8 frames did not settle: "+name);
}

// The small grass mesh cannot select an automatic LOD. Exercise the production
// simplifier on a separate pair of two-section meshes, outside the timed frames.
void CheckLOD(const Assets& assets,IRuntimeViewport& viewport,IVegetationLODView& lod,RenderView view,
              const Field& field,bool enabled,const fs::path& directory={}) {
    lod.SetVegetationLODEnabled(enabled);
    if(!directory.empty()) {
        fs::create_directories(directory);
        CaptureFrame(viewport,view,directory,"full");
    }
    for(auto* group:field.Groups)group->SetActive(false);
    if(!directory.empty())CaptureFrame(viewport,view,directory,"background");

    const Vector3 towardCamera=Vector3{0,52,53}*(1.f/std::sqrt(52.f*52.f+53.f*53.f));
    view.Camera.Projection.Projection=CameraProjection::Perspective;
    view.Camera.Projection.VerticalFovRadians=DegreesToRadians(60.f);
    const auto aim=[&](float distance) {
        view.Camera.Position=WorldPoint{}+towardCamera*distance;
        Require(TryMakeLookAt(view.Camera.Position,{},{0,1,0},view.Camera.View),"Invalid specimen camera");
    };
    constexpr std::array distances{20.f,70.f,90.f};
    constexpr std::array names{"near","middle","far"};
    aim(distances.front());
    const auto background=CaptureFrame(viewport,view,directory,"specimen-background");
    auto* node=view.Scene->CreateGameObject("Dense vegetation LOD pair");
    Require(node,"Cannot create LOD host");
    auto* group=node->AddComponent<ITerrainVegetationComponent>();
    TerrainVegetationData data;
    data.Source=assets.DenseMesh;
    TerrainVegetationPart part;
    part.Mesh=assets.DenseMesh;part.Materials={assets.GrassMaterial,assets.GrassMaterial};
    part.Casting=ShadowCastingMode::Off;
    data.Parts.push_back(part);
    data.Instances={{1,{}},{2,{}}};
    data.Instances[0].LocalTransform(0,3)=-1.5f;
    data.Instances[1].LocalTransform(0,3)=1.5f;
    std::string error;
    const bool assigned=group&&group->SetData(data,error);
    Require(assigned,"Cannot set LOD pair: "+error);

    constexpr unsigned sourceTriangles=2*4*Assets::Rings*Assets::Rings;
    std::uint64_t previous=sourceTriangles;
    for(unsigned i=0;i<distances.size();++i) {
        aim(distances[i]); // Only the camera moves between distance samples.
        const auto frame=CaptureFrame(viewport,view,directory,names[i]);
        Require(frame.Image!=background.Image&&frame.Stats.VisibleVegetationInstances==2,
                "Missing dense vegetation pixels or instances");
        std::array<std::uint32_t,3> expected{};
        expected[enabled?i:0]=2;
        Require(lod.GetVegetationLODStatistics().VisibleInstances==expected,"Incorrect vegetation distance level");
        const auto triangles=frame.Stats.Triangles;
        Require(triangles>0&&((enabled&&i)?triangles<previous:triangles==sourceTriangles),
                "Incorrect triangle count for selected LOD");
        previous=triangles;
    }
    if(enabled&&directory.empty()) {
        lod.SetVegetationLODEnabled(false);
        const auto original=CaptureFrame(viewport,view,{},"far-source");
        Require(original.Stats.Triangles==sourceTriangles&&original.Stats.VisibleVegetationInstances==2,
                "Disabling LOD failed to restore the source geometry");
    }
}

int Run(int argc,char** argv) {
    Require(argc==4,"Usage: RuntimeVegetationGPUChecks SDK write|run|capture SCENE");
    const std::string_view mode=argv[2];
    Require(mode=="write"||mode=="capture"||mode=="run","Unknown benchmark mode");
    Assets assets;
    std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
    Require(bool(runtime),"Cannot load matching Runtime SDK");
    runtime->SetResourceProvider(&assets);
    if(mode=="write") {WriteScene(*runtime,assets,argv[3]);return 0;}
    const auto start=Clock::now();
    IScene* scene=nullptr;
    SceneDocument::ObjectIDs ids;
    std::string error;
    auto document=ReadJson(argv[3]);
    const bool opened=SceneDocument::Instantiate(document,*runtime,scene,ids,error);
    Require(opened,error);
    const auto openedAt=Clock::now();
    Field field;field.Visit(*scene);
    Require(field.Plants==PlantCount&&field.Groups.size()==Columns*Rows&&field.Nodes==1+Columns*Rows&&
            field.SourceCounts.size()==1&&field.SourceCounts.contains({assets.GrassMesh.Guid,assets.GrassMesh.LocalID}),
            "Expected 10000 grass instances grouped into 15 tiles");
    auto view=field.View(scene);
    DescribeDevice();
    std::cout<<"resolution="<<Width<<'x'<<Height<<" warmup="<<Warmup<<" batches="<<Batches
        <<" frames_per_batch="<<FramesPerBatch<<" plants="<<field.Plants<<" groups="<<field.Groups.size()
        <<" scene_nodes_including_root="<<field.Nodes<<" cold_scene_open_ms="<<std::chrono::duration<double,std::milli>(openedAt-start).count()
        <<" camera_xyz="<<view.Camera.Position.X<<','<<view.Camera.Position.Y<<','<<view.Camera.Position.Z
        <<" projection=orthographic"
        <<" near="<<view.Camera.Projection.NearPlane<<" far="<<view.Camera.Projection.FarPlane
        <<" ortho_height="<<view.Camera.Projection.OrthographicHeight<<'\n';
    for(const auto& [source,count]:field.SourceCounts)
        std::cout<<"source="<<source.first<<'_'<<source.second<<" plants="<<count<<'\n';
    std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(Width,Height,&assets,error));
    Require(bool(viewport),"Cannot create offscreen GPU renderer: "+error);
    auto* lod=dynamic_cast<IVegetationLODView*>(viewport.get());
    Require(lod,"Runtime does not expose IVegetationLODView");
    if(mode=="capture") {
        const char* requested=std::getenv("GAMESPROUT_VEGETATION_LOD");
        const std::string_view setting=requested?requested:"on";
        Require(setting=="on"||setting=="off","Expected GAMESPROUT_VEGETATION_LOD=on or off");
        const auto* destination=std::getenv("GAMESPROUT_VEGETATION_CAPTURE");
        Require(destination&&*destination,"Set GAMESPROUT_VEGETATION_CAPTURE to the output directory");
        CheckLOD(assets,*viewport,*lod,view,field,setting=="on",fs::absolute(destination));
        return 0;
    }
    {
        const bool submitted=viewport->Render(view);
        Require(submitted,viewport->GetLastError());
        Pixels pixels;
        const bool read=viewport->ReadPixels(pixels,error);
        Require(read,error);
        Require(viewport->GetStatistics().VisibleVegetationInstances==PlantCount,"Cold frame omitted visible plants");
        std::cout<<"cold_scene_to_first_readback_ms="<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()
            <<" visible_plants="<<viewport->GetStatistics().VisibleVegetationInstances<<'\n';
    }
    auto empty=view;empty.Scene=runtime->CreateScene("Empty baseline");
    const auto emptyResult=Measure(*viewport,empty,"empty");
    Require(emptyResult.Stats.VisibleVegetationInstances==0,"Empty scene reported plants");
    for(auto* node:field.Groups)node->SetActive(false);
    const auto baseline=Measure(*viewport,view,"scene_without_vegetation");
    Require(baseline.Stats.VisibleVegetationInstances==0,"Disabled groups still submitted plants");
    for(auto* node:field.Groups)node->SetActive(true);
    const auto full=Measure(*viewport,view,"scene_with_vegetation");
    Require(full.Stats.VisibleVegetationInstances==PlantCount,"Full field did not draw every plant");
    Require(full.Stats.InstancedDrawCalls>0&&full.Stats.DrawCalls<baseline.Stats.DrawCalls+PlantCount/10,
            "Expected grouped draws");
    Require(full.Image!=baseline.Image,"No grass pixels visible in final image");
    Require(full.Stats.InstancedInstances==PlantCount&&full.Stats.Triangles==PlantCount*27&&
            full.Stats.DrawCalls<=field.Groups.size(),
            "Incorrect instance/triangle submission for the single-section grass mesh");

    CheckTranslatedField(*viewport,view,full,baseline.Image);

    auto partial=view;
    const float shift=(field.MaxX-field.MinX)*.65f;
    partial.Camera.Position.X+=shift;
    Mat4 inverseTranslation;
    inverseTranslation(0,3)=-shift;
    partial.Camera.View=view.Camera.View*inverseTranslation;
    const bool rendered=viewport->Render(partial);
    Require(rendered,viewport->GetLastError());
    const auto visible=viewport->GetStatistics().VisibleVegetationInstances;
    std::cout<<"partial_frustum visible_plants="<<visible<<" draws="<<viewport->GetStatistics().DrawCalls<<'\n';
    Require(visible>0&&visible<PlantCount,"Moving the frustum did not reduce visible plants");
    auto away=view;
    Require(TryMakeLookAt(away.Camera.Position,away.Camera.Position+Vector3{0,1,0},{0,0,1},away.Camera.View),"Invalid away camera");
    const auto culled=Measure(*viewport,away,"outside_frustum");
    Require(culled.Stats.VisibleVegetationInstances==0,"Off-frustum plants were still submitted");
    Require(culled.Stats.DrawCalls==0&&culled.Stats.Triangles==0,"Off-frustum grass emitted draws");
    CheckLOD(assets,*viewport,*lod,view,field,true);
    return 0;
}
}

int main(int argc,char** argv) {
    std::cout<<std::unitbuf;
    try{return Run(argc,argv);}
    catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}
}
