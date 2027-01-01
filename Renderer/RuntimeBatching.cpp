#include "RuntimeRenderer.h"
#include "Api/RuntimeMaterialOverrides.h"
#include "RuntimeVegetationCoverage.h"
#include "GRuntime.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <numeric>

namespace GRuntime {
void Renderer::RefreshDrawSortRanks() {
    // Assign numeric ranks in the same GUID/LocalID order as the resource maps.
    // The order stays identical to the previous string comparator, but static
    // frames no longer compare or copy GUID strings for every visible section.
    if(_SortedMeshCount!=_Meshes.size()) {
        std::uint64_t rank=0;
        for(auto& [key,mesh]:_Meshes) {
            mesh.SortRank=++rank;
            for(auto& level:mesh.VegetationLODs) {
                ++rank;
                if(level)level->SortRank=rank;
            }
        }
        _SortedMeshCount=_Meshes.size();
    }
    if(_SortedMaterialCount!=_Materials.size()) {
        std::uint64_t rank=0;for(auto& entry:_Materials)entry.second.SortRank=++rank;
        _SortedMaterialCount=_Materials.size();
    }
}

bool Renderer::PriorityAndDepthBefore(const PreparedDraw& left,const PreparedDraw& right) {
    if(left.Transparent!=right.Transparent)return !left.Transparent;
    if(left.Material->SortingPriority!=right.Material->SortingPriority)
        return left.Material->SortingPriority<right.Material->SortingPriority;
    return left.Transparent&&left.DistanceSquared>right.DistanceSquared;
}

bool Renderer::OpaqueDrawBefore(const PreparedDraw& left,const PreparedDraw& right) {
    if(left.Material->ShadingModel!=right.Material->ShadingModel)return left.Material->ShadingModel<right.Material->ShadingModel;
    if(left.Material->DoubleSided!=right.Material->DoubleSided)return left.Material->DoubleSided<right.Material->DoubleSided;
    const auto leftMaterial=left.CachedMaterial?left.CachedMaterial->Root()->SortRank:0;
    const auto rightMaterial=right.CachedMaterial?right.CachedMaterial->Root()->SortRank:0;
    if(leftMaterial!=rightMaterial)return leftMaterial<rightMaterial;
    if(left.Mesh->SortRank!=right.Mesh->SortRank)return left.Mesh->SortRank<right.Mesh->SortRank;
    if(left.Section.FirstIndex!=right.Section.FirstIndex)return left.Section.FirstIndex<right.Section.FirstIndex;
    if(left.Section.IndexCount!=right.Section.IndexCount)return left.Section.IndexCount<right.Section.IndexCount;
    if(left.Object->Negative!=right.Object->Negative)return left.Object->Negative<right.Object->Negative;
    if(left.Object->Layer!=right.Object->Layer)return left.Object->Layer<right.Object->Layer;
    if(left.Material->ShadingModel==MaterialShadingModel::Lit&&left.Object->ReceiveShadows!=right.Object->ReceiveShadows)
        return left.Object->ReceiveShadows<right.Object->ReceiveShadows;
    if(bool(left.Object->Vegetation)!=bool(right.Object->Vegetation))return !left.Object->Vegetation;
    return left.Object->Skinned<right.Object->Skinned;
}

void Renderer::SortPrepared(const std::vector<PreparedDraw>& draws,std::vector<std::size_t>& order) {
    // Queue class always wins over material priority. Transparent draws remain
    // back-to-front inside each priority; custom vertex/depth programs are not
    // assumed order independent and remain barriers to opaque state sorting.
    order.resize(draws.size());
    std::iota(order.begin(),order.end(),std::size_t{0});
    std::stable_sort(order.begin(),order.end(),[&](auto left,auto right) {
        return PriorityAndDepthBefore(draws[left],draws[right]);
    });
    for(std::size_t begin=0;begin<order.size();) {
        const auto& first=draws[order[begin]];
        if(first.Transparent||first.Shader){++begin;continue;}
        std::size_t end=begin+1;
        while(end<order.size()) {
            const auto& next=draws[order[end]];
            if(next.Transparent||next.Shader||next.Material->SortingPriority!=first.Material->SortingPriority)break;
            ++end;
        }
        std::stable_sort(order.begin()+begin,order.begin()+end,[&](auto left,auto right) {
            return OpaqueDrawBefore(draws[left],draws[right]);
        });
        begin=end;
    }
}

namespace {
// SDL buffers take a 32-bit size. Capacity grows with scene data and never
// triggers eviction based on camera visibility or elapsed frames.
bool ReserveInstanceBuffer(GRHI::IDevice& device,GRHI::IBuffer*& buffer,
    std::size_t bytes,GRHI::BufferUsage usage) {
    if(buffer&&buffer->GetSize()>=bytes)return true;
    // Instance streams include uint storage buffers. Growing 12 bytes to
    // 18 would violate the storage ABI, even for a 16-byte upload.
    constexpr std::uint64_t word=sizeof(std::uint32_t);
    constexpr std::uint64_t maximum=(std::numeric_limits<std::uint32_t>::max()/word)*word;
    if(bytes>maximum)return false;
    const std::uint64_t oldSize=buffer?buffer->GetSize():0;
    const auto capacity=std::max<std::uint64_t>(bytes,std::min(maximum,oldSize+oldSize/2));
    GRHI::BufferDesc description;
    description.Size=((capacity+word-1)/word)*word;
    description.Usage=usage;
    description.InitializeToZero=false;
    auto* replacement=device.CreateBuffer(description);
    if(!replacement)return false;
    delete buffer;
    buffer=replacement;
    return true;
}
}

void Renderer::InvalidateInstanceUploads() {
    _InstanceTransformsDirty=true;
    // A cancelled command no longer owns a valid delta journal. The next
    // extraction can also change dense object indices before the full retry.
    // The per-view light table is recorded and submitted by this same command.
    _Clusters.LightTable.clear();
    _ChangedInstanceTransforms.clear();
    _SkinPaletteLayoutDirty=true;
    _ColorInstances.Uploaded.clear();
    _TintDirty=true;
    _StaticShadowInstances.Uploaded.clear();
    _DynamicShadowInstances.Uploaded.clear();
    _SpotShadowInstances.Uploaded.clear();
}

void Renderer::ClearInstanceBuffers() {
    delete _TintBuffer;_TintBuffer=nullptr;_InstanceTints.clear();_TintDirty=false;
    delete _InstanceTransformsBuffer;
    _InstanceTransformsBuffer=nullptr;
    delete _SingleInstanceIndicesBuffer;
    _SingleInstanceIndicesBuffer=nullptr;
    delete _SkinPaletteOffsetsBuffer;
    delete _SkinPaletteBuffer;
    _SkinPaletteOffsetsBuffer=nullptr;
    _SkinPaletteBuffer=nullptr;
    _SkinPaletteOffsets.clear();
    _SkinPaletteMatrices.clear();
    _InstanceTransforms.clear();
    _ResidentRanges.clear();
    _ResidentWritten.clear();
    _ResidentSlots=0;
    _StreamHosts.clear();
    std::vector<DrawObject>().swap(_StreamScratch);
    _ChangedInstanceTransforms.clear();
    _ColorInstanceDraws.clear();
    _ColorInstanceBatchesKnown=false;
    for(auto* stream:{&_ColorInstances,&_StaticShadowInstances,&_DynamicShadowInstances,&_SpotShadowInstances}) {
        delete stream->Buffer;
        *stream={};
    }
    InvalidateInstanceUploads();
}

// Templates own pipeline state and all immutable bindings. For two local
// copies, compare every typed override except the instance-stream color.
bool Renderer::SameInstanceMaterial(const PreparedDraw& a,const PreparedDraw& b) {
    const auto* x=a.CachedMaterial;
    const auto* y=b.CachedMaterial;
    if(!x||!y||x->Root()!=y->Root()||a.Texture!=b.Texture||a.NormalTexture!=b.NormalTexture||
       a.ORMTexture!=b.ORMTexture||a.TransmissionTexture!=b.TransmissionTexture)return false;
    auto left=x->Parameters,right=y->Parameters;
    for(;;) {
        if(!left.empty()&&left.front().Name=="BaseColor")left=left.subspan(1);
        if(!right.empty()&&right.front().Name=="BaseColor")right=right.subspan(1);
        if(left.empty()||right.empty())return left.empty()&&right.empty();
        if(left.front().Name!=right.front().Name||!SameMaterialValue(left.front().Value,right.front().Value))return false;
        left=left.subspan(1);right=right.subspan(1);
    }
}

bool Renderer::PrepareInstanceTints(GRHI::ICommandBuffer& command,bool rebuild) {
    if(rebuild) {
        _TintBatches=_TextureSplits=_ParameterSplits=_ShaderSplits=0;
        _InstanceTints.clear();
        const PreparedDraw* prior=nullptr;
        for(auto& batch:_ColorInstanceDraws) {
            const auto& first=_PreparedDraws[batch.First];
            if(prior&&prior->Mesh==first.Mesh&&prior->Section.FirstIndex==first.Section.FirstIndex&&
               prior->Material!=first.Material&&prior->Object->Shape==first.Object->Shape) {
                if(prior->Shader||first.Shader)++_ShaderSplits;
                else if(prior->Texture!=first.Texture||prior->NormalTexture!=first.NormalTexture||
                    prior->ORMTexture!=first.ORMTexture||prior->TransmissionTexture!=first.TransmissionTexture)++_TextureSplits;
                else ++_ParameterSplits;
            }
            prior=&first;
            if(batch.Count<2||first.Object->Vegetation)continue;
            for(std::size_t i=1;i<batch.Count;++i)if(_PreparedDraws[batch.First+i].Material!=first.Material) {
                batch.Tinted=true;
                break;
            }
            if(!batch.Tinted)continue;
            ++_TintBatches;
            // The index and tint streams share firstInstance, even with gaps
            // left by ordinary batches. Unused trailing slots need no storage.
            if(batch.IndexOffset+batch.Count>std::numeric_limits<std::uint32_t>::max()/sizeof(Color))
                return Fail("Color instance stream exceeds the device address range");
            _InstanceTints.resize(batch.IndexOffset+batch.Count);
            for(std::size_t i=0;i<batch.Count;++i)
                _InstanceTints[batch.IndexOffset+i]=_PreparedDraws[batch.First+i].Material->BaseColor;
        }
        _TintDirty=!_InstanceTints.empty();
    }
    _Statistics.InstanceColorBatches=_TintBatches;
    _Statistics.MaterialTextureSplits=_TextureSplits;
    _Statistics.MaterialParameterSplits=_ParameterSplits;
    _Statistics.MaterialShaderSplits=_ShaderSplits;
    if(!_TintDirty||_InstanceTints.empty())return true;
    const auto bytes=_InstanceTints.size()*sizeof(Color);
    if(!ReserveInstanceBuffer(_Device,_TintBuffer,bytes,GRHI::BufferUsage::Vertex))
        return Fail(DeviceError("Allocate instance colors"));
    const GRHI::BufferUpload upload{_TintBuffer,0,_InstanceTints.data(),bytes,true};
    if(!command.UploadBuffers(&upload,1))return Fail(DeviceError("Upload instance colors"));
    _Statistics.InstanceColorUploadBytes+=bytes;
    ++_Statistics.InstanceBufferUploads;
    _TintDirty=false;
    return true;
}

bool Renderer::SameInstanceState(const PreparedDraw& draw,const PreparedDraw& next) {
    return next.Mesh==draw.Mesh&&next.Object->Shape==draw.Object->Shape&&next.Section.FirstIndex==draw.Section.FirstIndex&&
        next.Section.IndexCount==draw.Section.IndexCount&&next.Object->Negative==draw.Object->Negative&&
        (next.Material==draw.Material||SameInstanceMaterial(draw,next))&&next.Object->Layer==draw.Object->Layer&&
        (draw.Material->ShadingModel!=MaterialShadingModel::Lit||
           (next.Object->ReceiveShadows==draw.Object->ReceiveShadows&&
            next.ReflectionProbeIndex==draw.ReflectionProbeIndex));
}

void Renderer::PrepareInstanceBatches(const std::vector<PreparedDraw>& draws,bool enabled,
    std::vector<InstanceDraw>& batches,std::vector<std::uint32_t>& indices) const {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/instance_batches");
    batches.clear();
    for(std::size_t begin=0;begin<draws.size();) {
        const auto& draw=draws[begin];
        if(draw.VegetationBatch) {
            const auto& batch=_PlantPackets.ColorBatches[draw.VegetationBatch-1];
            const auto slots=_PlantPackets.ColorSlots.begin()+batch.IndexOffset;
            batches.push_back({begin,batch.Count,indices.size()});
            indices.insert(indices.end(),slots,slots+batch.Count);
            ++begin;
            continue;
        }
        // The base and its weight passes must remain consecutive even when
        // several channels reference the same material on the same mesh.
        const bool eligible=(draw.Object->Vegetation||(enabled&&draw.Material->EnableGPUInstancing))&&!draw.Transparent&&!draw.Shader&&
            !draw.Mesh->TerrainChannels;
        std::size_t end=begin+1;
        if(eligible)while(end<draws.size()) {
            const auto& next=draws[end];
            if(next.VegetationBatch||next.Shader||next.Transparent||next.Object->Skinned!=draw.Object->Skinned||
                bool(next.Object->Vegetation)!=bool(draw.Object->Vegetation)||
                (!next.Object->Vegetation&&(!enabled||!next.Material->EnableGPUInstancing))||
                !SameInstanceState(draw,next))break;
            ++end;
        }
        const auto count=static_cast<std::uint32_t>(end-begin);
        // Enabled skins already uploaded the resident palette. Even a
        // singleton can reuse it instead of copying 128 matrices per section.
        const bool streamed=count>1||draw.Object->Vegetation||(eligible&&draw.Object->Skinned);
        batches.push_back({begin,count,streamed?indices.size():NoInstanceStream});
        if(streamed)for(auto index=begin;index<end;++index)
            indices.push_back(InstanceSlot(*draws[index].Object,draws[index].VegetationFade));
        begin=end;
    }
}

Renderer::InstanceVertex Renderer::ResidentTransform(const DrawObject& object) {
    // A vegetation cell shares an anchor. Ordinary instances use the tiled
    // representation. Normal column 3 is unused by the normal basis.
    // Inactive slots have no draw consumers. Activation always marks the
    // transform dirty before any pass can consume it again.
    if(object.Inactive)return {};
    const auto center=object.Vegetation?object.Vegetation->Cell->World.Translation():object.WorldModel.Translation();
    auto anchor=RenderSpace::Near(center);
#if defined(__APPLE__) && TARGET_OS_OSX
    // Keep the low word close to the cell-local translation on Metal. Subtract
    // the exact stored high word in double so fractional metres survive at range.
    if(object.Vegetation)anchor.Origin={float(center.X),float(center.Y),float(center.Z)};
#endif
    // SetDrawTransform already validated and narrowed the basis. Only the
    // translation depends on the anchor. Take it from the original doubles,
    // never from the view-relative floats. Culled plants can defer rebasing.
    InstanceVertex vertex{object.Model,object.Normal};
    if(object.Vegetation)vertex.Model=RenderSpace::GpuMatrix(anchor.RelativeModel(object.WorldModel));
    else {
        const auto p=anchor.Point(center);
        vertex.Model(0,3)=p.X;
        vertex.Model(1,3)=p.Y;
        vertex.Model(2,3)=p.Z;
    }
    vertex.Normal(0,3)=float(anchor.Origin.X);
    vertex.Normal(1,3)=float(anchor.Origin.Y);
    vertex.Normal(2,3)=float(anchor.Origin.Z);
    if(object.Vegetation) {
        const auto& cell=*object.Vegetation->Cell;
        const auto& p=cell.PlantOrigins[object.PlantOrdinal];
        const auto root=cell.World.TransformPoint({p.X,p.Y,p.Z});
        // Affine bottom-row entries are free in the GPU position stream.
        // Time varies in the pass uniform, never in this resident payload.
        vertex.Model(3,0)=float(object.WorldModel.Translation().Y-root.Y);
        vertex.Model(3,1)=VegetationCoverage::WindPhase(root);
    }
    return vertex;
}

bool Renderer::LayoutResidentInstances(bool streaming) {
    // Keep ordinary meshes (including skins) in a dense prefix when streaming.
    // Thus an intervening cell can leave without moving any palette addresses.
    constexpr auto limit=std::numeric_limits<std::uint32_t>::max()/sizeof(InstanceVertex);
    if(_SceneObjects.size()>limit)return Fail("Resident instance slot limit exceeded");
    _ColorInstanceBatchesKnown=false;
    _ChangedInstanceTransforms.clear();
    _ResidentSlots=_SceneObjects.size();
    if(!_ResidentSlots) {
        _InstanceTransforms.clear();
        _ResidentWritten.clear();
    }
    if(!streaming) {
        _ResidentRanges.clear();
        for(auto& [id,cell]:_VegetationCells)cell.ResidentFirst=static_cast<std::uint32_t>(cell.First);
        _InstanceTransformsDirty=true;
        return true;
    }
    std::uint32_t prefix=0;
    if(!_SceneObjectIndices.empty())for(auto& object:_SceneObjects)if(!object.Vegetation) {
        object.MeshSlot=prefix++;
        if(!_InstanceTransformsDirty)_ChangedInstanceTransforms.push_back(object.InstanceIndex);
    }
    const auto capacity=_InstanceTransformsBuffer?_InstanceTransformsBuffer->GetSize()/sizeof(InstanceVertex):0;
    bool compact=_InstanceTransformsDirty||_ResidentSlots>capacity;
    std::vector<ResidentRange> occupied,free;
    constexpr auto none=std::numeric_limits<std::uint32_t>::max();
    if(!compact) {
        // Release departing blocks before first-fit allocation. Neither the
        // high-water mark nor fragmentation can force unbounded buffer growth.
        for(auto& [id,cell]:_VegetationCells) {
            const auto previous=_ResidentRanges.find(id);
            cell.ResidentFirst=none;
            if(previous==_ResidentRanges.end())continue;
            const auto range=previous->second;
            if(range.First<prefix||range.Count!=cell.LocalTransforms.size()||!range.Count)continue;
            cell.ResidentFirst=range.First;
            occupied.push_back(range);
        }
        std::sort(occupied.begin(),occupied.end(),[](auto a,auto b){return a.First<b.First;});
        auto cursor=prefix;
        for(const auto range:occupied) {
            if(range.First>cursor)free.push_back({cursor,range.First-cursor});
            cursor=range.First+range.Count;
        }
        if(cursor<capacity)free.push_back({cursor,std::uint32_t(capacity-cursor)});
        for(auto& [id,cell]:_VegetationCells)if(cell.ResidentFirst==none) {
            const auto count=std::uint32_t(cell.LocalTransforms.size());
            if(!count){cell.ResidentFirst=0;continue;}
            const auto span=std::find_if(free.begin(),free.end(),[&](auto range){return range.Count>=count;});
            if(span==free.end()){compact=true;break;}
            cell.ResidentFirst=span->First;
            span->First+=count;
            span->Count-=count;
            cell.Retained=false;
        }
    }
    _ResidentRanges.clear();
    _ResidentSlots=prefix;
    for(auto& [id,cell]:_VegetationCells) {
        const auto count=std::uint32_t(cell.LocalTransforms.size());
        if(compact)cell.ResidentFirst=std::uint32_t(_ResidentSlots);
        else if(!cell.Retained) {
            for(std::uint32_t i=0;i<count;++i)
                _ChangedInstanceTransforms.push_back(std::uint32_t(cell.First+i));
        }
        _ResidentSlots=std::max(_ResidentSlots,std::size_t(cell.ResidentFirst)+count);
        _ResidentRanges.emplace(id,ResidentRange{cell.ResidentFirst,count});
    }
    _InstanceTransformsDirty=compact;
    if(compact)_ChangedInstanceTransforms.clear();
    return true;
}

bool Renderer::UploadResidentInstances(GRHI::ICommandBuffer& command) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/instance_transform_upload");
    if(_SceneObjects.empty())return true;
    const auto requiredBytes=_ResidentSlots*sizeof(InstanceVertex);
    if(!_InstanceTransformsDirty&&_ChangedInstanceTransforms.empty())return true;
    _InstanceTransforms.resize(_ResidentSlots);
    _ResidentWritten.resize(_ResidentSlots);
    // Never store sparse GPU offsets in the dense CPU change journal, even
    // temporarily. An upload or allocation may fail before this frame ends.
    std::vector<std::uint32_t> changes;
    if(!_InstanceTransformsDirty) {
        // A version change can alter only materials, instance IDs or a subset
        // of a cell. Compare the final packed transforms, including wind anchors.
        // Slots in unused buffer capacity have no defined contents yet.
        changes.reserve(_ChangedInstanceTransforms.size());
        for(const auto index:_ChangedInstanceTransforms) {
            const auto& object=_SceneObjects[index];
            const auto slot=object.ResidentSlot();
            const auto vertex=ResidentTransform(object);
            if(_ResidentWritten[slot]&&std::memcmp(&_InstanceTransforms[slot],&vertex,sizeof(vertex))==0)continue;
            _InstanceTransforms[slot]=vertex;
            _ResidentWritten[slot]=1;
            changes.push_back(slot);
        }
        std::sort(changes.begin(),changes.end());
        changes.erase(std::unique(changes.begin(),changes.end()),changes.end());
    }
    // When most instances move, replace the backing allocation as a whole.
    // Patching the same GPU buffer would wait for the previous frame's reads.
    if(_InstanceTransformsDirty||changes.size()>_SceneObjects.size()/2) {
        if(_InstanceTransformsDirty)for(const auto& object:_SceneObjects)
            _InstanceTransforms[object.ResidentSlot()]=ResidentTransform(object);
        _InstanceTransformsDirty=true;
        if(!ReserveInstanceBuffer(_Device,_InstanceTransformsBuffer,requiredBytes,GRHI::BufferUsage::GraphicsStorageRead))
            return Fail(DeviceError("Allocate resident instance transform buffer"));
        const GRHI::BufferUpload upload{_InstanceTransformsBuffer,0,_InstanceTransforms.data(),requiredBytes,true};
        if(!command.UploadBuffers(&upload,1))return Fail(DeviceError("Upload resident instance transforms"));
        std::fill(_ResidentWritten.begin(),_ResidentWritten.end(),1);
        ++_Statistics.InstanceBufferUploads;
        _Statistics.InstanceTransformUploadBytes=requiredBytes;
    }else if(!changes.empty()) {
        std::vector<GRHI::BufferUpload> uploads;
        std::size_t uploadedBytes=0;
        // A partially moving group can produce hundreds of tiny copy commands.
        // Bridge short gaps only from the authoritative CPU mirror. Never cross
        // unwritten slots or pay for more than half as many additional records.
        constexpr std::size_t maxGapBytes=512;
        std::size_t spare=changes.size()>=32?changes.size()/2:0;
        for(std::size_t start=0;start<changes.size();) {
            const auto first=changes[start];
            auto end=start+1;
            while(end<changes.size()) {
                const auto next=changes[end-1]+1;
                const auto gap=changes[end]-next;
                if(gap) {
                    if(gap>spare||gap>maxGapBytes/sizeof(InstanceVertex))break;
                    if(std::find(_ResidentWritten.begin()+next,_ResidentWritten.begin()+changes[end],0)!=
                        _ResidentWritten.begin()+changes[end])break;
                    spare-=gap;
                }
                ++end;
            }
            const auto bytes=(changes[end-1]-first+1)*sizeof(InstanceVertex);
            // Cycle must remain false: other blocks in this allocation are live.
            uploads.push_back({_InstanceTransformsBuffer,first*sizeof(InstanceVertex),_InstanceTransforms.data()+first,bytes,false});
            uploadedBytes+=bytes;
            start=end;
        }
        GAMESPROUT_FRAME_COUNT(Runtime,"render/transform_upload_regions",uploads.size());
        GAMESPROUT_FRAME_COUNT(Runtime,"render/transform_gap_bytes",uploadedBytes-changes.size()*sizeof(InstanceVertex));
        // A failed GRHI command cannot accept a retry. Preserve the first
        // error and rebuild the complete mirror on the next valid command.
        if(!command.UploadBuffers(uploads.data(),static_cast<std::uint32_t>(uploads.size()))) {
            InvalidateInstanceUploads();
            return Fail(DeviceError("Upload changed instance transforms"));
        }
        _Statistics.InstanceTransformUploadBytes=uploadedBytes;
        ++_Statistics.InstanceBufferUploads;
    }
    _InstanceTransformsDirty=false;
    _ChangedInstanceTransforms.clear();
    return true;
}

