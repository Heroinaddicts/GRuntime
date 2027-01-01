#include "RuntimeRenderer.h"
#include "RuntimeLightFrustum.h"
#include "RuntimeMainDepth.h"
#include "../../Tools/FrameTiming.h"
#include "Shaders/GeneratedClusterShaders.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

namespace GRuntime {
namespace {
using U4=std::array<std::uint32_t,4>;
constexpr std::uint32_t Tile=16,SliceCount=64;
constexpr std::uint32_t DivideUp(std::uint32_t n,std::uint32_t d){return n/d+std::uint32_t(n%d!=0);}
bool NeedsPrepassSnapshot(ClusterDebugView mode) {
    return mode==ClusterDebugView::SceneDepth||mode==ClusterDebugView::DepthSlice||
        mode==ClusterDebugView::LightCount||mode==ClusterDebugView::LightBudget;
}

// Keep each record a multiple of uint4 on all three shader backends. The first
// record is the view header, so an unlit view needs just one zeroed record.
struct Header {
    U4 Grid;
    Vector4 Depth,Origin;
    U4 Projection;
};
struct Light {
    Vector4 PositionRange,DirectionOuter;
    Color Radiance;
    float Inner;
    // The first light of a mask word also carries the receiver layers on
    // which all its members are unshadowed points. No extra buffer or upload.
    std::uint32_t Mask,Shadow,CommonPointLayers;
};
struct CullUniform {
    Vector4 Axis[4];
    U4 Extent;
};
static_assert(sizeof(Header)==64&&sizeof(Light)==64&&sizeof(CullUniform)==80);

// The header and each compacted light are one complete 64-byte record.
// Compare the exact shader input, including origin, layer and atlas slot.
// Only a successful Submit makes the updated mirror reusable. Both the
// primary and reflected renderer clear it on their failed-command path.
class LightTableChanges {
    struct Span {std::size_t Begin,End;};
    static constexpr std::size_t MaxSpans=32;
    std::array<Span,MaxSpans> _Spans;
    std::size_t _Count=0;
    std::vector<std::uint8_t>& _Bytes;
    const std::size_t _Known;
public:
    LightTableChanges(std::vector<std::uint8_t>& bytes,std::size_t size):_Bytes(bytes),_Known(bytes.size()) {
        // The culling dispatch bounds all reads by the current light count.
        // A temporarily hidden tail can remain valid in the same allocation.
        if(_Known<size)_Bytes.resize(size);
    }
    template<typename Record>
    void Set(std::size_t index,const Record& record) {
        static_assert(sizeof(Record)==64&&std::is_trivially_copyable_v<Record>);
        const auto begin=index*sizeof(Record),end=begin+sizeof(Record);
        auto* dst=_Bytes.data()+begin;
        if(end<=_Known&&!std::memcmp(dst,&record,sizeof(Record)))return;
        std::memcpy(dst,&record,sizeof(Record));
        // Coalesce adjacent records. Cap fragmentation even when alternating
        // lights change, including unchanged bytes in the final span only.
        if(_Count&&(_Spans[_Count-1].End==begin||_Count==MaxSpans))_Spans[_Count-1].End=end;
        else _Spans[_Count++]={begin,end};
    }
    bool Upload(GRHI::ICommandBuffer& command,GRHI::IBuffer& target,std::uint64_t& uploaded) const {
        uploaded=0;
        if(!_Count)return true;
        std::array<GRHI::BufferUpload,MaxSpans> writes;
        std::uint64_t total=0;
        for(std::size_t i=0;i<_Count;++i) {
            const auto [begin,end]=_Spans[i];
            const auto size=end-begin;
            writes[i]={&target,begin,_Bytes.data()+begin,size,begin==0&&end==target.GetSize()};
            total+=size;
        }
        if(!command.UploadBuffers(writes.data(),static_cast<std::uint32_t>(_Count)))return false;
        uploaded=total;
        return true;
    }
};

using namespace EmbeddedShaders;
#define GS_COMPUTE_CODE(Name,Type) {GRHI::ShaderCodeFormat::Type,Name##Type,sizeof(Name##Type),Name##Type##Entry, \
    Name##Samplers,Name##Uniforms,Name##StorageBuffers}
#define GS_COMPUTE(Name) constexpr GRHI::ShaderCode Name##Codes[]={ \
    GS_COMPUTE_CODE(Name,SPIRV),GS_COMPUTE_CODE(Name,MSL),GS_COMPUTE_CODE(Name,DXIL)}
GS_COMPUTE(CopyPrepass);
GS_COMPUTE(FirstHiZ);
GS_COMPUTE(BuildHiZ);
GS_COMPUTE(CullClusters);
#undef GS_COMPUTE
#undef GS_COMPUTE_CODE

struct RenderScope {
    GRHI::ICommandBuffer& Command;
    GRHI::IRenderPass* Pass;
    ~RenderScope(){if(Pass)Command.EndRenderPass(Pass);}
};
struct ComputeScope {
    GRHI::ICommandBuffer& Command;
    GRHI::IComputePass* Pass;
    ~ComputeScope(){if(Pass)Command.EndComputePass(Pass);}
};
}

