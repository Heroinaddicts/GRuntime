#include "RuntimeRenderer.h"
#include "Api/RuntimeSurfaceBinding.h"
#include "RuntimeRenderResourceCache.h"
#include "GRuntime.h"
#include "RuntimeTextureUpload.h"
#include "RuntimeRenderWorkers.h"
#include "RuntimeSkinIndexing.h"
#include "RuntimeVegetationLOD.h"
#include "RuntimeVegetationCoverage.h"
#include "../Api/Internal/PreparedTextureLayout.h"
#include "RuntimeMath.h"
#include "Resources/BuiltinMeshes.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <cmath>
#include <bit>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <exception>

namespace {
bool Attribute(std::uint32_t stride,std::int64_t offset,std::uint32_t size) {
    return offset>=0 && static_cast<std::uint64_t>(offset)+size<=stride && offset%4==0;
}
std::uint32_t Read32(const std::uint8_t* bytes) {
    return std::uint32_t(bytes[0])|(std::uint32_t(bytes[1])<<8)|(std::uint32_t(bytes[2])<<16)|(std::uint32_t(bytes[3])<<24);
}
bool ValidateMesh(GRuntime::MeshRenderData& data,std::uint8_t& terrainChannels,std::string& error) {
    // Reject unsupported GRHI vertex bindings before uploading a mesh shared by multiple passes.
    if (!data.VertexStride) {error="Mesh vertex stride must be nonzero";return false;}
    if (data.VertexStride>2048) {
        error="Mesh vertex stride "+std::to_string(data.VertexStride)+" exceeds 2048 bytes";return false;
    }
    if (data.VertexStride%4) {
        error="Mesh vertex stride "+std::to_string(data.VertexStride)+" is not 4-byte aligned";return false;
    }
    if (!data.VertexCount || !data.IndexCount || data.IndexCount%3 || data.Bytes.size()>512u*1024u*1024u ||
        !Attribute(data.VertexStride,data.PositionOffset,12) || !Attribute(data.VertexStride,data.NormalOffset,12) ||
        (data.TangentOffset!=-1 && !Attribute(data.VertexStride,data.TangentOffset,16)) ||
        (data.ColorOffset!=-1 && !Attribute(data.VertexStride,data.ColorOffset,16)) ||
        (data.UVOffset!=-1 && !Attribute(data.VertexStride,data.UVOffset,8)) ||
        (data.BoneIndicesOffset!=-1 && !Attribute(data.VertexStride,data.BoneIndicesOffset,16)) ||
        (data.BoneWeightsOffset!=-1 && !Attribute(data.VertexStride,data.BoneWeightsOffset,16)) ||
        ((data.BoneIndicesOffset<0)!=(data.BoneWeightsOffset<0)) ||
        (!data.Bones.empty() && data.BoneIndicesOffset<0) ||
        data.IndexOffset%4 || std::uint64_t(data.VertexCount)*data.VertexStride>data.IndexOffset ||
        data.IndexOffset>data.Bytes.size() || std::uint64_t(data.IndexCount)*4>data.Bytes.size()-data.IndexOffset) {
        error="Invalid prepared mesh byte layout, counts or offsets";return false;
    }
    const auto& layers=data.TerrainMaterials;
    if(layers.size()>5 || (!layers.empty() && data.BoneIndicesOffset>=0) ||
       (layers.size()>1 && data.ColorOffset<0) ||
       std::any_of(layers.begin(),layers.end(),[](const auto& layer){return layer.Guid.empty()!=(layer.LocalID==0);})) {
        error="Invalid terrain material references or weight layout";return false;
    }
    for(const auto& bone:data.Bones) if(bone.NodePath.empty() || !GRuntime::RuntimeMath::IsFinite(bone.InverseBindMatrix)) {
        error="Invalid prepared mesh bone path or inverse bind matrix";return false;
    }
    if(data.BoneIndicesOffset>=0) for(std::uint32_t vertex=0;vertex<data.VertexCount;++vertex) {
        const auto* indices=data.Bytes.data()+std::uint64_t(vertex)*data.VertexStride+data.BoneIndicesOffset;
        const auto* weights=data.Bytes.data()+std::uint64_t(vertex)*data.VertexStride+data.BoneWeightsOffset;
        double total=0;
        for(std::size_t influence=0;influence<4;++influence) {
            const auto bone=Read32(indices+influence*4);
            const float weight=std::bit_cast<float>(Read32(weights+influence*4));
            if(!std::isfinite(weight) || weight<0 || weight>1 ||
               (!data.Bones.empty() && bone>=data.Bones.size()) ||
               (data.Bones.empty() && (bone!=0 || weight!=0))) {
                error="Invalid prepared mesh bone index or weight";return false;
            }
            total+=weight;
        }
        if(!data.Bones.empty() && std::fabs(total-1.0)>0.001) {
            error="Prepared skin weights must be normalized and bind every vertex";return false;
        }
    }
    for (std::uint32_t index=0;index<data.IndexCount;++index) {
        const auto* bytes=data.Bytes.data()+data.IndexOffset+std::uint64_t(index)*4;
        const auto value=Read32(bytes);
        if (value>=data.VertexCount) {error="Prepared mesh index exceeds vertex count";return false;}
    }
    const std::int64_t offsets[]={data.PositionOffset,data.NormalOffset,data.ColorOffset,data.UVOffset};
    const int dimensions[]={3,3,4,2};
    for(std::uint32_t vertex=0;vertex<data.VertexCount;++vertex) for(int attribute=0;attribute<4;++attribute) {
        if(offsets[attribute]<0) continue;
        const auto* start=data.Bytes.data()+std::uint64_t(vertex)*data.VertexStride+offsets[attribute];
        if(attribute==2 && !layers.empty()) {
            std::array<float,4> weights;
            for(std::size_t channel=0;channel<weights.size();++channel) {
                weights[channel]=std::bit_cast<float>(Read32(start+channel*4));
                if(weights[channel]>0)terrainChannels|=std::uint8_t(1u<<channel);
            }
            if(!GRuntime::IsValidTerrainMaterialWeights(weights,layers.size()-1)) {
                error="Invalid terrain material weights";return false;
            }
            continue;
        }
        for(int component=0;component<dimensions[attribute];++component) if(!std::isfinite(std::bit_cast<float>(Read32(start+component*4)))) {
            error="Prepared mesh contains nonfinite vertex attributes";return false;
        }
    }
    if(!GRuntime::RuntimeMath::IsFinite(data.LocalBounds.Center) || !GRuntime::RuntimeMath::IsFinite(data.LocalBounds.Extents) ||
       data.LocalBounds.Extents.X<0 || data.LocalBounds.Extents.Y<0 || data.LocalBounds.Extents.Z<0) {error="Invalid prepared mesh local bounds";return false;}
    if (data.Sections.empty()) data.Sections.push_back({0,data.IndexCount,0});
    for (const auto& section:data.Sections) if (section.FirstIndex%3 || section.IndexCount%3 ||
        section.FirstIndex>data.IndexCount || section.IndexCount>data.IndexCount-section.FirstIndex) {
        error="Prepared mesh section exceeds index data";return false;
    }
    return true;
}
}
namespace GRuntime {
namespace {
constexpr std::uint32_t VertexCacheSize = 24;

std::uint32_t CountVertexCacheMisses(std::span<const std::uint32_t> indices,
        std::vector<std::uint32_t>& cache) {
    std::fill(cache.begin(),cache.end(),0);
    std::uint32_t next=VertexCacheSize+1;
    for(const auto index:indices)
        if(next-cache[index]>VertexCacheSize)cache[index]=next++;
    return next-(VertexCacheSize+1);
}

bool OrderSkinSection(std::span<std::uint32_t> section, std::uint32_t vertexCount) {
    if(section.size()<6)return false;

    // Build the triangle fan of each remapped vertex. Emit neighboring
    // triangles while the shared vertices are still in the post-transform cache.
    std::vector<std::uint32_t> offsets(std::size_t(vertexCount)+1);
    for(const auto index:section)++offsets[index+1];
    std::partial_sum(offsets.begin(),offsets.end(),offsets.begin());
    std::vector<std::uint32_t> live(offsets.begin(),offsets.end()-1);
    std::vector<std::uint32_t> adjacent(section.size());
    for(std::uint32_t index=0;index<section.size();++index)
        adjacent[live[section[index]]++]=index/3;
    for(std::uint32_t vertex=0;vertex<vertexCount;++vertex)
        live[vertex]-=offsets[vertex];

    std::vector<unsigned char> placed(section.size()/3);
    std::vector<std::uint32_t> cache(vertexCount);
    std::vector<std::uint32_t> ordered,pending;
    ordered.reserve(section.size());
    pending.reserve(section.size());
    constexpr auto missing=std::numeric_limits<std::uint32_t>::max();
    auto vertex=section.front();
    std::size_t scan=0;
    std::uint32_t next=VertexCacheSize+1;
    while(ordered.size()<section.size()) {
        const auto first=pending.size();
        for(auto index=offsets[vertex];index<offsets[vertex+1];++index) {
            const auto triangle=adjacent[index];
            if(placed[triangle])continue;
            placed[triangle]=1;
            for(const auto corner:section.subspan(std::size_t(triangle)*3,3)) {
                ordered.push_back(corner);
                pending.push_back(corner);
                --live[corner];
                if(next-cache[corner]>VertexCacheSize)cache[corner]=next++;
            }
        }
        if(ordered.size()==section.size())break;

        vertex=missing;
        std::uint32_t best=0;
        for(std::size_t offset=first;offset<pending.size();++offset) {
            const auto candidate=pending[offset];
            if(!live[candidate])continue;
            const auto age=next-cache[candidate];
            // Prefer a live fan that can reuse a vertex before its eviction.
            const auto rank=age+2*live[candidate]<=VertexCacheSize?age:0;
            if(vertex==missing||rank>best){vertex=candidate;best=rank;}
        }
        while(vertex==missing&&!pending.empty()) {
            const auto candidate=pending.back();
            pending.pop_back();
            if(live[candidate])vertex=candidate;
        }
        if(vertex==missing) {
            while(!live[section[scan]])++scan;
            vertex=section[scan];
        }
    }
    const auto reorderedMisses=next-(VertexCacheSize+1);
    if(reorderedMisses>=CountVertexCacheMisses(section,cache))return false;
    std::copy(ordered.begin(),ordered.end(),section.begin());
    return true;
}

std::vector<std::uint32_t> OrderSkinIndices(const MeshRenderData& mesh,
        const std::vector<std::uint32_t>& indices) {
    auto sections=mesh.Sections;
    std::sort(sections.begin(),sections.end(),[](const auto& a,const auto& b){return a.FirstIndex<b.FirstIndex;});
    std::uint32_t end=0;
    for(const auto& section:sections) {
        // Two overlapping ranges represent different draws over the same
        // indices. Preserve their shared source order.
        if(section.FirstIndex<end)return {};
        end=section.FirstIndex+section.IndexCount;
    }
    auto ordered=indices;
    bool changed=false;
    for(const auto& section:sections)
        changed|=OrderSkinSection(std::span(ordered).subspan(section.FirstIndex,section.IndexCount),mesh.VertexCount);
    if(!changed)ordered.clear();
    return ordered;
}

std::unique_ptr<GRHI::IBuffer> UploadSkinIndices(GRHI::IDevice& device,
        const std::vector<std::uint32_t>& indices) {
    GRHI::BufferDesc description;
    description.Size=indices.size()*sizeof(std::uint32_t);
    description.Usage=GRHI::BufferUsage::Index;
    const GRHI::BufferInitialData initial{indices.data(),description.Size};
    return std::unique_ptr<GRHI::IBuffer>(device.CreateBuffer(description,&initial));
}

struct SkinIndexStream {
    std::vector<std::uint32_t> Remapped,Ordered;
    std::exception_ptr Failure;
};

struct SkinIndexBuild {
    const MeshRenderData& Mesh;
    const std::vector<std::uint32_t>& Input;
    SkinIndexStream Streams[2]{};