bool Renderer::UploadInstanceStream(GRHI::ICommandBuffer& command,InstanceStream& stream) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/instance_visibility_upload");
    if(stream.Indices.empty()||stream.Indices==stream.Uploaded)return true;
    const auto bytes=stream.Indices.size()*sizeof(std::uint32_t);
    if(!ReserveInstanceBuffer(_Device,stream.Buffer,bytes,GRHI::BufferUsage::Vertex))
        return Fail(DeviceError("Allocate visible instance index buffer"));
    const GRHI::BufferUpload upload{stream.Buffer,0,stream.Indices.data(),bytes,true};
    if(!command.UploadBuffers(&upload,1))return Fail(DeviceError("Upload visible instance indices"));
    stream.Uploaded=stream.Indices;
    ++_Statistics.InstanceBufferUploads;
    _Statistics.InstanceVisibilityUploadBytes+=bytes;
    return true;
}

bool Renderer::PrepareSingleInstanceIndices() {
    const auto count=_SceneObjects.size();
    const std::uint64_t capacity=_SingleInstanceIndicesBuffer?_SingleInstanceIndicesBuffer->GetSize()/sizeof(std::uint32_t):0;
    if(count<=capacity)return true;
    constexpr std::uint64_t maximum=std::numeric_limits<std::uint32_t>::max()/sizeof(std::uint32_t);
    if(count>maximum)return Fail("Scene exceeds the resident instance index buffer limit");
    const auto grownCapacity=std::max<std::uint64_t>(count,std::min(maximum,capacity+capacity/2));
    std::vector<std::uint32_t> indices(static_cast<std::size_t>(grownCapacity));
    std::iota(indices.begin(),indices.end(),std::uint32_t{0});
    const auto bytes=indices.size()*sizeof(std::uint32_t);
    // These indices are immutable and initialized independently of the frame command.
    const GRHI::BufferInitialData initial{indices.data(),bytes};
    auto* buffer=_Device.CreateBuffer({bytes,GRHI::BufferUsage::Vertex,false},&initial);
    if(!buffer)return Fail(DeviceError("Allocate single instance index buffer"));
    delete _SingleInstanceIndicesBuffer;
    _SingleInstanceIndicesBuffer=buffer;
    return true;
}