U4 Renderer::ClusterDraw(const DrawObject& object,bool prepass) {
    return {1u<<object.Layer,prepass?1u:0u,object.ReceiveShadows?1u:0u,0u};
}
void Renderer::BindClusterBuffers(GRHI::IRenderPass& pass) const {
    const auto& c=_Clusters;
    pass.SetFragmentStorageBuffer(0,c.Active?c.Lights.get():c.Empty.get());
    pass.SetFragmentStorageBuffer(1,c.Active?c.Masks.get():c.Empty.get());
}
void Renderer::BindClusterLights(GRHI::IRenderPass& pass,const DrawObject& object,bool prepass,std::uint32_t slot) const {
    BindClusterBuffers(pass);
    const auto flags=ClusterDraw(object,prepass);
    pass.SetFragmentUniform(slot,flags.data(),sizeof(flags));
}

bool Renderer::PrepareClusters(GRHI::ICommandBuffer& command,const FrameView& view,const MeshProjection& projection,
    GRHI::ITexture& depth,const RenderEnvironment::Uniform& environment) {
    auto& c=_Clusters;
    c.Active=false;
    const auto width=depth.GetWidth(),height=depth.GetHeight();
    const bool debug=view.ClusterDebug!=ClusterDebugView::None;
    const bool snapshot=NeedsPrepassSnapshot(view.ClusterDebug);
    if(!snapshot&&c.PrepassSnapshot)c.PrepassSnapshot.reset();
    std::uint32_t receiverLayers=0;
    {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/depth_prepass");
        GRHI::RenderPassDesc desc;
        desc.DepthTarget=depth.GetDepthTargetView();
        desc.DepthLoad=GRHI::LoadOp::Clear;desc.ClearDepth=MainDepth::Clear;
        desc.DepthStore=GRHI::StoreOp::Store;
        RenderScope scope{command,command.BeginRenderPass(desc)};
        if(!scope.Pass)return Fail(DeviceError("Begin scene depth prepass"));
        TagGpuPass(GpuStage::DepthPrepass);
        // Use the exact instance indices and vertex layouts prepared for color.
        // Painted overlays only blend against the already covered base surface.
        for(const auto& batch:_ColorInstanceDraws) {
            const auto& draw=_PreparedDraws[batch.First];
            if(draw.Shader?draw.Shader->Data.Passes.front().Fragment.StorageBufferCount!=0:
               draw.Material->ShadingModel==MaterialShadingModel::Lit)
                receiverLayers|=1u<<draw.Object->Layer;
            if(draw.Transparent||draw.TerrainChannel)continue;
            if(draw.Shader) {
                if(draw.Shader->Data.Passes.size()!=2)continue;
                if(!DrawShaderMaterial(*scope.Pass,*draw.CachedMaterial,*draw.Shader,*draw.Mesh,draw.Material->Shader,
                    draw.Section,*draw.Object,projection,GRHI::TextureFormat::Unknown,true))return false;
            }else if(!DrawBuiltin(*scope.Pass,draw,view,projection,GRHI::TextureFormat::Unknown,_SceneLights,
                environment,nullptr,batch.IndexOffset,batch.Count,true,false,batch.Tinted))return false;
            ++_Statistics.DepthPrepassDrawCalls;
        }
    }
    using Usage=GRHI::BufferUsage;
    constexpr auto limit=std::numeric_limits<std::uint32_t>::max();
    if(_LocalLights.size()>limit)return Fail("Scene local light count exceeds the statistics range");
    _Statistics.LocalLightCount=static_cast<std::uint32_t>(_LocalLights.size());
    // Compact only whole-view exclusions. The fragment still applies each
    // object's layer mask and the GPU owns all tile and depth decisions.
    auto& sources=c.SourceIndices;
    sources.clear();
    receiverLayers&=view.Camera.Projection.CullingMask;
    if(receiverLayers&&!_LocalLights.empty()) {
        const LightFrustum frustum(projection.WorldToClip);
        for(std::size_t i=0;i<_LocalLights.size();++i) {
            const auto& light=_LocalLights[i];
            if((light.CullingMask&receiverLayers)&&frustum.Intersects(light.Position,light.Range))
                sources.push_back(static_cast<std::uint32_t>(i));
        }
    }
    if(sources.empty()&&!debug) {
        if(receiverLayers&&!c.Empty) {
            c.Empty.reset(_Device.CreateBuffer({sizeof(Header),Usage::GraphicsStorageRead}));
            if(!c.Empty)return Fail(DeviceError("Create empty local-light bindings"));
        }
        return true;
    }

    GAMESPROUT_FRAME_SCOPE(Runtime,"render/cluster_lights");
    const auto x=DivideUp(width,Tile),y=DivideUp(height,Tile);
    // Indices in the GPU programs are uint32. Fail before allocation or
    // recording rather than dropping lights or wrapping a buffer address.
    if(sources.size()>=limit/sizeof(Light)||x>65535||y>65535-DivideUp(SliceCount,x))
        return Fail("Cluster light data or view extent exceeds GPU address limits");
    const auto count=std::uint32_t(sources.size()),words=DivideUp(count,32);
    const std::uint64_t maskBytes=(2ull*x*y+SliceCount)*words*sizeof(std::uint32_t);
    constexpr auto depthPairBytes=2*sizeof(std::uint32_t);
    if(maskBytes>limit||std::uint64_t(DivideUp(width,2))*DivideUp(height,2)>limit/depthPairBytes)
        return Fail("Cluster masks or Hi-Z level exceed GPU address limits");
    _Statistics.ClusterTilesX=x;_Statistics.ClusterTilesY=y;
    _Statistics.ClusterDepthSlices=SliceCount;_Statistics.ClusterMaskBytes=maskBytes;

    const auto& lens=view.Camera.Projection;
    const bool ortho=lens.Projection==CameraProjection::Orthographic;
    Mat4 canonical;
    if(!(ortho?TryMakeOrthographic(lens.OrthographicHeight,1,lens.NearPlane,lens.FarPlane,canonical):
         TryMakePerspective(lens.VerticalFovRadians,1,lens.NearPlane,lens.FarPlane,canonical)))
        return Fail("Invalid cluster camera projection");
    // Virtual positive distance is monotonic in reverse depth even for the
    // oblique reflection projection. Clip tests below use the actual rows.
    const double logFar=std::log2(double(lens.FarPlane));
    const double logNear=std::log2(lens.NearPlane>0?double(lens.NearPlane):double(lens.FarPlane)*1e-6);
    const Header header{{x,y,words,Tile},{canonical(2,2),canonical(2,3),float(logNear),float(SliceCount/(logFar-logNear))},
        _Space.GpuOrigin(),{ortho?1u:0u,0,0,0}};
    const auto& source=_PlanarShadowSource?*_PlanarShadowSource:*this;
    const auto ensure=[&](auto& buffer,std::size_t bytes,Usage usage) {
        if(buffer&&buffer->GetSize()>=bytes)return true;
        buffer.reset(_Device.CreateBuffer({bytes,usage,false}));
        return buffer!=nullptr;
    };
    const auto bytes=sizeof(Header)+sizeof(Light)*count;
    if(!c.Lights||c.Lights->GetSize()<bytes)c.LightTable.clear();
    if(!ensure(c.Lights,bytes,Usage::GraphicsStorageRead|Usage::ComputeStorageRead)||
       !ensure(c.Masks,std::max<std::size_t>(4,maskBytes),Usage::GraphicsStorageRead|Usage::ComputeStorageWrite))
        return Fail(DeviceError("Allocate cluster light buffers"));
    LightTableChanges changes(c.LightTable,bytes);
    changes.Set(0,header);
    for(std::uint32_t i=0;i<count;++i) {
        const auto index=sources[i];
        const auto& light=_LocalLights[index];
        std::uint32_t shadow=0;
        for(std::uint32_t j=0;j<source._SpotShadowCount;++j)
            if(source._SpotShadowIndices[j]==index+1){shadow=j+1;break;}
        std::uint32_t commonPointLayers=0;
        if(i%32==0) {
            commonPointLayers=~0u;
            for(auto j=i;j<std::min(count,i+32u)&&commonPointLayers;++j) {
                const auto& member=_LocalLights[sources[j]];
                commonPointLayers&=member.Type==LightType::Point?member.CullingMask:0u;
            }
        }
        const Light record{{light.Position.X,light.Position.Y,light.Position.Z,light.Range},
            {light.Forward.X,light.Forward.Y,light.Forward.Z,light.OuterCosine},
            light.Radiance,light.InnerCosine,light.CullingMask,shadow,commonPointLayers};
        changes.Set(i+1,record);
    }
    if(!changes.Upload(command,*c.Lights,_Statistics.ClusterLightUploadBytes))
        return Fail(DeviceError("Upload cluster lights"));
    _Statistics.ClusterLightCount=count;
    if(!c.Nearest) {
        GRHI::SamplerDesc sampler;
        sampler.MinFilter=sampler.MagFilter=GRHI::FilterMode::Nearest;
        c.Nearest.reset(_Device.CreateSampler(sampler));
    }
    if(!c.First)c.First.reset(_Device.CreateComputePipeline({FirstHiZCodes,3,1,8,8,1}));
    if(!c.Reduce)c.Reduce.reset(_Device.CreateComputePipeline({BuildHiZCodes,3,1,8,8,1}));
    if(count&&!c.Cull)c.Cull.reset(_Device.CreateComputePipeline({CullClustersCodes,3,1,32,1,1}));
    if(!c.Nearest||!c.First||!c.Reduce||(count&&!c.Cull))return Fail(DeviceError("Create clustered compute resources"));

    if(snapshot) {
        const auto pixels=std::uint64_t(width)*height;
        if(pixels>limit/4||DivideUp(width,8)>65535||DivideUp(height,8)>65535)
            return Fail("Diagnostic prepass snapshot exceeds GPU address limits");
        if(!c.CopyPrepass)c.CopyPrepass.reset(_Device.CreateComputePipeline({CopyPrepassCodes,3,1,8,8,1}));
        if(!c.CopyPrepass||!ensure(c.PrepassSnapshot,std::size_t(pixels)*4,Usage::ComputeStorageWrite|Usage::GraphicsStorageRead))
            return Fail(DeviceError("Allocate diagnostic prepass snapshot"));
        GRHI::ComputeStorageBufferBinding output{c.PrepassSnapshot.get(),true};
        ComputeScope scope{command,command.BeginComputePass({&output,1})};
        if(!scope.Pass)return Fail(DeviceError("Begin diagnostic prepass snapshot"));
        TagGpuPass(GpuStage::Diagnostics);
        const U4 size{width,height,width,height};
        scope.Pass->SetPipeline(c.CopyPrepass.get());
        scope.Pass->SetTextureSampler(0,&depth,c.Nearest.get());
        scope.Pass->SetUniform(0,size.data(),sizeof(size));
        scope.Pass->Dispatch(DivideUp(width,8),DivideUp(height,8));
        ++_Statistics.ClusterDispatches;
    }
    std::uint32_t w=width,h=height;
    GRHI::IBuffer* tileDepth=nullptr;
    for(std::size_t i=0;;++i) {
        const auto dw=DivideUp(w,2),dh=DivideUp(h,2);
        if(c.Levels.size()<=i)c.Levels.emplace_back();
        if(!ensure(c.Levels[i],std::size_t(dw)*dh*depthPairBytes,Usage::ComputeStorageRead|Usage::ComputeStorageWrite|Usage::GraphicsStorageRead))
            return Fail(DeviceError("Allocate Hi-Z level"));
        GRHI::ComputeStorageBufferBinding output{c.Levels[i].get(),true};
        ComputeScope scope{command,command.BeginComputePass({&output,1})};
        if(!scope.Pass)return Fail(DeviceError("Begin Hi-Z reduction"));
        TagGpuPass(GpuStage::HiZ);
        scope.Pass->SetPipeline(i?c.Reduce.get():c.First.get());
        if(i)scope.Pass->SetStorageBuffer(0,c.Levels[i-1].get());
        else scope.Pass->SetTextureSampler(0,&depth,c.Nearest.get());
        const U4 size{w,h,dw,dh};
        scope.Pass->SetUniform(0,size.data(),sizeof(size));
        scope.Pass->Dispatch(DivideUp(dw,8),DivideUp(dh,8));
        ++_Statistics.ClusterDispatches;++_Statistics.HiZLevels;
        if(dw==x&&dh==y)tileDepth=c.Levels[i].get();
        w=dw;h=dh;
        if(w==1&&h==1)break;
    }
    if(count) {
        if(!tileDepth)return Fail("Missing cluster tile depth");
        GRHI::ComputeStorageBufferBinding output{c.Masks.get(),true};
        ComputeScope scope{command,command.BeginComputePass({&output,1})};
        if(!scope.Pass)return Fail(DeviceError("Begin light clustering"));
        TagGpuPass(GpuStage::LightCulling);
        scope.Pass->SetPipeline(c.Cull.get());
        scope.Pass->SetStorageBuffer(0,c.Lights.get());
        scope.Pass->SetStorageBuffer(1,tileDepth);
        CullUniform params{};
        const auto& m=projection.WorldToClip;
        for(unsigned i=0;i<4;++i)params.Axis[i]={m(i,0),m(i,1),m(i,2),m(i,3)};
        for(std::uint32_t first=0;first<words;first+=65535) {
            params.Extent={width,height,count,first};
            scope.Pass->SetUniform(0,&params,sizeof(params));
            scope.Pass->Dispatch(x,y+DivideUp(SliceCount,x),std::min(65535u,words-first));
            ++_Statistics.ClusterDispatches;
        }
    }
    c.Active=true;
    if(view.ClusterDebug==ClusterDebugView::Overdraw) {
        constexpr auto format=GRHI::TextureFormat::RGBA16_Float;
        if(!c.Overdraw||c.Overdraw->GetWidth()!=width||c.Overdraw->GetHeight()!=height)
            c.Overdraw.reset(_Device.CreateTexture({width,height,format,GRHI::TextureUsage::ColorTarget|GRHI::TextureUsage::Sampled}));
        if(!c.Overdraw)return Fail(DeviceError("Allocate overdraw diagnostic"));
        GRHI::RenderPassDesc desc;
        // Each surviving fragment squares the destination, independent of its
        // own color and alpha. 127/128 is exactly representable in RGBA16F.
        desc.ColorTarget=c.Overdraw->GetColorTargetView();
        desc.ClearColor={0.9921875f,0.9921875f,0.9921875f,1};
        RenderScope scope{command,command.BeginRenderPass(desc)};
        if(!scope.Pass)return Fail(DeviceError("Begin overdraw diagnostic"));
        TagGpuPass(GpuStage::Diagnostics);
        for(const auto& batch:_ColorInstanceDraws) {
            const auto& draw=_PreparedDraws[batch.First];
            if(draw.Shader) {
                if(!DrawShaderMaterial(*scope.Pass,*draw.CachedMaterial,*draw.Shader,*draw.Mesh,draw.Material->Shader,
                    draw.Section,*draw.Object,projection,format,false,true))return false;
            }else if(!DrawBuiltin(*scope.Pass,draw,view,projection,format,_SceneLights,environment,nullptr,
                batch.IndexOffset,batch.Count,false,true,batch.Tinted))return false;
        }
    }
    return true;
}