    static void Generate(void* context,std::size_t first,std::size_t end) noexcept {
        auto& build=*static_cast<SkinIndexBuild*>(context);
        for(auto index=first;index<end;++index) {
            auto& stream=build.Streams[index];
            try {
                stream.Remapped=index==0?SkinIndexing::Remap<false>(build.Mesh,build.Input)
                                        :SkinIndexing::Remap<true>(build.Mesh,build.Input);
                stream.Ordered=OrderSkinIndices(build.Mesh,stream.Remapped.empty()?build.Input:stream.Remapped);
            } catch(...) {
                stream.Failure=std::current_exception();
            }
        }
    }
};

std::unique_ptr<GRHI::IBuffer> UploadSkinStream(GRHI::IDevice& device,const SkinIndexStream& stream,
        std::unique_ptr<GRHI::IBuffer>* orderedColor=nullptr) {
    if(stream.Failure)std::rethrow_exception(stream.Failure);
    if(!stream.Ordered.empty()) {
        auto buffer=UploadSkinIndices(device,stream.Ordered);
        if(!orderedColor&&buffer)return buffer;
        if(orderedColor)*orderedColor=std::move(buffer);
    }
    return stream.Remapped.empty()?nullptr:UploadSkinIndices(device,stream.Remapped);
}

GRHI::SamplerDesc ToGRHISampler(const SamplerSettings& settings) {
    GRHI::SamplerDesc result;
    result.MinFilter=settings.MinFilter==TextureFilter::Nearest?GRHI::FilterMode::Nearest:GRHI::FilterMode::Linear;
    result.MagFilter=settings.MagFilter==TextureFilter::Nearest?GRHI::FilterMode::Nearest:GRHI::FilterMode::Linear;
    const auto address=[](TextureAddressMode mode){switch(mode){case TextureAddressMode::Repeat:return GRHI::AddressMode::Repeat;case TextureAddressMode::ClampToEdge:return GRHI::AddressMode::ClampToEdge;case TextureAddressMode::MirroredRepeat:return GRHI::AddressMode::MirroredRepeat;}return GRHI::AddressMode::ClampToEdge;};
    result.MipFilter=settings.MipFilter==TextureFilter::Nearest?GRHI::FilterMode::Nearest:GRHI::FilterMode::Linear;
    result.MaxAnisotropy=settings.MaxAnisotropy;
    result.AddressU=address(settings.AddressU);result.AddressV=address(settings.AddressV);return result;
}
}

Renderer::Renderer(Runtime& runtime,GRHI::IDevice& device,IRuntimeResourceProvider& resources)
    :_Runtime(runtime),_Device(device),_Resources(resources),
     _ResourceLease(runtime,device,resources),_ResourceCache(_ResourceLease.Get()),
     _Meshes(_ResourceCache.Meshes),_Textures(_ResourceCache.Textures),_Materials(_ResourceCache.Materials),
     _UserShaders(_ResourceCache.UserShaders),_ShaderPipelines(_ResourceCache.ShaderPipelines),_Pipelines(_ResourceCache.Pipelines),
     _Shaders(_ResourceCache.Shaders),_White(_ResourceCache.White),_DefaultSampler(_ResourceCache.DefaultSampler),
     _Grid(_ResourceCache.Grid),_GridVertices(_ResourceCache.GridVertices) {}
Renderer::~Renderer() {
    _GpuTiming.reset();
    if(_HasPrefetchLease)BeginTexturePrefetchFrame(false);
    _Clusters={};
    ClearResources();
    for(auto& entry:_Depths) delete entry.second.Texture;
    delete _ShadowAtlas;delete _DynamicShadowAtlas;delete _SpotShadowAtlas;delete _ShadowSampler;
    delete _ShadowRepairVertices;
    for(auto& entry:_UIPipelines)delete entry.second;
    delete _UIVertex;delete _UIFragment;delete _UIFallbackAtlas;
    delete _ColorTarget;
    if(_Surface){_Surface->Release();delete _Surface;}
}
void Renderer::ClearResources() {
    _HasMorphs=false;
    _PlantPackets={};
    ClearUIDraws();
    _ShadowValid=false;_ShadowUniform.Info={};_StaticShadowCasters.clear();_PrimaryShadowCasterBounds.clear();
    _SpotShadowValid=false;_SpotShadowCount=0;
    for(auto& casters:_SpotShadowCasters)casters.clear();
    _StaticShadowTransformObjects.clear();
    _StaticShadowCandidates.clear();_StaticShadowBounds.clear();_DynamicShadowObjects.clear();
    _PreparedDraws.clear();_SceneObjects.clear();_SceneObjectIndices.clear();_SceneLights.clear();_LightObjectIDs.clear();_LightTransformSources.clear();
    _MeshPreviews.clear();
    _VegetationCells.clear();
    _LocalLights.clear();
    _VisibleDrawScratch.clear();_OpaqueDrawOrder.clear();
    _VisibleOpaqueSlots.clear();_VisibleTransparentSlots.clear();_OpaqueDrawOrderKnown=false;
    _SkinnedDraws.clear();
    _SortedMeshCount=0;_SortedMaterialCount=0;
    _ObjectSnapshotKnown=false;_LightSnapshotKnown=false;
    _PreparedKnown=false;_PreparedDiagnostic.clear();
    _ExtractionDiagnostic.clear();_LightDiagnostic.clear();
    ClearInstanceBuffers();
    _ColliderMeshes.clear();
    _OutlinedMesh=nullptr;_OutlineEdges.clear();
}
void Renderer::SyncRevision() {
    _ResourceCache.Synchronize();
    if(_ResourceGeneration!=_ResourceCache.Generation) {
        // A sibling viewport may already have released the previous shared
        // generation. Discard every local borrowed address before looking up
        // resources in the new maps; private render targets remain independent.
        ClearResources();_ResourceGeneration=_ResourceCache.Generation;
    }
}
std::string Renderer::DeviceError(const std::string& operation) const {
    const auto& error=_Device.GetLastError();return operation+(error.empty()?"":": "+error);
}
bool Renderer::Fail(const std::string& error) {_Error=error;return false;}
void Renderer::Diagnostic(const std::string& error) {
    if(error.empty() || _Error.size()>4096) return;
    if(!_Error.empty()) _Error+='\n';_Error+=error;
}
void Renderer::PreparePackedSkinVertexStream(MeshGPU& mesh) {
    const auto& source=mesh.Data;
    // Keep the imported UInt32x4 joint indices when the compact stream cannot represent them.
    if(source.Bones.size()>std::size_t(std::numeric_limits<std::uint8_t>::max())+1)return;
    // Only the built-in stages use this stream. Their vertex indices stay
    // identical to the original mesh, picking data and imported topology.
    MeshGPU::SkinVertexStream stream;
    stream.Stride=24;
    if(mesh.SkinHasNonWhiteVertexColor) {
        stream.Color=stream.Stride;
        stream.Stride+=16;
    }
    if(source.UVOffset>=0) {
        stream.UV=stream.Stride;
        stream.Stride+=8;
    }
    stream.BoneIndices=stream.Stride;
    stream.Stride+=4;
    stream.BoneWeights=stream.Stride;
    stream.Stride+=16;
    if(stream.Stride>=source.VertexStride)return;

    // Finiteness, field ranges and joint indices have all been validated
    // before this point. Keep float fields byte-exact and narrow only IDs.
    std::vector<std::uint8_t> bytes(std::size_t(source.VertexCount)*stream.Stride);
    for(std::size_t vertex=0;vertex<source.VertexCount;++vertex) {
        const auto* input=source.Bytes.data()+vertex*source.VertexStride;
        auto* packed=bytes.data()+vertex*stream.Stride;
        std::memcpy(packed,input+source.PositionOffset,12);
        std::memcpy(packed+12,input+source.NormalOffset,12);
        if(stream.Color>=0)std::memcpy(packed+stream.Color,input+source.ColorOffset,16);
        if(stream.UV>=0)std::memcpy(packed+stream.UV,input+source.UVOffset,8);
        for(std::size_t joint=0;joint<4;++joint)
            packed[stream.BoneIndices+joint]=static_cast<std::uint8_t>(mesh.Skin[vertex].Bones[joint]);
        std::memcpy(packed+stream.BoneWeights,input+source.BoneWeightsOffset,16);
    }
    GRHI::BufferDesc description;
    description.Size=bytes.size();
    description.Usage=GRHI::BufferUsage::Vertex;
    const GRHI::BufferInitialData initial{bytes.data(),description.Size};
    stream.Buffer.reset(_Device.CreateBuffer(description,&initial));
    if(stream.Buffer)mesh.PackedSkinVertices=std::move(stream);
}

bool Renderer::MeshGPU::CachePickVertices(const MeshRenderData& source) {
    // Re-loading a mesh for the first masked pick must not mix layouts from
    // different resource generations. The original layout was validated.
    if(source.VertexCount!=Data.VertexCount||source.VertexStride!=Data.VertexStride||
       source.NormalOffset!=Data.NormalOffset||source.ColorOffset!=Data.ColorOffset||
       source.UVOffset!=Data.UVOffset||std::uint64_t(source.VertexCount)*source.VertexStride>source.Bytes.size())
        return false;
    std::vector<PickVertex> vertices(source.VertexCount);
    for(std::size_t i=0;i<vertices.size();++i) {
        const auto* data=source.Bytes.data()+i*source.VertexStride;
        auto& vertex=vertices[i];
        std::memcpy(&vertex.Normal,data+source.NormalOffset,sizeof(vertex.Normal));
        if(source.UVOffset>=0)std::memcpy(&vertex.UV,data+source.UVOffset,sizeof(vertex.UV));
        if(source.ColorOffset>=0&&Data.TerrainMaterials.empty())
            std::memcpy(&vertex.Alpha,data+source.ColorOffset+12,sizeof(vertex.Alpha));
    }
    PickVertices=std::move(vertices);
    return true;
}

bool Renderer::TextureGPU::CachePickAlpha(TextureRenderData& data) {
    if(data.Dimension!=TextureDimension::Texture2D||!PreparedTextureLayout::Validate(data,data.Pixels.size()))
        return false;
    // Retain only linear alpha. Preserve FP16 values and the complete authored
    // mip chain, including coverage-preserving downsampling.
    const auto step=PreparedTextureLayout::PixelBytes(data.Format);
    const auto bytes=step/4;
    std::vector<PickMip> mips;
    for(const auto& sub:data.Subresources) {
        auto& mip=mips.emplace_back();
        mip.Width=sub.Width;mip.Height=sub.Height;
        mip.Alpha.resize(std::size_t(sub.Width)*sub.Height*bytes);
        for(std::size_t y=0;y<sub.Height;++y) {
            const auto* row=data.Pixels.data()+sub.Offset+y*sub.RowPitch;
            auto* alpha=mip.Alpha.data()+y*sub.Width*bytes;
            for(std::size_t x=0;x<sub.Width;++x) {
                alpha[x*bytes]=row[x*step+3*bytes];
                if(bytes==2)alpha[x*bytes+1]=row[x*step+7];
            }
        }
    }
    PickMips=std::move(mips);
    PickSampler=data.Sampler;
    return true;
}

void Renderer::PrepareMeshGeometry(MeshGPU& entry) {
    if(!ValidateMesh(entry.Data,entry.TerrainChannels,entry.Error))return;
    if(!BuildMorphSource(entry))return;
    entry.CardMode=VegetationCoverage::CardMode(entry.Data);
    // 仅在载入/修订变化时解包一次；GPU 上传后丢弃交错原始字节，保留紧密拾取数据。
    entry.Positions.reserve(entry.Data.VertexCount);
    struct JointVertexBounds {Vector3 Minimum,Maximum;bool Used=false;};
    std::vector<JointVertexBounds> jointVertices;
    jointVertices.resize(entry.Data.Bones.size());
    for(std::uint32_t vertex=0;vertex<entry.Data.VertexCount;++vertex) {
        const auto* bytes=entry.Data.Bytes.data()+std::uint64_t(vertex)*entry.Data.VertexStride+entry.Data.PositionOffset;
        const Vector3 point{std::bit_cast<float>(Read32(bytes)),std::bit_cast<float>(Read32(bytes+4)),std::bit_cast<float>(Read32(bytes+8))};
        entry.Positions.push_back(point);
        if(vertex==0)entry.CullMinimum=entry.CullMaximum=point;
        else {
            entry.CullMinimum={std::min(entry.CullMinimum.X,point.X),std::min(entry.CullMinimum.Y,point.Y),std::min(entry.CullMinimum.Z,point.Z)};
            entry.CullMaximum={std::max(entry.CullMaximum.X,point.X),std::max(entry.CullMaximum.Y,point.Y),std::max(entry.CullMaximum.Z,point.Z)};
        }
        if(!entry.Data.Bones.empty()) {
            MeshGPU::SkinVertex skin;
            const auto* source=entry.Data.Bytes.data()+std::uint64_t(vertex)*entry.Data.VertexStride;
            if(!entry.SkinHasNonWhiteVertexColor&&entry.Data.ColorOffset>=0) {
                const auto* color=source+entry.Data.ColorOffset;
                constexpr auto white=std::bit_cast<std::uint32_t>(1.0f);
                entry.SkinHasNonWhiteVertexColor=Read32(color)!=white||Read32(color+4)!=white||
                    Read32(color+8)!=white||Read32(color+12)!=white;
            }
            double weightSum=0;
            for(std::size_t influence=0;influence<4;++influence) {
                const auto joint=Read32(source+entry.Data.BoneIndicesOffset+influence*4);
                const auto weight=std::bit_cast<float>(Read32(source+entry.Data.BoneWeightsOffset+influence*4));
                skin.Bones[influence]=joint;
                skin.Weights[influence]=weight;
                weightSum+=weight;
                if(weight==0||jointVertices.empty())continue;
                auto& bounds=jointVertices[joint];
                if(bounds.Used) {
                    bounds.Minimum={std::min(bounds.Minimum.X,point.X),std::min(bounds.Minimum.Y,point.Y),std::min(bounds.Minimum.Z,point.Z)};
                    bounds.Maximum={std::max(bounds.Maximum.X,point.X),std::max(bounds.Maximum.Y,point.Y),std::max(bounds.Maximum.Z,point.Z)};
                } else {
                    bounds.Minimum=bounds.Maximum=point;
                    bounds.Used=true;
                }
            }
            entry.MinimumSkinWeightSum=std::min(entry.MinimumSkinWeightSum,weightSum);
            entry.MaximumSkinWeightSum=std::max(entry.MaximumSkinWeightSum,weightSum);
            entry.Skin.push_back(skin);
        }
    }
    for(std::size_t joint=0;joint<jointVertices.size();++joint) {
        const auto& source=jointVertices[joint];
        if(!source.Used)continue;
        const double minimum[]{source.Minimum.X,source.Minimum.Y,source.Minimum.Z};
        const double maximum[]{source.Maximum.X,source.Maximum.Y,source.Maximum.Z};
        MeshGPU::SkinInfluenceBounds bounds;
        bounds.Joint=joint;
        for(std::size_t axis=0;axis<3;++axis) {
            bounds.Center[axis]=(minimum[axis]+maximum[axis])*.5;
            bounds.Extent[axis]=(maximum[axis]-minimum[axis])*.5;
            bounds.Magnitude[axis]=std::fabs(bounds.Center[axis])+bounds.Extent[axis];
        }
        entry.JointBounds.push_back(bounds);
    }
    entry.CullBoundsKnown=true;
    entry.Indices.reserve(entry.Data.IndexCount);
    for(std::uint32_t index=0;index<entry.Data.IndexCount;++index)
        entry.Indices.push_back(Read32(entry.Data.Bytes.data()+entry.Data.IndexOffset+std::uint64_t(index)*4));
    GRHI::BufferDesc description;description.Size=entry.Data.Bytes.size();description.Usage=GRHI::BufferUsage::Vertex|GRHI::BufferUsage::Index;
    GRHI::BufferInitialData initial{entry.Data.Bytes.data(),entry.Data.Bytes.size()};
    entry.Buffer=_Device.CreateBuffer(description,&initial);
    if(!entry.Buffer) entry.Error=DeviceError("Create prepared mesh buffer");
    else if(!entry.JointBounds.empty()&&!entry.Morph) {
        // The two passes only borrow immutable CPU data. Keep uploads on
        // the device owner and cap the extra concurrent scratch storage.
        SkinIndexBuild build{entry.Data,entry.Indices};
        if(entry.Indices.size()>=4096&&entry.Indices.size()<=262144&&entry.Data.VertexCount<=262144) {
            _Runtime.GetRenderWorkers().RunBlocks(2,&build,&SkinIndexBuild::Generate);
            entry.SkinColorIndices=UploadSkinStream(_Device,build.Streams[0],&entry.SkinOrderedColorIndices);
            entry.SkinDepthIndices=UploadSkinStream(_Device,build.Streams[1]);
        } else {
            SkinIndexBuild::Generate(&build,0,1);
            entry.SkinColorIndices=UploadSkinStream(_Device,build.Streams[0],&entry.SkinOrderedColorIndices);
            build.Streams[0]={};
            SkinIndexBuild::Generate(&build,1,2);
            entry.SkinDepthIndices=UploadSkinStream(_Device,build.Streams[1]);
        }
        PreparePackedSkinVertexStream(entry);
        // A component can outlive a resource cache or render through another provider.
        if(_Runtime._LastSkinBoundsMeshIdentity<std::numeric_limits<std::uint64_t>::max())
            entry.SkinBoundsIdentity=++_Runtime._LastSkinBoundsMeshIdentity;
    }
}

void Renderer::PrepareVegetationLODs(const ResourceReference& reference,MeshGPU& source) {
    source.VegetationLODChecked=true;
    if(source.Morph||source.Data.IndexCount/3<2048||!source.Data.Bones.empty()||!source.Data.TerrainMaterials.empty())return;
    // A normal renderer or a pick may already have uploaded and released the packed original.
    MeshRenderData reloaded;
    const MeshRenderData* input=&source.Data;
    if(input->Bytes.empty()) {
        std::string error;
        const bool loaded=IsBuiltinResource(reference)?BuiltinMeshes::Load(reference,reloaded,error):
            _Resources.LoadMesh(reference,reloaded,error);
        if(!loaded){Diagnostic("Reload vegetation mesh for LOD: "+error);return;}
        if(reloaded.Sections.empty())reloaded.Sections=source.Data.Sections;
        input=&reloaded;
    }
    std::array<std::unique_ptr<MeshGPU>,2> levels;
    MeshRenderData middle,distant;
    if(!BuildVegetationLOD(*input,1,middle)||!BuildVegetationLOD(*input,2,distant))return;
    // Both builds copy the same source layout and bounds. Compare every byte
    // and material range before sharing an upload, never just the face counts.
    const bool identical=middle.VertexCount==distant.VertexCount&&middle.IndexOffset==distant.IndexOffset&&
        middle.IndexCount==distant.IndexCount&&middle.Bytes==distant.Bytes&&
        std::equal(middle.Sections.begin(),middle.Sections.end(),distant.Sections.begin(),distant.Sections.end(),
            [](const MeshSection& a,const MeshSection& b) {
                return a.FirstIndex==b.FirstIndex&&a.IndexCount==b.IndexCount&&a.MaterialSlot==b.MaterialSlot;
            });
    for(unsigned level=1;level<=(identical?1u:2u);++level) {
        auto geometry=std::make_unique<MeshGPU>();
        geometry->Data=std::move(level==1?middle:distant);
        PrepareMeshGeometry(*geometry);
        if(!geometry->Buffer){Diagnostic("Upload vegetation LOD: "+geometry->Error);return;}
        // A generated LOD has no provider reference to reload on demand.
        if(!geometry->CachePickVertices(geometry->Data))return;
        std::vector<std::uint8_t>().swap(geometry->Data.Bytes);
        geometry->ResourceRevision=source.ResourceRevision;
        geometry->SortRank=source.SortRank+level;
        levels[level-1]=std::move(geometry);
    }
    source.VegetationLODs=std::move(levels);
}

Renderer::MeshGPU* Renderer::Mesh(const ResourceReference& reference,bool vegetation,bool captureSurface) {
    if(reference.Guid.empty() || !reference.LocalID) {Diagnostic("Mesh reference is unbound or invalid");return nullptr;}
    auto [position,inserted]=_Meshes.try_emplace(ResourceKey(reference));auto& entry=position->second;
    if(inserted) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/resolve_mesh");
        try {
            entry.ResourceRevision=IsBuiltinResource(reference)?0:_Resources.GetResourceRevision(reference);
            const bool loaded=IsBuiltinResource(reference)?BuiltinMeshes::Load(reference,entry.Data,entry.Error):
                _Resources.LoadMesh(reference,entry.Data,entry.Error);
            if(loaded) {
                PrepareMeshGeometry(entry);
                if(captureSurface&&entry.Buffer&&!entry.Morph)CaptureSurfaceBase(entry,entry.Data);
            }
        } catch(const std::exception& exception) {entry.Error=exception.what();}
        catch(...) {entry.Error="Resource provider threw while loading mesh";}
    }
    if(vegetation&&entry.Buffer&&!entry.VegetationLODChecked) {
        try {PrepareVegetationLODs(reference,entry);}
        catch(const std::exception& error){Diagnostic(std::string("Prepare vegetation LOD: ")+error.what());}
        catch(...){Diagnostic("Unexpected vegetation LOD preparation failure");}
    }
    if(inserted) {
        std::vector<std::uint8_t>().swap(entry.Data.Bytes);
        if(!entry.Buffer) {entry.Positions.clear();entry.Skin.clear();entry.JointBounds.clear();entry.Indices.clear();}
    }
    if(!entry.Buffer) {Diagnostic("Mesh "+reference.Guid+"_"+std::to_string(reference.LocalID)+": "+entry.Error);return nullptr;}
    return &entry;
}