std::uint32_t Renderer::BindResidentInstances(GRHI::IRenderPass& pass,const DrawObject& object,
    const InstanceStream& stream,std::size_t indexOffset) const {
    // Built-in pipelines consume one explicit uint per instance, without a
    // shader instance-ID builtin. Select the range at draw time so adjacent
    // draws can share the binding. Allocation caps the byte span at UINT32_MAX.
    const bool streamed=indexOffset!=NoInstanceStream;
    pass.SetVertexBuffer(1,streamed?stream.Buffer:_SingleInstanceIndicesBuffer,0);
    pass.SetVertexStorageBuffer(0,_InstanceTransformsBuffer);
    if(object.Skinned) {
        pass.SetVertexStorageBuffer(1,_SkinPaletteOffsetsBuffer);
        pass.SetVertexStorageBuffer(2,_SkinPaletteBuffer);
    }
    return streamed?static_cast<std::uint32_t>(indexOffset):object.ResidentSlot();
}

void Renderer::PackSkinMatrices(const Mat4* source,InstanceBoneMatrix* destination,std::uint32_t count) noexcept {
    // Instanced skinning uses xyz of the transformed position and the
    // linear part for normals. Preserve all of those coefficients.
    for(std::uint32_t i=0;i<count;++i) {
        const auto& m=source[i].Data;
        destination[i]={{m[0],m[4],m[8],m[12]},{m[1],m[5],m[9],m[13]},{m[2],m[6],m[10],m[14]}};
    }
}

