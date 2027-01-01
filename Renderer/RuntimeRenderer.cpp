#include "RuntimeRenderer.h"
#include "RuntimeRenderResourceCache.h"
#include "RuntimeVegetationCoverage.h"
#include "RuntimeMainDepth.h"
#include "GRuntime.h"
#include "GameObject.h"
#include "Scene.h"
#include "Components/MeshComponent.h"
#include "RuntimeMath.h"
#include "RuntimeFrustum.h"
#include "RuntimeEnvironment.h"
#include "../../Tools/FrameTiming.h"
#include <exception>
#include <new>
#include <algorithm>
#include <type_traits>
#if !defined(GAMESPROUT_SERVER_ONLY)
#include "Api/RuntimeSubmissionTiming.h"
#include "RuntimeSubmissionWait.h"
#endif

namespace {
struct CommandScope {
    GRHI::IDevice& Device;
    GRHI::ICommandBuffer* Command=nullptr;
    GRHI::IRenderPass* Pass=nullptr;
    bool AcquiredFrame=false;
    ~CommandScope() {
        if(!Command) return;
        try {
            if(Pass) Command->EndRenderPass(Pass);
            if(AcquiredFrame) Device.Submit(Command);else Device.Cancel(Command);
        } catch(...) {}
    }
};
struct RenderingScope {
    bool& Value;
    explicit RenderingScope(bool& value):Value(value) {Value=true;}
    ~RenderingScope() {Value=false;}
};
struct DebugBufferScope {
    std::vector<GRHI::IBuffer*> Buffers;
    ~DebugBufferScope() {for(auto* buffer:Buffers) delete buffer;}
};
}
namespace GRuntime {
void Renderer::SetGpuTimingEnabled(bool enabled) {
    if(!_Runtime.IsOwnerThread()||_Rendering||_Runtime.IsExecuting()||_Runtime.IsConstructing()||_Runtime.IsShuttingDown())return;
    _GpuTimingRequested=enabled;
    if(!enabled)_GpuTiming.reset();
    else if(!_GpuTiming)_GpuTiming.reset(new(std::nothrow) GpuTimingQueue);
}

GpuTimingState Renderer::PollGpuTiming(GpuFrameTiming& out) {
    out={};
    if(!_Runtime.IsOwnerThread()||_Rendering||_Runtime.IsExecuting()||_Runtime.IsConstructing()||_Runtime.IsShuttingDown())
        return GpuTimingState::Failed;
    if(!_GpuTimingRequested)return GpuTimingState::Disabled;
    return _GpuTiming?_GpuTiming->Poll(out):GpuTimingState::Failed;
}

unsigned Renderer::PrepareSceneSampling(AntiAliasingMode mode,std::uint32_t width,std::uint32_t height,bool preserveDepth) {
    // The supersampled RGBA16F and D32F targets share a 192 MiB budget.
    // Check both dimensions before multiplying, even for an oversized surface.
    constexpr auto sampleBudget=192ull*1024*1024/12;
    constexpr unsigned maxAxis=8192;
    if(mode==AntiAliasingMode::Off||width>maxAxis/2||height>maxAxis||2ull*width*height>sampleBudget)return 0;
    if(preserveDepth&&!_ShadowSampler) {
        // Reuse the nearest sampler for the reverse-Z depth resolve.
        GRHI::SamplerDesc sampler;
        sampler.MinFilter=sampler.MagFilter=GRHI::FilterMode::Nearest;
        _ShadowSampler=_Device.CreateSampler(sampler);
        if(!_ShadowSampler) {
            Diagnostic(DeviceError("Cannot allocate SSAA depth sampler, using native resolution"));
            return 0;
        }
    }
    const unsigned requestedRows=mode==AntiAliasingMode::SSAA4x?2:1;
    for(unsigned rows=requestedRows;rows;--rows) {
        if(2ull*width*height*rows>sampleBudget||height*rows>maxAxis)continue;
        if(!_SupersampledDepth||_SupersampledDepth->GetWidth()!=width*2||_SupersampledDepth->GetHeight()!=height*rows) {
            GRHI::TextureDesc desc;
            desc.Width=width*2;desc.Height=height*rows;
            desc.Format=GRHI::TextureFormat::D32_Float;
            desc.Usage=GRHI::TextureUsage::DepthStencilTarget|GRHI::TextureUsage::Sampled;
            _SupersampledDepth.reset();
            _HDRTarget.reset();
            _SupersampledDepth.reset(_Device.CreateTexture(desc));
            if(!_SupersampledDepth)continue;
        }
        if(HDRTarget(width*2,height*rows))return rows;
    }
    Diagnostic(DeviceError("Cannot allocate SSAA targets, using native resolution"));
    return 0;
}

template<class Timing>
bool Renderer::RenderFrame(const RenderView& source,Timing timing) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/view");
    _HasRenderedCamera=false;_RenderedCamera={};_PixelsReady=false;_LinearCaptureReady=false;
    if(_Rendering || _Runtime.IsExecuting() || _Runtime.IsShuttingDown() || _Runtime.IsConstructing()) return Fail("Runtime Renderer cannot run inside a Runtime callback, construction or another Render");
    _Error.clear();_Statistics={};_VegetationLODStats={};_ShadowRecorded=false;_SpotShadowRecorded=false;_PlanarParameters={};
    if(!_Surface&&!_ColorTarget){_Statistics={};return true;}
    GpuTimingFrame measurement(_GpuTiming.get());
    if constexpr(!std::is_same_v<Timing,std::nullptr_t>) {
        if(!_Runtime.IsOwnerThread())return Fail("Scheduled rendering requires the Runtime owner thread");
        if(!timing.InRange())return Fail("earliestSubmit is more than 100 ms in the future");
    }
    if(source.CaptureLinearColor&&(_Surface||!source.DrawScene))return Fail("Linear capture requires an offscreen 3D render");
    const bool clusterDebug=source.ClusterDebug!=ClusterDebugView::None;
    if(clusterDebug&&(!source.DrawScene||source.CaptureLinearColor||source.ClusterDebug>ClusterDebugView::Overdraw))
        return Fail("Cluster diagnostics require a valid 3D display view");
    if(!IsValidStaticFlags(source.RequiredStaticFlags))return Fail("RenderView mesh static flag filter is invalid");
    if(_Surface&&_ColorTarget)return Fail("Viewport has conflicting render targets");
    if(source.DrawScene||source.DrawUI) {
        auto* scene=_Runtime.Find(source.Scene);
        if(!_Runtime.IsUsable(scene) || scene->SceneOwner!=source.Scene) return Fail("RenderView scene is not a live scene owned by this Runtime");
        if(source.DrawScene&&(!RuntimeMath::IsFinite(source.Camera.View) || !RuntimeMath::IsFinite(source.Camera.Position)))
            return Fail("RenderView camera is nonfinite");
    }
    if(!RuntimeMath::IsFinite(source.ClearColor)) return Fail("RenderView clear color is nonfinite");
    RenderingScope rendering(_Rendering);
    RuntimeOperation operation(_Runtime);
    try {
        if(source.DrawScene)SetRenderSpace(RenderSpace::Near(source.Camera.Position));
        const FrameView view(source,_Space);
        if(view.DrawScene||view.DrawUI) SyncRevision();
        if(view.DrawScene&&!Initialize()) return false;
        // 缓冲在Command提交/取消后释放；异常退出也保持这一顺序。
        DebugBufferScope debugBuffers;
        // Holds both pending writes and prior shapes across a structural refresh.
        std::optional<MorphSubmission> morphs;
        _MorphSubmission=&morphs;
        struct ClearSubmission {std::optional<MorphSubmission>*& Value; ~ClearSubmission(){Value=nullptr;}} detach{_MorphSubmission};
        CommandScope command{_Device};command.Command=_Device.AcquireCommandBuffer();
        if(!command.Command) return Fail(DeviceError("Acquire Runtime render command"));
        GRHI::ColorTargetView target;
        GRHI::TextureFormat format=GRHI::TextureFormat::Unknown;
        std::uint32_t width=0,height=0;
        if(_Surface) {
            GRHI::SurfaceFrame frame;
            const auto result=view.WaitForSurface ? _Surface->AcquireFrame(command.Command,frame)
                : _Surface->TryAcquireFrame(command.Command,frame);
            if(result==GRHI::AcquireFrameResult::Unavailable) {
                const bool cancelled=_Device.Cancel(command.Command);
                if(cancelled) command.Command=nullptr;
                _Statistics={};
                if(cancelled)measurement.Skip();
                return cancelled?true:Fail(DeviceError("Cancel unavailable Runtime view"));
            }
            if(result!=GRHI::AcquireFrameResult::Ready) return Fail(DeviceError("Acquire Runtime surface frame"));
            command.AcquiredFrame=true;target=frame.ColorTarget;width=frame.Width;height=frame.Height;format=frame.Format;
        } else {
            target=_ColorTarget->GetColorTargetView();width=_ColorTarget->GetWidth();height=_ColorTarget->GetHeight();format=_ColorTarget->GetFormat();
        }
        if(!width || !height || !target.Token) return Fail("Runtime render target has no valid color view or pixel extent");
        ++_Frame;
        if(_GpuTiming)_GpuTiming->Begin(*command.Command,_Frame,width,height);
        if(!_InstanceFrameSubmitted)InvalidateInstanceUploads();
        _InstanceFrameSubmitted=false;
        MeshProjection meshProjection;
        const auto& viewProjection=meshProjection.WorldToClip;
        GRHI::ITexture* depth=nullptr;
        if(view.DrawScene) {
            Mat4 projection;
            const float aspect=float(width)/float(height);
            bool valid=false;
            if(view.Camera.Projection.Projection==CameraProjection::Perspective) valid=TryMakePerspective(view.Camera.Projection.VerticalFovRadians,aspect,
                view.Camera.Projection.NearPlane,view.Camera.Projection.FarPlane,projection);
            else if(view.Camera.Projection.Projection==CameraProjection::Orthographic) valid=TryMakeOrthographic(view.Camera.Projection.OrthographicHeight,aspect,
                view.Camera.Projection.NearPlane,view.Camera.Projection.FarPlane,projection);
            meshProjection=MeshProjection(projection,view.Camera,source.Camera);
            if(!valid || !RuntimeMath::IsFinite(viewProjection)) return Fail("Invalid explicit RenderView camera projection");
            depth=DepthTarget(width,height);if(!depth) return false;
        }
        std::vector<DebugBatch> debugBatches;
        if(view.DrawScene && !PrepareDebug(view.DebugDraw,debugBatches)) return false;
        if(view.DrawScene) {
            if(_ResourceCache.Preloads) {
                if(!_Runtime.IsOwnerThread())return Fail("Render preload requires the Runtime owner thread");
                PrepareRenderPreloads(view.EnableTexturePrefetch);
            }
            GAMESPROUT_FRAME_SCOPE(Runtime, "render/extract_scene");
            if(!Extract(view,_SceneObjects))return false;
            ApplyMeshPreviews(view.MeshPreviews);
        }
        auto& lights=_SceneLights;
        if(view.DrawScene&&!ExtractLights(view.Scene,lights))return false;
        _ShaderFrame={};
        _ShaderFrame.Time=_Runtime.GetShaderTime();
        const auto wind=VegetationCoverage::Wind(_VegetationEffects,_ShaderFrame.Time.X);
        if(!_VegetationCells.empty()&&(wind.X!=_VegetationWind.X||wind.Y!=_VegetationWind.Y||wind.Z!=_VegetationWind.Z)) {
            _ShadowValid=false;
            _SpotShadowValid=false;
        }
        _VegetationWind=wind;
        if(view.DrawScene&&!_VegetationCells.empty()&&wind.W>0&&!_VegetationEffects.UseFixedTime&&_VegetationEffects.WindSpeed>0)
            _Statistics.RequiresContinuousRendering=true;
        _ShaderFrame.CameraPosition={float(source.Camera.Position.X),float(source.Camera.Position.Y),float(source.Camera.Position.Z),1};
        RenderEnvironment::Uniform environment{};
        const auto* settings=view.DrawScene?&view.Scene->GetEnvironmentLighting():nullptr;
        const auto* sky=settings?Environment(settings->SkyEnvironment):nullptr;
        const EnvironmentGPU* reflections=nullptr;
        if(settings) {
            if(!RenderEnvironment::Prepare(*settings,environment,sky?&sky->DiffuseSH:nullptr,sky?sky->SpecularMaxLOD:0))
                Diagnostic("Scene environment radiance is invalid or exceeds finite shader precision; environment lighting disabled for this frame");
            else if(sky&&settings->ReflectionIntensity>0)reflections=sky;
            PrepareWeatherView(view,environment);
        }
        if(view.DrawScene) {
            GAMESPROUT_FRAME_SCOPE(Runtime, "render/prepare_scene");
            _IndirectLightingAtlas=nullptr;
            if(view.EnableBakedIndirectLighting)PrepareIndirectLighting(*settings,environment);
            BeginTexturePrefetchFrame(view.EnableTexturePrefetch);
            {
                GAMESPROUT_FRAME_SCOPE(Runtime, "render/prepare_draws");
                PrepareDraws(view,viewProjection);
            }
            if(_AnimatedShadowShader) {_ShadowValid=false;_SpotShadowValid=false;}
            PrepareReflectionProbes(view,*settings);
            {
                GAMESPROUT_FRAME_SCOPE(Runtime, "render/prepare_instances");
                if(!PrepareColorInstances(*command.Command,view))return false;
            }
            {
                GAMESPROUT_FRAME_SCOPE(Runtime, "render/record_shadows");
                if(!RenderShadows(*command.Command,view,float(width)/height))return false;
            }
            {
                GAMESPROUT_FRAME_SCOPE(Runtime, "render/record_planar");
                // A reflected view builds the shared spot atlas after both
                // receiver queues are known, before drawing the reflection.
                if(!RenderPlanarReflection(*command.Command,view,width,height,environment,sky,reflections))return false;
            }
            if(_PlanarParameters.X==0&&!RenderSpotShadows(*command.Command,view))return false;
            EndTexturePrefetchFrame();
            for(auto* buffer:{_InstanceTransformsBuffer,_SingleInstanceIndicesBuffer,_SkinPaletteOffsetsBuffer,_SkinPaletteBuffer,
                _ColorInstances.Buffer,_StaticShadowInstances.Buffer,_DynamicShadowInstances.Buffer,_SpotShadowInstances.Buffer})
                if(buffer)_Statistics.ResidentInstanceBytes+=buffer->GetSize();
        }
        if(view.DrawUI&&!PrepareUI(*view.Scene,width,height,view.UIPreviewObjectID,view.UIScreenPreviewLayoutSize))return false;
        GRHI::RenderPassDesc pass;
        // Only depth-tested overlays consume scene depth after resolve.
        const bool preserveDepth=std::any_of(debugBatches.begin(),debugBatches.end(),
            [](const DebugBatch& batch){return batch.DepthTest;});
        // Linear captures expose the scene attachment at the requested native size.
        const auto mode=settings&&!view.CaptureLinearColor?_Runtime.GetProjectSettings().AntiAliasing:AntiAliasingMode::Off;
        _SceneSampleRows=PrepareSceneSampling(mode,width,height,preserveDepth);
        if(!_SceneSampleRows)_SupersampledDepth.reset();
        const bool hdr=settings&&(settings->HDREnabled||view.CaptureLinearColor||_SceneSampleRows);
        auto sceneFormat=format;
        pass.ColorTarget=target;
        if(hdr) {
            auto* hdrTarget=_SceneSampleRows?_HDRTarget.get():HDRTarget(width,height);
            if(!hdrTarget)return Fail(DeviceError("Allocate Runtime HDR scene color"));
            sceneFormat=hdrTarget->GetFormat();pass.ColorTarget=hdrTarget->GetColorTargetView();
            if(preserveDepth)pass.DepthStore=GRHI::StoreOp::Store;
        } else _HDRTarget.reset();
        pass.ClearColor={view.ClearColor.R,view.ClearColor.G,view.ClearColor.B,view.ClearColor.A};
        if(depth){pass.DepthTarget=depth->GetDepthTargetView();pass.DepthLoad=GRHI::LoadOp::Clear;pass.ClearDepth=MainDepth::Clear;}
        if(_SceneSampleRows) {
            pass.DepthTarget=_SupersampledDepth->GetDepthTargetView();
            _PlanarParameters.Y*=.5f;
            _PlanarParameters.Z/=float(_SceneSampleRows);
        }
        auto* sceneDepth=_SceneSampleRows?_SupersampledDepth.get():depth;
        if(view.DrawScene) {
            if(!PrepareClusters(*command.Command,view,meshProjection,*sceneDepth,environment))return false;
            pass.DepthLoad=GRHI::LoadOp::Load;
            if(clusterDebug)pass.DepthStore=GRHI::StoreOp::Store;
        }
        // Record dynamic vertices outside a pass. The overlay itself still
        // draws last, after HDR resolve, world debug geometry and scene UI.
        if(view.UIScreenDebugDraw&&!view.UIScreenDebugDraw->Triangles.empty()) {
            GAMESPROUT_FRAME_SCOPE(Runtime,"render/prepare_screen_overlay");
            if(!PrepareUIScreenDebug(*command.Command,{float(width),float(height)},*view.UIScreenDebugDraw))return false;
        } else _ScreenGeometry.reset();
        command.Pass=command.Command->BeginRenderPass(pass);
        if(!command.Pass) return Fail(DeviceError("Begin Runtime depth/color pass"));
        TagGpuPass(view.DrawScene?GpuStage::Forward:GpuStage::Display);
        _Statistics.Width=width;_Statistics.Height=height;
        if(view.DrawScene&&!DrawSky(*command.Pass,view,sceneFormat,float(width)/float(height),lights,sky))return false;
        // Reference grid vertices are fixed world coordinates, not relative to the current render tile.
        if(view.DrawScene && view.DrawGrid &&
           !DrawGrid(*command.Pass,RenderSpace::GpuMatrix(meshProjection.AbsoluteWorldToClip),sceneFormat)) return false;
        if(view.DrawScene) {
            GAMESPROUT_FRAME_SCOPE(Runtime, "render/record_scene_draws");
            if(!DrawPrepared(*command.Pass,_PreparedDraws,view,meshProjection,sceneFormat,lights,environment,reflections))return false;
            if(!DrawWeatherLightning(*command.Pass,view,viewProjection,sceneFormat))return false;
        }
        const auto depthFormat=depth&&!clusterDebug?depth->GetFormat():GRHI::TextureFormat::Unknown;
        if(clusterDebug) {
            command.Command->EndRenderPass(command.Pass);command.Pass=nullptr;
            GRHI::RenderPassDesc display;
            display.ColorTarget=target;display.Load=GRHI::LoadOp::DontCare;
            command.Pass=command.Command->BeginRenderPass(display);
            if(!command.Pass)return Fail(DeviceError("Begin cluster diagnostics"));
            TagGpuPass(GpuStage::Diagnostics);
            if(!DrawClusterDebug(*command.Pass,view,*sceneDepth,format))return false;
        } else if(hdr) {
            command.Command->EndRenderPass(command.Pass);command.Pass=nullptr;
            GRHI::RenderPassDesc display;
            display.ColorTarget=target;display.Load=GRHI::LoadOp::DontCare;
            display.DepthTarget=depth->GetDepthTargetView();
            display.DepthLoad=preserveDepth&&!_SceneSampleRows?GRHI::LoadOp::Load:GRHI::LoadOp::DontCare;
            command.Pass=command.Command->BeginRenderPass(display);
            if(!command.Pass)return Fail(DeviceError("Begin Runtime HDR resolve pass"));
            TagGpuPass(GpuStage::Display);
            if(!ResolveHDR(*command.Pass,format,depthFormat,*settings,preserveDepth))return false;
        }
        if(view.DrawScene&&!clusterDebug&&!DrawDebug(*command.Pass,viewProjection,format,debugBatches,debugBuffers.Buffers))return false;
        if(view.DrawUI&&!DrawUI(*command.Pass,format,depthFormat)) return false;
        if(_ScreenGeometry&&!DrawUIScreenDebug(*command.Pass,format,depthFormat))return false;
        command.Command->EndRenderPass(command.Pass);command.Pass=nullptr;
        // Only the normal submission is scheduled. On error CommandScope must
        // release an acquired surface immediately, without inheriting a wait.
        if constexpr(!std::is_same_v<Timing,std::nullptr_t>) {
            if(command.AcquiredFrame)timing.Wait();
        }
        auto* submitted=command.Command;command.Command=nullptr;
        if(!_Device.Submit(submitted)) return Fail(DeviceError("Submit Runtime view"));
        if(morphs)morphs->Submitted=true;
        measurement.Submitted();
        GAMESPROUT_FRAME_COUNT(Runtime, "render/width_px", width);
        GAMESPROUT_FRAME_COUNT(Runtime, "render/height_px", height);
        GAMESPROUT_FRAME_COUNT(Runtime, "render/draw_calls", _Statistics.DrawCalls);
        GAMESPROUT_FRAME_COUNT(Runtime, "render/triangles", _Statistics.Triangles);
        GAMESPROUT_FRAME_COUNT(Runtime, "render/skin_upload_bytes", _Statistics.InstanceSkinPaletteUploadBytes);
        GAMESPROUT_FRAME_COUNT(Runtime, "render/transform_upload_bytes", _Statistics.InstanceTransformUploadBytes);
        GAMESPROUT_FRAME_COUNT(Runtime, "render/planar_draw_calls", _Statistics.PlanarReflectionDrawCalls);
        _InstanceFrameSubmitted=true;
        if(_ScreenGeometry)_ScreenGeometry->Submitted=true;
        if(_PlanarCapture&&_PlanarParameters.X>0)_PlanarCapture->_InstanceFrameSubmitted=true;
        _PixelsReady=_ColorTarget!=nullptr;
        _LinearCaptureReady=view.CaptureLinearColor;
        // A recorded atlas is reusable only after the whole command is submitted.
        // A later color-pass error/cancel must not cache an unexecuted depth pass.
        if(_ShadowRecorded)_ShadowValid=true;
        if(_SpotShadowRecorded)_SpotShadowValid=true;
        if(view.DrawScene){
            _RenderedCamera={source.Camera,meshProjection.AbsoluteWorldToClip,width,height,view.Scene->GetInstanceID(),meshProjection.RelativeWorldToClip};
            _HasRenderedCamera=true;
        }
        return true;
    } catch(const std::exception& exception) {return Fail(std::string("Runtime Renderer: ")+exception.what());}
    catch(...) {return Fail("Unexpected Runtime Renderer failure");}
}
bool Renderer::Render(const RenderView& source) {
    return RenderFrame(source,nullptr);
}

#if !defined(GAMESPROUT_SERVER_ONLY)
namespace {
class WindowRenderer final : public Renderer,public IRuntimeSubmissionTiming {
    SubmissionTimer _Timer;
public:
    using Renderer::Renderer;
    bool RenderScheduled(const RenderView& view,std::chrono::steady_clock::time_point earliestSubmit) override {
        return RenderFrame(view,WindowSubmission{_Timer,earliestSubmit});
    }
};
}
#endif
Renderer* Renderer::CreateWindowRenderer(Runtime& runtime,GRHI::IDevice& device,
    IRuntimeResourceProvider& resources,GRHI::ISurface* surface) {
#if defined(GAMESPROUT_SERVER_ONLY)
    auto* renderer=new Renderer(runtime,device,resources);
#else
    auto* renderer=new WindowRenderer(runtime,device,resources);
#endif
    renderer->_Surface=surface;
    return renderer;
}
bool Renderer::GetRenderedCamera(RenderedCamera& camera) const {
    camera=_HasRenderedCamera?_RenderedCamera:RenderedCamera{};return _HasRenderedCamera;
}
}