// An already resident plain mesh has discarded interleaved data. Obtain
// only its missing basis once on explicit binding, never on weight changes.
bool Renderer::LoadSurfaceBase(const MeshGPU& mesh,const DrawObject& draw) {
    if(draw.MeshPreview)return CaptureSurfaceBase(mesh,*draw.MeshPreview);
    MeshRenderData copy;
    std::uint8_t channels=0;
    std::string error;
    const auto& ref=draw.Mesh;
    try {
        const bool loaded=IsBuiltinResource(ref)?BuiltinMeshes::Load(ref,copy,error):_Resources.LoadMesh(ref,copy,error);
        if(!loaded||(!IsBuiltinResource(ref)&&_Resources.GetResourceRevision(ref)!=mesh.ResourceRevision)||
           !ValidateMesh(copy,channels,error))return false;
        std::uint64_t signature=0;
        if(!ComputeSurfaceSignature(copy,signature,error)||signature!=draw.Look->Binding.Data->TargetSignature)return false;
        return CaptureSurfaceBase(mesh,copy);
    } catch(const std::exception& e) {Diagnostic(e.what());}
    catch(...) {Diagnostic("Surface target provider failed");}
    return false;
}

void Renderer::ApplyMeshPreviews(std::span<const RenderMeshPreview> previews) {
    if(previews.empty()&&_MeshPreviews.empty())return;
    const auto findDraw=[this](std::uint64_t id) -> DrawObject* {
        const auto found=_SceneObjectIndices.find(id);
        return found!=_SceneObjectIndices.end()&&found->second<_SceneObjects.size()?
            &_SceneObjects[found->second]:nullptr;
    };
    const auto updateFollowers=[this](std::uint64_t source,bool invalidate) {
        bool used=false;
        for(auto& draw:_SceneObjects)if(draw.FollowsSurface()&&draw.Look->Binding.SourceObjectID==source) {
            used=true;
            if(!invalidate)return true;
            draw.MorphResolved=draw.CullBoxKnown=draw.BoundsInitialized=false;
            _PreparedKnown=_OpaqueDrawOrderKnown=_ShadowValid=_SpotShadowValid=false;
            _StaticShadowCandidates.clear();_StaticShadowCasters.clear();
        }
        return used;
    };
    const auto bind=[this](DrawObject& draw,MeshPreviewGPU* preview) {
        draw.Geometry=preview?&preview->Geometry:nullptr;
        draw.Shape.reset();draw.MorphResolved=false;draw.SkinPoseReady=false;
        draw.MeshPreview=preview?preview->Source.Mesh.get():nullptr;
        draw.CullBoxKnown=false;
        draw.ReflectionProbeGeneration=0;
        _PreparedKnown=false;_OpaqueDrawOrderKnown=false;
        _ShadowValid=false;_SpotShadowValid=false;
    };
    for(const auto& preview:previews) {
        auto* draw=findDraw(preview.ObjectID);
        if((draw&&draw->Skinned)||!preview.Mesh||!preview.Mesh->Bones.empty()||
           (!draw&&!updateFollowers(preview.ObjectID,false)))continue;
        auto found=_MeshPreviews.find(preview.ObjectID);
        if(found!=_MeshPreviews.end()&&found->second->LastUsedFrame==_Frame)continue;
        if(found==_MeshPreviews.end()||found->second->Source.Revision!=preview.Revision||
           found->second->Source.Mesh!=preview.Mesh) {
            auto replacement=std::make_unique<MeshPreviewGPU>();
            replacement->Source=preview;
            replacement->Geometry.Data=*preview.Mesh;
            replacement->Geometry.ResourceRevision=preview.Revision;
            PrepareMeshGeometry(replacement->Geometry);
            if(!replacement->Geometry.Buffer) {
                Diagnostic("Mesh preview for "+std::to_string(preview.ObjectID)+": "+replacement->Geometry.Error);
                continue;
            }
            std::vector<std::uint8_t>().swap(replacement->Geometry.Data.Bytes);
            found=_MeshPreviews.insert_or_assign(preview.ObjectID,std::move(replacement)).first;
            updateFollowers(preview.ObjectID,true);
        }
        auto& active=*found->second;
        active.LastUsedFrame=_Frame;
        if(draw&&draw->Geometry!=&active.Geometry)bind(*draw,&active);
    }
    for(auto preview=_MeshPreviews.begin();preview!=_MeshPreviews.end();) {
        if(preview->second->LastUsedFrame==_Frame) {
            ++preview;
            continue;
        }
        if(auto* draw=findDraw(preview->first);draw&&draw->Geometry==&preview->second->Geometry)bind(*draw,nullptr);
        updateFollowers(preview->first,true);
        preview=_MeshPreviews.erase(preview);
    }
}

