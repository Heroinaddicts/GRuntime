#include "GRuntime.h"
#include "RuntimeBuiltinResources.h"
#include "Renderer/RuntimeRenderer.h"
#include "RuntimeGpuTimingFixture.h"
#if defined(GRUNTIME_TEST_SUBMISSION_TIMING)
#include "RuntimeSubmissionTiming.h"
#endif
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {
using namespace GRHI;
struct Target final : ITexture {
    explicit Target(TextureDesc desc):ITexture(1),Desc(desc) {}
    ~Target() override {if(Discarded)++*Discarded;}
    unsigned* Discarded=nullptr;
    TextureDesc Desc;
    void Release() override {}
    uint32_t GetWidth() const override {return Desc.Width;}
    uint32_t GetHeight() const override {return Desc.Height;}
    TextureFormat GetFormat() const override {return Desc.Format;}
    ColorTargetView GetColorTargetView() const override {return {1};}
    DepthTargetView GetDepthTargetView() const override {return {Desc.Format==TextureFormat::D32_Float?2u:0u};}
};
struct ClearPass final : IRenderPass {
    void SetPipeline(IGraphicsPipeline*) override {}
    void SetViewport(const Viewport&) override {}
    void SetFragmentTextureSampler(uint32_t,ITexture*,ISampler*) override {}
    void SetVertexBuffer(uint32_t,IBuffer*,size_t) override {}
    void SetIndexBuffer(IBuffer*,IndexFormat,size_t) override {}
    void SetVertexUniform(uint32_t,const void*,size_t) override {}
    void SetFragmentUniform(uint32_t,const void*,size_t) override {}
    void Draw(uint32_t,uint32_t,uint32_t,uint32_t) override {}
    void DrawIndexed(uint32_t,uint32_t,uint32_t,int32_t,uint32_t) override {}
    void SetVertexStorageBuffer(uint32_t,IBuffer*) override {}
    void SetFragmentStorageBuffer(uint32_t,IBuffer*) override {}
};
struct VertexBuffer final : IBuffer {
    explicit VertexBuffer(size_t size,BufferUsage usage=BufferUsage::Vertex):IBuffer(2),Size(size),Usage(usage) {}
    size_t Size;
    BufferUsage Usage;
    void Release() override {}
    size_t GetSize() const override {return Size;}
    BufferUsage GetUsage() const override {return Usage;}
};
struct Sampler final : ISampler {
    Sampler():ISampler(3) {}
    void Release() override {}
};
struct Shader final : IShader {
    explicit Shader(const ShaderDesc& desc):IShader(4),Stage(desc.Stage),Samplers(desc.Codes->SamplerCount) {}
    ShaderStage Stage;
    uint32_t Samplers;
    void Release() override {}
    ShaderStage GetStage() const override {return Stage;}
};
struct Pipeline final : IGraphicsPipeline {
    explicit Pipeline(TextureFormat format):IGraphicsPipeline(5),Format(format) {}
    TextureFormat Format;
    void Release() override {}
    TextureFormat GetColorFormat() const override {return Format;}
};
struct UploadLog {
    GRuntime::Test::TimingProvider Timing;
    bool Reject=false;
    bool ComputeEnabled=false,RejectCompute=false;
    std::string PassOrder;
    unsigned Buffers=0,Uploads=0,Cancelled=0;
    size_t Bytes=0;
#if defined(GRUNTIME_TEST_SUBMISSION_TIMING)
    bool FailPass=false;
    std::chrono::steady_clock::time_point Recorded{},Submitted{};
#endif
};
struct ComputePipeline final : IComputePipeline {
    ComputePipeline():IComputePipeline(6) {}
    void Release() override {}
};
struct Compute final : IComputePass {
    explicit Compute(UploadLog& log):Log(log) {}
    UploadLog& Log;
    void SetPipeline(IComputePipeline*) override {}
    void SetTextureSampler(uint32_t,ITexture*,ISampler*) override {}
    void SetStorageBuffer(uint32_t,IBuffer*) override {}
    void SetUniform(uint32_t,const void*,size_t) override {}
    void Dispatch(uint32_t,uint32_t,uint32_t) override {Log.PassOrder+='X';}
};
struct Command final : ICommandBuffer,IGpuTimingRecorder {
    explicit Command(UploadLog& log):Log(log),ComputePass(log) {}
    UploadLog& Log;
    ClearPass Pass;
    Compute ComputePass;
    bool& Active=Log.Timing.Active;
    GpuTimingStatus TryBeginTiming(IGpuTimingQuery*& out) override {return Log.Timing.Begin(out);}
    IComputePass* BeginComputePass(const ComputePassDesc& desc) override {
        if(Active||!Log.ComputeEnabled||Log.RejectCompute||desc.ReadWriteStorageBufferCount!=1||
           !desc.ReadWriteStorageBuffers||!desc.ReadWriteStorageBuffers->Buffer)return nullptr;
        Active=true;
        return &ComputePass;
    }
    void EndComputePass(IComputePass*) override {Active=false;}
    IRenderPass* BeginRenderPass(const RenderPassDesc& desc) override {
#if defined(GRUNTIME_TEST_SUBMISSION_TIMING)
        if(Log.FailPass)return nullptr;
#endif
        if(Active)return nullptr;
        if(Log.ComputeEnabled) {
            if(desc.DepthTarget.Token&&!desc.ColorTarget.Token&&desc.DepthLoad==LoadOp::Clear&&
               desc.ClearDepth==0&&desc.DepthStore==StoreOp::Store)Log.PassOrder+='D';
            else if(desc.DepthTarget.Token&&desc.ColorTarget.Token&&desc.DepthLoad==LoadOp::Load)Log.PassOrder+='C';
            else if(!desc.DepthTarget.Token&&desc.ColorTarget.Token&&desc.Load==LoadOp::DontCare)Log.PassOrder+='V';
            else Log.PassOrder+='?';
        }
        Active=true;return &Pass;
    }
    void EndRenderPass(IRenderPass*) override {
        Active=false;
#if defined(GRUNTIME_TEST_SUBMISSION_TIMING)
        Log.Recorded=std::chrono::steady_clock::now();
#endif
    }
    bool UploadBuffers(const BufferUpload* uploads,uint32_t count) override {
        if(Active||count!=1||!uploads||!uploads->Cycle||!uploads->Buffer||!uploads->Data||
           uploads->Offset||uploads->Size>uploads->Buffer->GetSize())return false;
        ++Log.Uploads;
        Log.Bytes=uploads->Size;
        return !Log.Reject;
    }
};
struct Device final : IDevice,ITextureBatchUploader {
    UploadLog Log;
    bool Reject=false;
    bool SceneEnabled=false,RejectTexture=false;
    unsigned TextureUploads=0;
    unsigned MipBatches=0,DiscardedMipTargets=0;
    unsigned Reads=0,Submissions=0;
    std::vector<uint32_t> PipelineSamplers;
    std::string Error;
    void Release() override {}
    ISurface* CreateSurface(GRHIWindowHandle) override {return nullptr;}
    ITexture* CreateTexture(const TextureDesc& desc,const TextureInitialData*) override {
        auto* target=new Target(desc);
        if(desc.MipLevels==2&&desc.Width==2&&desc.Height==2)target->Discarded=&DiscardedMipTargets;
        return target;
    }
    IBuffer* CreateBuffer(const BufferDesc& desc,const BufferInitialData* initial) override {
        if((SceneEnabled&&desc.Usage==BufferUsage::GraphicsStorageRead)||
           (Log.ComputeEnabled&&(desc.Usage&(BufferUsage::ComputeStorageRead|BufferUsage::ComputeStorageWrite))!=BufferUsage::None))
            return new VertexBuffer(desc.Size,desc.Usage);
        if(SceneEnabled&&initial&&initial->Data&&initial->DataSize==desc.Size&&
           (desc.Usage==BufferUsage::Vertex||desc.Usage==(BufferUsage::Vertex|BufferUsage::Index)))
            return new VertexBuffer(desc.Size,desc.Usage); // Immutable grid and scene meshes.
        if(desc.InitializeToZero||initial||desc.Usage!=BufferUsage::Vertex)return nullptr;
        ++Log.Buffers;
        return new VertexBuffer(desc.Size);
    }
    ISampler* CreateSampler(const SamplerDesc&) override {return new Sampler;}
    IShader* CreateShader(const ShaderDesc& desc) override {return new Shader(desc);}
    IGraphicsPipeline* CreateGraphicsPipeline(const GraphicsPipelineDesc& desc) override {
        if(desc.FragmentShader)PipelineSamplers.push_back(static_cast<Shader*>(desc.FragmentShader)->Samplers);
        return new Pipeline(desc.ColorFormat);
    }
    IComputePipeline* CreateComputePipeline(const ComputePipelineDesc& desc) override {
        return Log.ComputeEnabled&&desc.ReadWriteStorageBufferCount==1&&desc.CodeCount==3?new ComputePipeline:nullptr;
    }
    bool UploadTextureRows(ITexture*,uint32_t row,uint32_t count,const TextureInitialData& data) override {
        if(!SceneEnabled||row||count!=1||!data.Pixels||data.DataSize!=4)return false;
        ++TextureUploads;
        return !RejectTexture;
    }
    bool TryUploadTextureBatch(ITexture* texture,const TextureRowUpload* rows,uint32_t count) override {
        if(!SceneEnabled||!texture||count!=2||!rows||rows[0].MipLevel||rows[0].RowCount!=2||
            rows[0].Data.DataSize!=16||rows[1].MipLevel!=1||rows[1].RowCount!=1||
            rows[1].Data.DataSize!=4)return false;
        ++MipBatches;
        if(RejectTexture){Error="Injected failure after mip zero";return false;}
        return true;
    }
    ICommandBuffer* AcquireCommandBuffer() override {return new Command(Log);}
    bool Submit(ICommandBuffer* command) override {
#if defined(GRUNTIME_TEST_SUBMISSION_TIMING)
        Log.Submitted=std::chrono::steady_clock::now();
#endif
        delete command;
        ++Submissions;
        Error=Reject?"Injected submit failure":"";
        return !Reject;
    }
    bool Cancel(ICommandBuffer* command) override {delete command;++Log.Cancelled;return true;}
    const std::string& GetLastError() const override {return Error;}
    bool ReadTexture(ITexture* texture,std::vector<uint8_t>& pixels) override {
        ++Reads;
        pixels.assign(texture->GetWidth()*texture->GetHeight()*4,255);
        return true;
    }
};
struct Resources : GRuntime::IRuntimeResourceProvider,GRuntime::ITextureUploadSourceProvider {
    unsigned TextureLoads=0;
    unsigned FileQueries=0,UploadQueries=0;
    bool Decline=false,Throw=false;
    GRuntime::TextureUploadSource Source;
    bool ResolveTexturePrefetch(const GRuntime::ResourceReference&,GRuntime::TexturePrefetchSource&) override {
        ++FileQueries;
        return false;
    }
    bool ResolveTextureUploadSource(const GRuntime::ResourceReference&,GRuntime::TextureUploadSource& source) override {
        ++UploadQueries;
        source=Source;
        if(Throw)throw std::runtime_error("Injected upload source exception");
        return !Decline&&bool(source.ArtifactBytes);
    }
    uint64_t Revision=0;
    uint64_t GetRevision() const override {return Revision;}
    bool LoadMesh(const GRuntime::ResourceReference&,GRuntime::MeshRenderData&,std::string&) override {return false;}
    bool LoadTexture(const GRuntime::ResourceReference&,GRuntime::TextureRenderData& data,std::string&) override {
        ++TextureLoads;
        if(Source.ArtifactBytes) {
            data={};data.Width=Source.Width;data.Height=Source.Height;
            data.MipLevels=Source.MipLevels;data.Subresources=Source.Subresources;
            data.Pixels.assign(Source.ArtifactBytes->begin(),Source.ArtifactBytes->end());
            return true;
        }
        data={};data.Width=data.Height=1;
        data.Pixels={255,255,255,255};
        return true;
    }
    bool LoadMaterial(const GRuntime::ResourceReference&,GRuntime::MaterialRenderData&,std::string&) override {return false;}
};
void Check(bool success,const std::string& message) {if(!success)throw std::runtime_error(message);}

void CheckMaterialPipelines(GRuntime::Runtime& runtime) {
    using namespace GRuntime;
    struct File {
        std::filesystem::path Path=std::filesystem::temp_directory_path()/
            ("gamesprout-map-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+".rgba");
        ~File(){std::error_code error;std::filesystem::remove(Path,error);}
    } file;
    Check(bool(std::ofstream(file.Path,std::ios::binary).write("abcd",4)),"Cannot create surface map");
    struct Surface final:Resources {
        bool ResolveTextureUploadSource(const ResourceReference&,TextureUploadSource& source) override {
            ++UploadQueries;source=Source;return true;
        }
        bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& data,std::string&) override {
            data={};data.ShadingModel=MaterialShadingModel::Lit;data.DoubleSided=true;
            data.EnvironmentReflections=false;data.EnableGPUInstancing=false;
            if(ref.LocalID==2)data.Textures.push_back({"ORMTexture",{ref.Guid,5}});
            if(ref.LocalID>=3) {
                if(ref.LocalID!=5)data.Textures.push_back({"TransmissionTexture",{ref.Guid,6}});
                auto& prop=data.Properties.emplace_back();
                prop.Name="TransmissionStrength";prop.Type=ShaderValueType::Float;
                prop.Numbers[0]=ref.LocalID==4?0.f:1.f;
            }
            return true;
        }
    };
    const auto path=file.Path.u8string();
    // Plain, ORM, textured transmission, disabled transmission, constant transmission.
    for(unsigned id:{1,2,3,4,5}) {
        Device device;device.SceneEnabled=device.Log.ComputeEnabled=true;
        Surface resources;
        auto& source=resources.Source;
        source.ArtifactPath.assign(path.begin(),path.end());source.ArtifactSize=4;
        source.Width=source.Height=1;source.SRGB=false;source.Subresources={{0,0,1,1,4,0}};
        Renderer view(runtime,device,resources);
        std::string error;
        Check(view.Resize(32,32,error),error);
        RenderView setup;setup.DrawGrid=false;setup.EnableTexturePrefetch=true;
        setup.Scene=runtime.CreateScene("Surface pipeline stability");
        setup.Camera.Position={0,0,3};
        Check(TryMakeLookAt(setup.Camera.Position,{0,0,0},{0,1,0},setup.Camera.View),"Cannot aim at mesh");
        auto* object=setup.Scene->CreateGameObject("Surface");
        object->AddComponent<IMeshComponent>()->SetMesh(GetBuiltinMeshReference(GRuntime::PrimitiveType::Quad));
        Check(object->AddComponent<IMeshRendererComponent>()->SetMaterials({{"dca184263b104918ae41dfb28e9cdb9a",id}}),
              "Cannot bind surface");
        Check(view.Render(setup),view.GetLastError());
        const bool fileBacked=id==2||id==3;
        const bool mapped=fileBacked||id==5;
        Check(view.GetStatistics().DrawCalls==1&&bool(view.GetStatistics().TexturePrefetchPending)==fileBacked&&
              resources.UploadQueries==unsigned(fileBacked),"Unexpected surface-map prefetch state");
        const auto& programs=device.PipelineSamplers;
        Check(std::count(programs.begin(),programs.end(),mapped?7u:5u)==1&&
              std::count(programs.begin(),programs.end(),mapped?5u:7u)==0,
              "A pending surface map selected a temporary material pipeline");
        const auto count=programs.size();
        for(unsigned i=0;i<300&&view.GetStatistics().TexturePrefetchPending;++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Check(view.Render(setup),view.GetLastError());
        }
        Check(!view.GetStatistics().TexturePrefetchPending&&view.GetStatistics().DrawCalls==1&&
              !resources.TextureLoads&&programs.size()==count,"Surface publication created another pipeline");
        Check(runtime.DestroyScene(setup.Scene),"Cannot release surface fixture");
    }
}

void CheckGpuTiming(GRuntime::Runtime& runtime,GRuntime::IRuntimeViewport& viewport,
                    Device& device,GRuntime::RenderView view) {
    using State=GRuntime::GpuTimingState;
    auto* timing=dynamic_cast<GRuntime::IRuntimeGpuTiming*>(&viewport);
    auto& provider=device.Log.Timing;
    GRuntime::GpuFrameTiming sample{};
    const auto expect=[&](State state) {
        sample.SampleId=999;
        Check(timing->PollGpuTiming(sample)==state,"Unexpected viewport GPU timing state");
        if(state!=State::Ready)Check(!sample.SampleId&&!sample.Width&&!sample.Height&&!sample.Forward.Segments,
                                  "An invalid GPU sample retained old data");
    };
    Check(timing&&!provider.Starts,"The default viewport requested GPU timing or lacked the optional extension");
    expect(State::Disabled);
    provider.Start=GpuTimingStatus::Unsupported;
    timing->SetGpuTimingEnabled(true);
    expect(State::Pending);
    Check(viewport.Render(view),"Unsupported timing changed normal rendering");
    expect(State::Unsupported);
    Check(viewport.Render(view)&&provider.Starts==1,"Rechecked unsupported provider every frame");
    timing->SetGpuTimingEnabled(false);
    provider.Start=GpuTimingStatus::Pending;
    timing->SetGpuTimingEnabled(true);
    view.ClusterDebug=GRuntime::ClusterDebugView::SceneDepth;
    Check(viewport.Render(view)&&provider.Live==1,"Missing timed submission");
    expect(State::Pending);
    provider.Records.back().State=GpuTimingStatus::Ready;
    expect(State::Ready);
    const auto first=sample.SampleId;
    Check(first&&sample.Width==16&&sample.Height==8&&sample.DepthPrepass.Segments==1&&
          sample.HiZ.Segments==4&&!sample.LightCulling.Segments&&sample.Forward.Segments==1&&
          sample.Diagnostics.Segments==2&&!sample.Display.Segments&&!sample.Reflection.Segments,
          "Prepass, diagnostic snapshot, Hi-Z, forward or debug output tagged incorrectly");
    timing->SetGpuTimingEnabled(true);
    {
        GRuntime::RuntimeOperation callback(runtime);
        timing->SetGpuTimingEnabled(false);
        expect(State::Failed);
    }
    expect(State::Ready);
    Check(sample.SampleId==first,"Repeated enable or callback reset an active sample");
    Check(viewport.Render(view),"Subsequent timed submission failed");
    expect(State::Ready);
    Check(sample.SampleId==first&&provider.Live==1,"Pending GPU work relabelled the last sample");
    std::string error;
    Check(viewport.Resize(8,4,error)&&!provider.Live,"Resize kept pending GPU work");
    expect(State::Pending);
    device.Log.RejectCompute=true;
    Check(!viewport.Render(view)&&!provider.Live,"Failed scene published a partial query");
    expect(State::Failed);
    device.Log.RejectCompute=false;
    view.ClusterDebug=GRuntime::ClusterDebugView::None;
    device.Reject=true;
    Check(!viewport.Render(view)&&!provider.Live,"Rejected Submit published a sample");
    expect(State::Failed);
    device.Reject=false;
    provider.ThrowTag=true;
    Check(viewport.Render(view)&&!provider.Live&&viewport.GetLastError().empty(),
          "A timing error replaced the render result");
    expect(State::Failed);
    provider.ThrowTag=false;
    Check(viewport.Render(view)&&provider.Live,"No timing recovery");
    provider.Records.back().State=GpuTimingStatus::Ready;
    expect(State::Ready);
    Check(sample.SampleId>first&&sample.Width==8&&sample.Height==4&&sample.Forward.Segments==1&&
          !sample.Diagnostics.Segments&&!sample.HiZ.Segments,"Stale sample after resize");
    Check(viewport.Render(view)&&provider.Live,"No pending query to discard");
    timing->SetGpuTimingEnabled(false);
    expect(State::Disabled);
    const auto starts=provider.Starts;
    Check(!provider.Live&&viewport.Render(view)&&provider.Starts==starts,"Disabled viewport collected timing");
}

#if defined(GRUNTIME_TEST_SUBMISSION_TIMING)
struct Surface final : ISurface {
    unsigned Requests=0;
    AcquireFrameResult Result=AcquireFrameResult::Ready;
    void Release() override {}
    TextureFormat GetColorFormat() const override {return TextureFormat::RGBA8_UNorm;}
    bool Draw(ITexture*,const GRHI::Color&) override {return false;}
    AcquireFrameResult AcquireFrame(ICommandBuffer*,SurfaceFrame& frame) override {
        ++Requests;
        frame={};
        if(Result==AcquireFrameResult::Ready)frame={{1},8,8,GetColorFormat()};
        return Result;
    }
};
void CheckSubmissionTiming(GRuntime::Runtime& runtime,GRuntime::IRuntimeViewport& offscreen) {
    using Clock=std::chrono::steady_clock;
    using namespace std::chrono_literals;
    Check(!dynamic_cast<GRuntime::IRuntimeSubmissionTiming*>(&offscreen),"Unexpected offscreen timing interface");
    Device device;
    Resources resources;
    auto surface=std::make_unique<Surface>();
    auto* window=surface.get();
    std::unique_ptr<GRuntime::IRuntimeViewport> view(
        GRuntime::Renderer::CreateWindowRenderer(runtime,device,resources,window));
    surface.release();
    auto* timing=dynamic_cast<GRuntime::IRuntimeSubmissionTiming*>(view.get());
    Check(timing&&dynamic_cast<GRuntime::IPresentationControl*>(view.get()),"Missing window extension");
    GRuntime::RenderView clear;
    clear.DrawScene=false;
    clear.WaitForSurface=false;
    Check(!timing->RenderScheduled(clear,Clock::time_point::max())&&!view->GetLastError().empty()&&
          !window->Requests&&!device.Submissions&&!device.Log.Cancelled,"Excessive deadline acquired a frame");
    Check(view->Render(clear)&&device.Submissions==1&&view->GetLastError().empty(),"Default submission failed");
    auto deadline=Clock::now()+60ms;
    Check(timing->RenderScheduled(clear,deadline)&&device.Submissions==2&&
          device.Log.Recorded<deadline&&device.Log.Submitted>=deadline&&view->GetStatistics().Width==8,
          "Expected recorded pass before deadline and normal submission at or after it");
    deadline=Clock::now()+90ms;
    window->Result=AcquireFrameResult::Unavailable;
    Check(timing->RenderScheduled(clear,deadline)&&!view->GetStatistics().Width&&device.Log.Cancelled==1&&
          device.Submissions==2&&Clock::now()<deadline,"Unavailable frame waited or submitted");
    window->Result=AcquireFrameResult::Ready;
    Check(view->Render(clear)&&device.Submissions==3&&device.Log.Submitted<deadline,
          "Skipped deadline leaked into ordinary Render");
    deadline=Clock::now()+90ms;
    window->Result=AcquireFrameResult::Failed;
    Check(!timing->RenderScheduled(clear,deadline)&&device.Log.Cancelled==2&&device.Submissions==3&&
          Clock::now()<deadline,"Failed acquisition waited or failed to cancel");
    window->Result=AcquireFrameResult::Ready;
    device.Log.FailPass=true;
    deadline=Clock::now()+90ms;
    Check(!timing->RenderScheduled(clear,deadline)&&device.Submissions==4&&device.Log.Submitted<deadline&&
          device.Log.Cancelled==2,"Failed recording delayed or cancelled mandatory frame cleanup");
    device.Log.FailPass=false;
    Check(timing->RenderScheduled(clear,Clock::time_point::min())&&device.Submissions==5&&
          device.Log.Submitted<deadline,"Past deadline waited or inherited a failed schedule");
    device.Reject=true;
    deadline=Clock::now()+2ms;
    Check(!timing->RenderScheduled(clear,deadline)&&device.Submissions==6&&device.Log.Submitted>=deadline&&
          view->GetLastError().find("Injected submit failure")!=std::string::npos,
          "Submission failure was hidden or retried");
    device.Reject=false;
    Check(view->Render(clear)&&device.Submissions==7&&view->GetLastError().empty(),"Default render did not recover");
    auto* gpu=dynamic_cast<GRuntime::IRuntimeGpuTiming*>(view.get());
    Check(gpu&&!device.Log.Timing.Starts,"Window GPU timing must be optional");
    gpu->SetGpuTimingEnabled(true);
    GRuntime::GpuFrameTiming sample{};
    device.Log.FailPass=true;
    Check(!view->Render(clear)&&device.Submissions==8&&gpu->PollGpuTiming(sample)==GRuntime::GpuTimingState::Failed&&
          !device.Log.Timing.Live,"Mandatory surface cleanup published an incomplete frame");
    device.Log.FailPass=false;
    Check(timing->RenderScheduled(clear,Clock::time_point::min())&&device.Log.Timing.Live,"Scheduled frame not measured");
    device.Log.Timing.Records.back().State=GpuTimingStatus::Ready;
    Check(gpu->PollGpuTiming(sample)==GRuntime::GpuTimingState::Ready&&sample.Display.Segments==1&&
          !sample.Forward.Segments,"Clear-only surface tagged as a scene");
    window->Result=AcquireFrameResult::Unavailable;
    Check(view->Render(clear)&&device.Log.Timing.Starts==2,"Unavailable window created a query");
    window->Result=AcquireFrameResult::Ready;
    Check(view->Render(clear)&&device.Log.Timing.Live,"No pending window query before destruction");
    view.reset();
    Check(!device.Log.Timing.Live,"Window destruction leaked a query");
}
#endif
}