bool Renderer::UploadSkinPalettes(GRHI::ICommandBuffer& command) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/skin_palette_upload");
    if(_SkinnedDraws.empty())return true;
    bool layoutChanged=_SkinPaletteLayoutDirty;
    std::size_t firstOffset=_SkinPaletteOffsets.size(),offsetEnd=0;
    if(!layoutChanged&&_SkinPaletteRemap) {
        // Rebind moved slots without touching the palettes already on the
        // GPU. Append growing/new skins only within existing buffer space.
        // When it runs out, compact live ranges before considering growth.
        auto used=_SkinPaletteMatrices.size();
        const auto capacity=_SkinPaletteBuffer?_SkinPaletteBuffer->GetSize()/sizeof(InstanceBoneMatrix):0;
        for(auto& skin:_SkinnedDraws) {
            auto& object=_SceneObjects[skin.ObjectIndex];
            const auto count=object.SkinMatrices.size();
            if(object.SkinPoseReady&&count>skin.PaletteCapacity) {
                if(used>capacity||count>capacity-used) {
                    layoutChanged=true;
                    break;
                }
                skin.PaletteBegin=static_cast<std::uint32_t>(used);
                skin.PaletteCapacity=static_cast<std::uint32_t>(count);
                used+=count;
                object.SkinUploadDirty=true;
            }
            if(!skin.PaletteCapacity)continue;
            const std::size_t slot=object.ResidentSlot();
            if(slot>=_SkinPaletteOffsets.size())_SkinPaletteOffsets.resize(slot+1);
            else if(_SkinPaletteOffsets[slot]==skin.PaletteBegin)continue;
            _SkinPaletteOffsets[slot]=skin.PaletteBegin;
            firstOffset=std::min(firstOffset,slot);
            offsetEnd=std::max(offsetEnd,slot+1);
        }
        if(!layoutChanged)_SkinPaletteMatrices.resize(used);
    }
    if(layoutChanged) {
        _SkinPaletteOffsets.assign(_SceneObjects.size(),0);
        constexpr auto maxMatrices=std::numeric_limits<std::uint32_t>::max()/sizeof(InstanceBoneMatrix);
        std::uint32_t matrixCount=0;
        for(auto& skinned:_SkinnedDraws) {
            const auto& object=_SceneObjects[skinned.ObjectIndex];
            skinned.PaletteBegin=matrixCount;
            skinned.PaletteCapacity=0;
            if(!object.SkinPoseReady)continue;
            if(object.SkinMatrices.size()>maxMatrices-matrixCount)
                return Fail("Skinned instance palette exceeds the storage buffer limit");
            _SkinPaletteOffsets[object.ResidentSlot()]=matrixCount;
            skinned.PaletteCapacity=static_cast<std::uint32_t>(object.SkinMatrices.size());
            matrixCount+=skinned.PaletteCapacity;
        }
        _SkinPaletteMatrices.resize(matrixCount);
    }
    _SkinPaletteRemap=false;
    if(_SkinPaletteMatrices.empty()) {
        _SkinPaletteLayoutDirty=false;
        return true;
    }
    const auto offsetBytes=_SkinPaletteOffsets.size()*sizeof(std::uint32_t);
    if(layoutChanged||!_SkinPaletteOffsetsBuffer||offsetBytes>_SkinPaletteOffsetsBuffer->GetSize()) {
        firstOffset=0;
        offsetEnd=_SkinPaletteOffsets.size();
    }
    const auto updatedOffsets=offsetEnd>firstOffset?(offsetEnd-firstOffset)*sizeof(std::uint32_t):0;
    // The ranges are disjoint. A growing skin may be appended out of
    // order, so coalesce only when one span starts at the exact prior end.
    auto* objects=_SceneObjects.data();
    const auto* offsets=_SkinPaletteOffsets.data();
    auto* packed=_SkinPaletteMatrices.data();
    constexpr std::size_t minimumParallelMatrices=8192;
    auto& ranges=_SkinPalettePackRanges;
    ranges.clear();
    std::size_t dirtyMatrixCount=0;
    for(const auto& skinned:_SkinnedDraws) {
        const auto& object=objects[skinned.ObjectIndex];
        if(!object.SkinPoseReady||(!layoutChanged&&!object.SkinUploadDirty))continue;
        const auto begin=offsets[object.ResidentSlot()];
        const auto count=static_cast<std::uint32_t>(object.SkinMatrices.size());
        if(!count)continue;
        ranges.push_back({skinned.ObjectIndex,begin,count});
        dirtyMatrixCount+=count;
    }
    if(ranges.empty()&&!updatedOffsets)return true;
    {
        struct PackWork {
            const SkinPalettePackRange* Ranges;
            const DrawObject* Objects;
            InstanceBoneMatrix* Destination;
        } work{ranges.data(),objects,packed};
        const auto packRanges=[](void* context,std::size_t begin,std::size_t end) noexcept {
            const auto& batch=*static_cast<const PackWork*>(context);
            for(auto i=begin;i<end;++i) {
                const auto& range=batch.Ranges[i];
                PackSkinMatrices(batch.Objects[range.ObjectIndex].SkinMatrices.data(),batch.Destination+range.Begin,range.Count);
            }
        };
        // Layout gives each drawable its own range. The worker batch joins
        // before touching dirty flags, upload spans, or the graphics device.
        if(dirtyMatrixCount>=minimumParallelMatrices&&_Runtime.GetRenderWorkers().WorkerCount()!=0) {
            GAMESPROUT_FRAME_COUNT(Runtime, "render/skin_palette_worker_jobs", dirtyMatrixCount);
            GAMESPROUT_FRAME_SCOPE(Runtime, "render/skin_palette_worker_batch");
            _Runtime.GetRenderWorkers().RunBlocks(ranges.size(),&work,packRanges);
        } else packRanges(&work,0,ranges.size());
    }
    // Repack and retry the full palette if this upload cannot be recorded.
    _SkinPaletteLayoutDirty=true;
    const auto matrixBytes=_SkinPaletteMatrices.size()*sizeof(InstanceBoneMatrix);
    if(!ReserveInstanceBuffer(_Device,_SkinPaletteOffsetsBuffer,offsetBytes,GRHI::BufferUsage::GraphicsStorageRead)||
       !ReserveInstanceBuffer(_Device,_SkinPaletteBuffer,matrixBytes,GRHI::BufferUsage::GraphicsStorageRead))
        return Fail(DeviceError("Allocate skinned instance buffers"));
    // Limit stack use and batch the descriptions, never the number of
    // changes. A partial update must not cycle away untouched GPU data.
    std::array<GRHI::BufferUpload,64> uploads;
    std::uint32_t uploadCount=0;
    std::size_t regions=0;
    const auto flush=[&] {
        if(!command.UploadBuffers(uploads.data(),uploadCount))return Fail(DeviceError("Upload skinned instance palettes"));
        regions+=uploadCount;
        uploadCount=0;
        return true;
    };
    if(updatedOffsets)uploads[uploadCount++]={_SkinPaletteOffsetsBuffer,firstOffset*sizeof(std::uint32_t),
        _SkinPaletteOffsets.data()+firstOffset,updatedOffsets,updatedOffsets==offsetBytes};
    if(dirtyMatrixCount==_SkinPaletteMatrices.size()) {
        uploads[uploadCount++]={_SkinPaletteBuffer,0,packed,matrixBytes,true};
    } else for(std::size_t i=0;i<ranges.size();) {
        const auto begin=ranges[i].Begin;
        auto end=begin+ranges[i].Count;
        while(++i<ranges.size()&&ranges[i].Begin==end)end+=ranges[i].Count;
        if(uploadCount==uploads.size()&&!flush())return false;
        uploads[uploadCount++]={_SkinPaletteBuffer,begin*sizeof(InstanceBoneMatrix),
            packed+begin,(end-begin)*sizeof(InstanceBoneMatrix),false};
    }
    if(!flush())return false;
    GAMESPROUT_FRAME_COUNT(Runtime,"render/skin_palette_regions",regions);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/skin_palette_layout_bytes",updatedOffsets);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/skin_palette_repacked",layoutChanged?1:0);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/skin_palette_resident_bytes",matrixBytes);
    ++_Statistics.InstanceBufferUploads;
    _Statistics.InstanceSkinPaletteUploadBytes+=dirtyMatrixCount*sizeof(InstanceBoneMatrix)+updatedOffsets;
    for(const auto& range:ranges)objects[range.ObjectIndex].SkinUploadDirty=false;
    ranges.clear();
    _SkinPaletteLayoutDirty=false;
    return true;
}