GRHI::ISampler* Renderer::CreateTextureSampler(const SamplerSettings& settings) {
    return _Device.CreateSampler(ToGRHISampler(settings));
}
GRHI::ITexture* Renderer::UploadPreparedTexture(const TextureRenderData& data,std::string& error) {
    TexturePrefetchSource layout;
    layout.Width=data.Width;layout.Height=data.Height;layout.Format=data.Format;
    layout.Dimension=data.Dimension;layout.MipLevels=data.MipLevels;layout.SRGB=data.SRGB;
    layout.Subresources=data.Subresources;
    if(!PreparedTextureLayout::Validate(layout,data.Pixels.size())) {
        error="Invalid prepared texture subresource layout";
        return nullptr;
    }
    std::unique_ptr<GRHI::ITexture> texture(_Device.CreateTexture(PreparedTextureDescription(data)));
    if(!texture) {
        error=DeviceError("Allocate prepared texture");
        return nullptr;
    }
    TextureUploadProgress progress;
    const auto result=UploadPreparedRows(_Device,texture.get(),layout.Subresources,
        {data.Pixels.data(),data.Pixels.size()},progress);
    if(result!=TextureUploadResult::Complete) {
        error=result==TextureUploadResult::Failed?DeviceError("Upload prepared texture"):"Invalid prepared texture row range";
        return nullptr;
    }
    return texture.release();
}
Renderer::TextureGPU* Renderer::Texture(const ResourceReference& reference,bool* pending) {
    if(pending)*pending=false;
    if(reference.Guid.empty() || !reference.LocalID) {Diagnostic("Texture reference is invalid");return nullptr;}
    if(pending&&_TexturePrefetchEnabled&&PrefetchTexture(reference,true)) {
        *pending=true;
        return nullptr;
    }
    auto [position,inserted]=_Textures.try_emplace(ResourceKey(reference));auto& entry=position->second;
    if(inserted) {
        try {
            entry.ResourceRevision=_Resources.GetResourceRevision(reference);
            TextureRenderData data;
            bool loaded=false;
            {
                GAMESPROUT_FRAME_SCOPE(Runtime,"render/load_texture_source");
                loaded=_Resources.LoadTexture(reference,data,entry.Error);
            }
            if(loaded) {
                GAMESPROUT_FRAME_COUNT(Runtime,"render/texture_source_bytes",data.Pixels.size());
                GAMESPROUT_FRAME_SCOPE(Runtime,"render/upload_texture_source");
                entry.SRGB=data.SRGB;
                entry.Texture=UploadPreparedTexture(data,entry.Error);
                if(entry.Texture) {
                    entry.Sampler=CreateTextureSampler(data.Sampler);
                    if(!entry.Sampler)entry.Error=DeviceError("Create prepared texture sampler");
                }
            }
        } catch(const std::exception& exception) {entry.Error=exception.what();}
        catch(...) {entry.Error="Resource provider threw while loading texture";}
        if(!entry.Texture || !entry.Sampler) {delete entry.Texture;delete entry.Sampler;entry.Texture=nullptr;entry.Sampler=nullptr;}
        // A synchronous view may resolve a file another view is waiting for.
        // Invalidate its prepared draws before the next prepass, even if the
        // async read is still outstanding. Never wait for that read here.
        auto& cache=_ResourceCache;
        if(cache.PrefetchViews) {
            const auto pendingFile=[&](const auto& request) {
                return !request.Source.ArtifactBytes&&request.Reference==reference;
            };
            if(std::erase_if(cache.TextureRequests,pendingFile)||
               (cache.TextureReading&&pendingFile(*cache.TextureReading))||
               (cache.TextureUploading&&pendingFile(cache.TextureUploading->Request)))
                ++cache.TexturePrefetchRevision;
        }
    }
    if(!entry.Texture) {Diagnostic("Texture "+reference.Guid+"_"+std::to_string(reference.LocalID)+": "+entry.Error);return nullptr;}
    return &entry;
}
Renderer::Material* Renderer::MaterialData(const ResourceReference& reference) {
    auto [position,inserted]=_Materials.try_emplace(ResourceKey(reference));auto& entry=position->second;
    if(inserted) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/resolve_material");
        try {
            entry.ResourceRevision=_Resources.GetResourceRevision(reference);
            entry.Loaded=_Resources.LoadMaterial(reference,entry.Data,entry.Error);
            if(entry.Loaded&&(!std::isfinite(entry.Data.AlphaCutoff)||entry.Data.AlphaCutoff<0||
                entry.Data.AlphaCutoff>1||((entry.Data.AlphaClip||entry.Data.Billboard)&&
                entry.Data.ShadingModel!=MaterialShadingModel::Lit))) {
                entry.Error="AlphaClip/Billboard require built-in Lit and AlphaCutoff in [0,1]";
                entry.Loaded=false;
            }
            if(entry.Loaded && (!RuntimeMath::IsFinite(entry.Data.BaseColor) ||
                entry.Data.BaseColor.R<0 || entry.Data.BaseColor.G<0 || entry.Data.BaseColor.B<0 ||
                entry.Data.BaseColor.A<0 || entry.Data.BaseColor.A>1 ||
                (entry.Data.BaseColorTexture.Guid.empty()!= (entry.Data.BaseColorTexture.LocalID==0)) ||
                (entry.Data.Shader.Guid.empty()!= (entry.Data.Shader.LocalID==0)) ||
                static_cast<unsigned>(entry.Data.ShadingModel)>static_cast<unsigned>(MaterialShadingModel::Lit)||
                entry.Data.SortingPriority < -50 || entry.Data.SortingPriority > 50)) {
                entry.Error="Invalid prepared material color or texture identity";entry.Loaded=false;
            }
            if(entry.Loaded&&entry.Data.ShadingModel==MaterialShadingModel::Lit) {
                const auto& data=entry.Data;
                const auto finite=[](Vector4 value){return std::isfinite(value.X)&&std::isfinite(value.Y)&&std::isfinite(value.Z)&&std::isfinite(value.W);};
                if(!std::isfinite(data.Metallic)||data.Metallic<0||data.Metallic>1||
                    !std::isfinite(data.Roughness)||data.Roughness<0||data.Roughness>1||
                    !std::isfinite(data.NormalScale)||data.NormalScale<0||
                    !std::isfinite(data.Stylization)||data.Stylization<0||data.Stylization>1||
                    !std::isfinite(data.LightThreshold)||data.LightThreshold<0||data.LightThreshold>1||
                    !std::isfinite(data.LightSoftness)||data.LightSoftness<0||data.LightSoftness>1||
                    !std::isfinite(data.ColorSaturation)||data.ColorSaturation<0||
                    !RuntimeMath::IsFinite(data.StylizedShadowTint)||
                    data.StylizedShadowTint.R<0||data.StylizedShadowTint.R>1||
                    data.StylizedShadowTint.G<0||data.StylizedShadowTint.G>1||
                    data.StylizedShadowTint.B<0||data.StylizedShadowTint.B>1||
                    data.StylizedShadowTint.A<0||data.StylizedShadowTint.A>1||
                    !RuntimeMath::IsFinite(data.EmissionColor)||data.EmissionColor.R<0||data.EmissionColor.G<0||data.EmissionColor.B<0||
                    !finite(data.BaseColorTextureST)||!finite(data.NormalTextureST)||
                    (data.NormalTexture.Guid.empty()!=(data.NormalTexture.LocalID==0))||!data.Shader.Guid.empty()) {
                    entry.Error="Invalid prepared Lit material parameters, normal map or conflicting user Shader";entry.Loaded=false;
                }
                auto& surface=entry.Surface;
                for(const auto& binding:data.Textures) {
                    auto* target=binding.Name=="ORMTexture"?&surface.ORM:
                        binding.Name=="TransmissionTexture"?&surface.Transmission:nullptr;
                    if(!target)continue;
                    if(!target->Guid.empty()||binding.Texture.Guid.empty()!=(binding.Texture.LocalID==0)) {
                        entry.Error="Invalid prepared Lit surface texture identity";entry.Loaded=false;break;
                    }
                    *target=binding.Texture;
                }
                for(const auto& property:data.Properties) {
                    const auto* value=property.Numbers;
                    auto* vector=property.Name=="ORMTextureST"?&surface.ORMTextureST:
                        property.Name=="ORMTextureRemapScale"?&surface.ORMTextureRemapScale:
                        property.Name=="ORMTextureRemapBias"?&surface.ORMTextureRemapBias:
                        property.Name=="TransmissionTextureST"?&surface.TransmissionTextureST:nullptr;
                    if(vector&&property.Type==ShaderValueType::Float4&&finite({value[0],value[1],value[2],value[3]})) {
                        *vector={value[0],value[1],value[2],value[3]};
                    } else if(property.Name=="TransmissionStrength"&&property.Type==ShaderValueType::Float&&
                        std::isfinite(value[0])&&value[0]>=0&&value[0]<=1) {
                        surface.TransmissionStrength=value[0];
                    } else if(property.Name=="TransmissionTint"&&property.Type==ShaderValueType::Float4&&
                        std::all_of(value,value+4,[](float channel){return std::isfinite(channel)&&channel>=0&&channel<=1;})) {
                        surface.TransmissionTint={value[0],value[1],value[2],value[3]};
                    } else if(vector||property.Name=="TransmissionStrength"||property.Name=="TransmissionTint") {
                        entry.Error="Invalid prepared Lit surface parameters";entry.Loaded=false;break;
                    }
                }
            }
        } catch(const std::exception& exception) {entry.Error=exception.what();entry.Loaded=false;}
        catch(...) {entry.Error="Resource provider threw while loading material";entry.Loaded=false;}
    }
    if(!entry.Loaded) {Diagnostic("Material "+reference.Guid+"_"+std::to_string(reference.LocalID)+": "+entry.Error);return nullptr;}
    return &entry;
}
Renderer::TextureGPU* Renderer::MaterialTexture(Material& material,bool normal,bool& pending) {
    auto*& texture=normal?material.NormalTexture:material.BaseColorTexture;
    bool& attempted=normal?material.NormalAttempted:material.BaseColorAttempted;
    auto& error=normal?material.NormalError:material.BaseColorError;
    if(!attempted) {
        const auto diagnosticBefore=_Error.size();
        texture=Texture(normal?material.Data.NormalTexture:material.Data.BaseColorTexture,&pending);
        attempted=!pending;
        error=_Error.substr(diagnosticBefore);
        if(!error.empty()&&error.front()=='\n')error.erase(0,1);
    }else if(!texture)Diagnostic(error);
    return texture;
}
}