int main() {
    try {
        GRuntime::Runtime runtime;
        Device device;
        Resources resources;
        GRuntime::Renderer renderer(runtime,device,resources);
#if defined(GRUNTIME_TEST_SUBMISSION_TIMING)
        CheckSubmissionTiming(runtime,renderer);
#endif
        GRuntime::RenderView clear;
        clear.DrawScene=false;
        std::string error;
        std::vector<uint8_t> pixels;
        const auto rejectRead=[&]{
            const auto reads=device.Reads;
            pixels={1};
            Check(!renderer.ReadPixels(pixels,error)&&pixels.empty()&&!error.empty()&&device.Reads==reads,
                  "Readback reached the device without a submitted frame");
        };
        Check(renderer.Resize(8,8,error),error);
        rejectRead();
        Check(renderer.Render(clear)&&renderer.ReadPixels(pixels,error)&&pixels.size()==256,"Clear readback failed");
        device.Reject=true;
        Check(!renderer.Render(clear)&&device.Submissions==2&&
              renderer.GetLastError().find("Injected submit failure")!=std::string::npos,"Submit failure was hidden");
        rejectRead();
        device.Reject=false;
        Check(renderer.Render(clear)&&renderer.ReadPixels(pixels,error)&&device.Reads==2,"Recovery failed");
        Check(!renderer.Resize(0xffffffffu,0xffffffffu,error)&&renderer.ReadPixels(pixels,error),
              "Rejected resize discarded a valid image");
        Check(renderer.Resize(8,8,error),error);
        rejectRead();
        Check(!device.Log.Buffers&&!device.Log.Uploads,"Clear-only rendering allocated overlay resources");
        GRuntime::UIDebugDrawList overlay;
        overlay.Triangles.push_back({{1,1},{6,1},{1,6},{0,1,0,1}});
        clear.UIScreenDebugDraw=&overlay;
        const auto draw=[&] {
            Check(renderer.Render(clear),renderer.GetLastError());
            const auto& stats=renderer.GetStatistics();
            Check(stats.Triangles==overlay.Triangles.size()&&stats.DrawCalls==unsigned(!overlay.Triangles.empty())&&
                !stats.UIDrawCalls&&!stats.UITriangles,"Overlay draw statistics changed");
        };
        auto& log=device.Log;
        draw();draw();
        Check(log.Buffers==1&&log.Uploads==1&&log.Bytes==96,"Repeated overlay was uploaded twice");
        overlay.Triangles.front().Tint.R=1;
        device.Reject=true;
        Check(!renderer.Render(clear)&&log.Uploads==2,"In-place overlay edit was skipped");
        rejectRead();
        device.Reject=false;
        draw();draw();
        Check(log.Uploads==3&&log.Buffers==1,"Failed Submit published stale overlay vertices");
        Check(renderer.Resize(16,8,error),error);
        log.Reject=true;
        Check(!renderer.Render(clear)&&log.Uploads==4&&log.Cancelled==1&&
            renderer.GetLastError().find("Upload screen debug geometry")!=std::string::npos,
            "Resize did not reproject the overlay or hid the upload error");
        rejectRead();
        log.Reject=false;
        draw();
        Check(log.Uploads==5,"Cancelled upload suppressed the retry");
        overlay.Triangles.resize(4,overlay.Triangles.front());
        draw();
        Check(log.Uploads==6&&log.Buffers==2&&log.Bytes==384,"Growing overlay lost its complete upload");
        overlay.Triangles.front().A.X=std::numeric_limits<float>::infinity();
        Check(!renderer.Render(clear)&&log.Uploads==6,"Cached overlay hid a nonfinite coordinate");
        overlay.Triangles.clear();
        draw();
        Check(log.Uploads==6,"Clearing an overlay uploaded stale geometry");

        // Initial device uploads are independent of the scene command. A
        // failed frame must not repeat a successful upload, and a failed
        // upload must leave no negative entry that suppresses a later request.
        device.SceneEnabled=true;
        runtime.SetResourceProvider(&resources);
        const GRuntime::RenderPreloadItem item{GRuntime::RenderPreloadKind::Texture,{"0123456789abcdef0123456789abcdef",1}};
        GRuntime::RenderView scene;
        scene.Scene=runtime.CreateScene("Preload submission");
        scene.DrawGrid=false;
        const auto request=[&]{
            GRuntime::RuntimeOperation callback(runtime);
            Check(runtime.RequestRenderPreload({&item,1},error),error);
        };
        request();request();
        Check(renderer.Render(clear)&&!resources.TextureLoads&&!device.TextureUploads,"Callback or clear consumed a request");
        device.Reject=true;
        Check(!renderer.Render(scene)&&renderer.GetLastError().find("Injected submit failure")!=std::string::npos&&
            resources.TextureLoads==1&&device.TextureUploads==1,"Submission failure lost the initial upload");
        rejectRead();
        device.Reject=false;
        request();
        Check(renderer.Render(scene)&&device.TextureUploads==1&&resources.TextureLoads==1,
            "A rejected scene command invalidated independent texture storage");
        ++resources.Revision;
        device.RejectTexture=true;
        request();
        Check(renderer.Render(scene)&&device.TextureUploads==2&&resources.TextureLoads==2&&
            renderer.GetLastError().find("Render preload failed")!=std::string::npos,"Upload failure was hidden or fatal");
        device.RejectTexture=false;
        request();
        Check(renderer.Render(scene)&&device.TextureUploads==3&&resources.TextureLoads==3,
            "A failed optional upload could not be retried at the same revision");
        Check(!resources.FileQueries&&!resources.UploadQueries,"Disabled prefetch queried a source provider");

        // Both the resident transfer and its synchronous fallback must start
        // with a fresh target. Reject both after mip zero, then retry unchanged.
        auto& source=resources.Source;
        source.Width=source.Height=source.MipLevels=2;
        source.ArtifactSize=20;
        source.ArtifactBytes=std::make_shared<const std::vector<uint8_t>>(20,uint8_t{255});
        source.Subresources={{0,0,2,2,8,0},{1,0,1,1,4,16}};
        ++resources.Revision;
        scene.EnableTexturePrefetch=true;
        device.RejectTexture=true;
        request();
        Check(renderer.Render(scene)&&device.MipBatches==2&&device.DiscardedMipTargets==2&&
            resources.TextureLoads==4&&renderer.GetLastError().find("Injected failure after mip zero")!=std::string::npos,
            "A partial resident or synchronous batch was published, retained or silently skipped");
        device.RejectTexture=false;
        request();
        Check(renderer.Render(scene)&&device.MipBatches==3&&device.DiscardedMipTargets==2&&resources.TextureLoads==4,
            "A failed mip batch prevented a fresh resident upload");
        request();
        Check(renderer.Render(scene)&&device.MipBatches==3&&resources.TextureLoads==4,
            "A successfully retried mip chain uploaded again");
        Check(resources.UploadQueries==2&&!resources.FileQueries,"Resident resolution used the file-only interface");
        for(bool throwing:{false,true}) {
            resources.Throw=throwing;resources.Decline=!throwing;
            ++resources.Revision;
            const auto loads=resources.TextureLoads,queries=resources.UploadQueries;
            request();
            Check(renderer.Render(scene)&&resources.TextureLoads==loads+1&&resources.UploadQueries==queries+1&&
                !resources.FileQueries,"A declined or throwing extension triggered duplicate resolution");
            if(throwing)Check(renderer.GetLastError().find("Injected upload source exception")!=std::string::npos,
                "Texture source exception lost its diagnostic");
        }
        // Failed compute must end the command without publishing color or
        // treating the partially recorded pyramid as usable on the retry.
        log.ComputeEnabled=true;
        // This fake device has no geometry. Request a pyramid explicitly:
        // an empty receiver layer set must not allocate a light grid.
        scene.ClusterDebug=GRuntime::ClusterDebugView::HiZ;
        const auto cancels=log.Cancelled,submits=device.Submissions;
        log.RejectCompute=true;
        Check(!renderer.Render(scene)&&log.Cancelled==cancels+1&&device.Submissions==submits&&
              log.PassOrder=="D"&&renderer.GetLastError().find("Hi-Z")!=std::string::npos,
              "Failed Hi-Z recording was hidden or submitted");
        rejectRead();
        log.RejectCompute=false;log.PassOrder.clear();
        Check(renderer.Render(scene)&&log.PassOrder=="DXXXXCV"&&renderer.GetStatistics().HiZLevels==4&&
              !renderer.GetStatistics().ClusterLightCount&&renderer.GetStatistics().ClusterLightUploadBytes==64&&
              renderer.GetStatistics().ClusterDispatches==4&&device.Submissions==submits+1,
              "Retry did not rebuild all 16x8 levels before the diagnostic display");
        scene.ClusterDebug=GRuntime::ClusterDebugView::SceneDepth;log.PassOrder.clear();
        Check(renderer.Render(scene)&&log.PassOrder=="DXXXXXCV"&&renderer.GetStatistics().HiZLevels==4&&
              renderer.GetStatistics().ClusterDispatches==5&&!renderer.GetStatistics().ClusterLightUploadBytes,
              "SceneDepth must copy the original prepass without counting the snapshot as a reduced level");
        // Force a changed header on an otherwise idle view. Rejected upload,
        // cancelled compute and failed Submit must all force a full retry.
        auto expectedUploads=log.Uploads;
        const auto header=[&](bool expected,unsigned bytes) {
            Check(renderer.Render(scene)==expected&&renderer.GetStatistics().ClusterLightUploadBytes==bytes,
                  "Unexpected cluster upload result or byte count");
            if(!expected)rejectRead();
        };
        for(unsigned failure=0;failure<3;++failure) {
            scene.Camera.Projection.FarPlane+=1;
            log.Reject=failure==0;log.RejectCompute=failure==1;device.Reject=failure==2;
            header(false,failure?64:0);
            log.Reject=log.RejectCompute=device.Reject=false;
            header(true,64);
            header(true,0);
            expectedUploads+=2;
            Check(log.Uploads==expectedUploads,"Cluster table survived an invalid command or re-uploaded on a cache hit");
        }
        scene.ClusterDebug=GRuntime::ClusterDebugView::None;log.PassOrder.clear();
        Check(renderer.Render(scene)&&log.PassOrder=="DC"&&!renderer.GetStatistics().ClusterDispatches&&
              !renderer.GetStatistics().ClusterLightUploadBytes,
              "Leaving the diagnostic on an empty scene retained compute work");
        CheckGpuTiming(runtime,renderer,device,scene);
        runtime.SetResourceProvider(nullptr);
        CheckMaterialPipelines(runtime);
        std::cout<<"PASS RGBA8 readback gated by successful offscreen submission\n";
        return 0;
    } catch(const std::exception& failure) {
        std::cerr<<"FAIL "<<failure.what()<<'\n';
        return 1;
    }
}