bool Renderer::PrepareColorInstances(GRHI::ICommandBuffer& command,const FrameView& view) {
    if(_HasMorphs&&!RecordMorphDraws(command))return false;
    const bool rebuild=!_ColorInstanceBatchesKnown||_ColorInstancingEnabled!=view.EnableGPUInstancing;
    if(rebuild) {
        // Probe choices are known only after the material sort.
        // Keep opaque vegetation with identical lighting together even when
        // adjacent authored plants alternate between lighting volumes.
        if(!_VegetationCells.empty()&&!_ReflectionProbeSettings.empty()) {
            for(std::size_t begin=0;begin<_PreparedDraws.size();) {
                const auto& first=_PreparedDraws[begin];
                if(!first.Object->Vegetation||first.Material->ShadingModel!=MaterialShadingModel::Lit){++begin;continue;}
                auto end=begin+1;
                while(end<_PreparedDraws.size()) {
                    const auto& next=_PreparedDraws[end];
                    if(!next.Object->Vegetation||next.Material!=first.Material||next.Mesh!=first.Mesh||
                       next.Section.FirstIndex!=first.Section.FirstIndex||next.Section.IndexCount!=first.Section.IndexCount||
                       next.Object->Negative!=first.Object->Negative||next.Object->Layer!=first.Object->Layer||
                       next.Object->ReceiveShadows!=first.Object->ReceiveShadows)break;
                    ++end;
                }
                const auto byLighting=[](const PreparedDraw& a,const PreparedDraw& b) {
                    return a.ReflectionProbeIndex<b.ReflectionProbeIndex;
                };
                auto range=_PreparedDraws.begin()+begin,last=_PreparedDraws.begin()+end;
                if(!std::is_sorted(range,last,byLighting))std::stable_sort(range,last,byLighting);
                begin=end;
            }
        }
        _ColorInstances.Indices.clear();
        PrepareInstanceBatches(_PreparedDraws,view.EnableGPUInstancing,_ColorInstanceDraws,_ColorInstances.Indices);
        _ColorInstanceBatchesKnown=true;
        _ColorInstancingEnabled=view.EnableGPUInstancing;
    }
    if(_HasMaterialOverrides&&!PrepareInstanceTints(command,rebuild))return false;
    const bool hasVegetation=!_VegetationCells.empty();
    if((_HasStorageSkin||_HasShaderSkin)&&!PrepareSingleInstanceIndices())return false;
    if(view.EnableGPUInstancing||_HasStorageSkin||_HasShaderSkin||hasVegetation)
        return UploadResidentInstances(command)&&UploadSkinPalettes(command)&&
            ((!view.EnableGPUInstancing&&!hasVegetation)||UploadInstanceStream(command,_ColorInstances));
    if(!_ChangedInstanceTransforms.empty()) {
        _InstanceTransformsDirty=true;
        _ChangedInstanceTransforms.clear();
    }
    return true;
}