bool Renderer::DrawClusterDebug(GRHI::IRenderPass& pass,const FrameView& view,GRHI::ITexture& depth,GRHI::TextureFormat format) {
    auto* pipeline=FullscreenPipeline(PreviewShader::HDRResolveVertex,PreviewShader::ClusterDebugFragment,format,GRHI::TextureFormat::Unknown);
    if(!pipeline)return false;
    const auto level=std::min(view.DebugHiZLevel,_Statistics.HiZLevels-1);
    auto w=depth.GetWidth(),h=depth.GetHeight();
    for(unsigned i=0;i<=level;++i){w=DivideUp(w,2);h=DivideUp(h,2);}
    auto* image=&depth;
    std::uint32_t valid=1;
    if(view.ClusterDebug==ClusterDebugView::Overdraw)image=_Clusters.Overdraw.get();
    if(view.ClusterDebug==ClusterDebugView::ShadowAtlas) {
        if(_ShadowUniform.Info.X>0&&_ShadowAtlas)image=_ShadowAtlas;
        else if(_SpotShadowCount&&_SpotShadowAtlas)image=_SpotShadowAtlas;
        else valid=0;
    }
    const U4 parameters[]={{~0u,1,level+1,std::uint32_t(view.ClusterDebug)},
        {_Statistics.Width,_Statistics.Height,depth.GetWidth(),depth.GetHeight()},
        {w,h,_Statistics.LocalLightCount,valid}};
    pass.SetPipeline(pipeline);
    pass.SetFragmentTextureSampler(0,image,_Clusters.Nearest.get());
    BindClusterBuffers(pass);
    pass.SetFragmentStorageBuffer(2,NeedsPrepassSnapshot(view.ClusterDebug)?
        _Clusters.PrepassSnapshot.get():_Clusters.Levels[level].get());
    pass.SetFragmentUniform(0,parameters,sizeof(parameters));
    pass.Draw(3);
    _Statistics.AppliedClusterDebug=view.ClusterDebug;
    return true;
}
}