bool Renderer::DrawPrepared(GRHI::IRenderPass& pass,const std::vector<PreparedDraw>& draws,const FrameView& view,
    const MeshProjection& projection,GRHI::TextureFormat format,const std::vector<DirectionalLight>& lights,
    const RenderEnvironment::Uniform& environment,const EnvironmentGPU* reflections) {
    for(const auto& batch:_ColorInstanceDraws) {
        const auto& draw=draws[batch.First];
        if(draw.Shader) {
            if(!DrawShaderMaterial(pass,*draw.CachedMaterial,*draw.Shader,*draw.Mesh,draw.Material->Shader,
                draw.Section,*draw.Object,projection,format))return false;
            ++_Statistics.DrawCalls;_Statistics.Triangles+=draw.Section.IndexCount/3;
            continue;
        }
        if(!DrawBuiltin(pass,draw,view,projection,format,lights,environment,reflections,batch.IndexOffset,batch.Count,false,false,batch.Tinted))
            return false;
        if(batch.Count>1) {
            ++_Statistics.InstancedDrawCalls;_Statistics.InstancedInstances+=batch.Count;
            _Statistics.SavedDrawCalls+=batch.Count-1;
            if(draw.Object->Skinned) {
                ++_Statistics.SkinnedInstancedDrawCalls;
                _Statistics.SkinnedInstancedInstances+=batch.Count;
            }
        }
    }
    return true;
}
}
