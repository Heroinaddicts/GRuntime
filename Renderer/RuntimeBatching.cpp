#include "RuntimeRenderer.h"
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
    const auto leftMaterial=left.CachedMaterial?left.CachedMaterial->SortRank:0;
    const auto rightMaterial=right.CachedMaterial?right.CachedMaterial->SortRank:0;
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

void Renderer::SortPrepared(std::vector<PreparedDraw>& draws) {
    // Queue class always wins over material priority. Transparent draws remain
    // back-to-front inside each priority; custom vertex/depth programs are not
    // assumed order independent and remain barriers to opaque state sorting.
    std::stable_sort(draws.begin(),draws.end(),PriorityAndDepthBefore);
    for(std::size_t begin=0;begin<draws.size();) {
        if(draws[begin].Transparent||draws[begin].Shader){++begin;continue;}
        std::size_t end=begin+1;
        while(end<draws.size()&&!draws[end].Transparent&&!draws[end].Shader&&
            draws[end].Material->SortingPriority==draws[begin].Material->SortingPriority)++end;
        std::stable_sort(draws.begin()+begin,draws.begin()+end,OpaqueDrawBefore);
        begin=end;
    }
}

namespace {
// SDL buffers take a 32-bit size. Capacity grows with scene data and never
// triggers eviction based on camera visibility or elapsed frames.
bool ReserveInstanceBuffer(GRHI::IDevice& device,GRHI::IBuffer*& buffer,
    std::size_t bytes,GRHI::BufferUsage usage) {
    if(buffer&&buffer->GetSize()>=bytes)return true;
    constexpr std::uint64_t maximum=std::numeric_limits<std::uint32_t>::max();
    if(bytes>maximum)return false;
    const std::uint64_t oldSize=buffer?buffer->GetSize():0;
    GRHI::BufferDesc description;
    description.Size=std::max<std::uint64_t>(bytes,std::min(maximum,oldSize+oldSize/2));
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
    _ChangedInstanceTransforms.clear();
    _SkinPaletteLayoutDirty=true;
    _ColorInstances.Uploaded.clear();
    _StaticShadowInstances.Uploaded.clear();
    _DynamicShadowInstances.Uploaded.clear();
    _SpotShadowInstances.Uploaded.clear();
}

void Renderer::ClearInstanceBuffers() {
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

void Renderer::PrepareInstanceBatches(const std::vector<PreparedDraw>& draws,bool enabled,
    std::vector<InstanceDraw>& batches,std::vector<std::uint32_t>& indices) const {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/instance_batches");
    batches.clear();
    for(std::size_t begin=0;begin<draws.size();) {
        const auto& draw=draws[begin];
        // The base and its weight passes must remain consecutive even when
        // several channels reference the same material on the same mesh.
        const bool eligible=(draw.Object->Vegetation||(enabled&&draw.Material->EnableGPUInstancing))&&!draw.Transparent&&!draw.Shader&&
            !draw.Mesh->TerrainChannels;
        std::size_t end=begin+1;
        if(eligible)while(end<draws.size()) {
            const auto& next=draws[end];
            if(next.Shader||next.Transparent||next.Object->Skinned!=draw.Object->Skinned||
                bool(next.Object->Vegetation)!=bool(draw.Object->Vegetation)||
                (!next.Object->Vegetation&&(!enabled||!next.Material->EnableGPUInstancing))||
                next.Mesh!=draw.Mesh||next.Section.FirstIndex!=draw.Section.FirstIndex||
                next.Section.IndexCount!=draw.Section.IndexCount||next.Object->Negative!=draw.Object->Negative)break;
            if(next.Material!=draw.Material||next.Object->Layer!=draw.Object->Layer||
                (draw.Material->ShadingModel==MaterialShadingModel::Lit&&
                    (next.Object->ReceiveShadows!=draw.Object->ReceiveShadows||next.LocalLightIndices!=draw.LocalLightIndices||
                     next.ReflectionProbeIndex!=draw.ReflectionProbeIndex)))break;
            ++end;
        }
        const auto count=static_cast<std::uint32_t>(end-begin);
        batches.push_back({begin,count,indices.size()});
        if(count>1||draw.Object->Vegetation)for(auto index=begin;index<end;++index)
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
    InstanceVertex vertex{RenderSpace::GpuMatrix(anchor.RelativeModel(object.WorldModel)),object.Normal};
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
        if(!ReserveInstanceBuffer(_Device,_InstanceTransformsBuffer,requiredBytes,GRHI::BufferUsage::VertexStorage))
            return Fail(DeviceError("Allocate resident instance transform buffer"));
        const GRHI::BufferUpload upload{_InstanceTransformsBuffer,0,_InstanceTransforms.data(),requiredBytes,true};
        if(!command.UploadBuffers(&upload,1))return Fail(DeviceError("Upload resident instance transforms"));
        std::fill(_ResidentWritten.begin(),_ResidentWritten.end(),1);
        ++_Statistics.InstanceBufferUploads;
        _Statistics.InstanceTransformUploadBytes=requiredBytes;
    }else if(!changes.empty()) {
        std::vector<GRHI::BufferUpload> uploads;
        std::size_t uploadedBytes=0;
        for(std::size_t start=0;start<changes.size();) {
            const auto first=changes[start];
            auto end=start+1;
            while(end<changes.size()&&changes[end]==changes[end-1]+1)++end;
            const auto bytes=(end-start)*sizeof(InstanceVertex);
            // Cycle must remain false: other blocks in this allocation are live.
            uploads.push_back({_InstanceTransformsBuffer,first*sizeof(InstanceVertex),_InstanceTransforms.data()+first,bytes,false});
            uploadedBytes+=bytes;
            start=end;
        }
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

void Renderer::BindResidentInstances(GRHI::IRenderPass& pass,const DrawObject& object,
    const InstanceStream& stream,std::size_t indexOffset,std::uint32_t instanceCount) const {
    if(instanceCount>1||object.Vegetation)pass.SetVertexBuffer(1,stream.Buffer,indexOffset*sizeof(std::uint32_t));
    else pass.SetVertexBuffer(1,_SingleInstanceIndicesBuffer,object.ResidentSlot()*sizeof(std::uint32_t));
    pass.SetVertexStorageBuffer(0,_InstanceTransformsBuffer);
    if(object.Skinned) {
        pass.SetVertexStorageBuffer(1,_SkinPaletteOffsetsBuffer);
        pass.SetVertexStorageBuffer(2,_SkinPaletteBuffer);
    }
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
    const bool layoutChanged=_SkinPaletteLayoutDirty;
    if(layoutChanged) {
        // Pose changes keep a drawable's bone count and offset in the resident palette.
        _SkinPaletteOffsets.assign(_SceneObjects.size(),0);
        constexpr auto maxMatrices=std::numeric_limits<std::uint32_t>::max()/sizeof(InstanceBoneMatrix);
        std::uint32_t matrixCount=0;
        for(const auto& skinned:_SkinnedDraws) {
            const auto& object=_SceneObjects[skinned.ObjectIndex];
            if(!object.SkinPoseReady)continue;
            if(object.SkinMatrices.size()>maxMatrices-matrixCount)
                return Fail("Skinned instance palette exceeds the storage buffer limit");
            _SkinPaletteOffsets[object.ResidentSlot()]=matrixCount;
            matrixCount+=static_cast<std::uint32_t>(object.SkinMatrices.size());
        }
        _SkinPaletteMatrices.resize(matrixCount);
    }
    if(_SkinPaletteMatrices.empty()) {
        _SkinPaletteLayoutDirty=false;
        return true;
    }
    // Matrices for each drawable have stable offsets until scene membership or its mesh changes.
    // Merge adjacent dirty spans. For many separate spans, one full upload is cheaper.
    struct Span { std::uint32_t Begin,End; };
    constexpr std::size_t maxSpans=32;
    std::array<Span,maxSpans> spans;
    std::size_t spanCount=0;
    bool fullUpload=layoutChanged;
    auto* objects=_SceneObjects.data();
    const auto* offsets=_SkinPaletteOffsets.data();
    auto* packed=_SkinPaletteMatrices.data();
    constexpr std::size_t minimumParallelMatrices=8192;
    auto& workers=_Runtime.GetRenderWorkers();
    const bool collectRanges=_SkinPaletteMatrices.size()>=minimumParallelMatrices&&workers.WorkerCount()!=0;
    auto& ranges=_SkinPalettePackRanges;
    std::size_t dirtyMatrixCount=0;
    if(collectRanges) {
        ranges.clear();
        ranges.reserve(_SkinnedDraws.size());
    }
    const auto finishRange=[&](DrawObject& object,std::uint32_t begin,std::uint32_t count) {
        object.SkinUploadDirty=false;
        if(fullUpload)return;
        const auto end=begin+count;
        if(spanCount&&spans[spanCount-1].End==begin)spans[spanCount-1].End=end;
        else if(spanCount==maxSpans)fullUpload=true;
        else spans[spanCount++]={begin,end};
    };
    for(const auto& skinned:_SkinnedDraws) {
        auto& object=objects[skinned.ObjectIndex];
        if(!object.SkinPoseReady||(!layoutChanged&&!object.SkinUploadDirty))continue;
        const auto begin=offsets[object.ResidentSlot()];
        const auto count=static_cast<std::uint32_t>(object.SkinMatrices.size());
        if(collectRanges) {
            ranges.push_back({skinned.ObjectIndex,begin,count});
            dirtyMatrixCount+=count;
        } else {
            PackSkinMatrices(object.SkinMatrices.data(),packed+begin,count);
            finishRange(object,begin,count);
        }
    }
    if(collectRanges&&!ranges.empty()) {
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
        if(dirtyMatrixCount>=minimumParallelMatrices) {
            GAMESPROUT_FRAME_COUNT(Runtime, "render/skin_palette_worker_jobs", dirtyMatrixCount);
            GAMESPROUT_FRAME_SCOPE(Runtime, "render/skin_palette_worker_batch");
            workers.RunBlocks(ranges.size(),&work,packRanges);
        } else packRanges(&work,0,ranges.size());
        for(const auto& range:ranges)finishRange(objects[range.ObjectIndex],range.Begin,range.Count);
        ranges.clear();
    }
    if(!fullUpload&&!spanCount)return true;
    // Repack and retry the full palette if this upload cannot be recorded.
    _SkinPaletteLayoutDirty=true;
    const auto offsetBytes=_SkinPaletteOffsets.size()*sizeof(std::uint32_t);
    const auto matrixBytes=_SkinPaletteMatrices.size()*sizeof(InstanceBoneMatrix);
    if(!ReserveInstanceBuffer(_Device,_SkinPaletteOffsetsBuffer,offsetBytes,GRHI::BufferUsage::VertexStorage)||
       !ReserveInstanceBuffer(_Device,_SkinPaletteBuffer,matrixBytes,GRHI::BufferUsage::VertexStorage))
        return Fail(DeviceError("Allocate skinned instance buffers"));
    std::array<GRHI::BufferUpload,maxSpans+1> uploads;
    std::uint32_t uploadCount=0;
    if(layoutChanged)uploads[uploadCount++]={_SkinPaletteOffsetsBuffer,0,_SkinPaletteOffsets.data(),offsetBytes,true};
    if(fullUpload)uploads[uploadCount++]={_SkinPaletteBuffer,0,_SkinPaletteMatrices.data(),matrixBytes,true};
    else for(std::size_t i=0;i<spanCount;++i) {
        const auto [begin,end]=spans[i];
        uploads[uploadCount++]={_SkinPaletteBuffer,begin*sizeof(InstanceBoneMatrix),
            _SkinPaletteMatrices.data()+begin,(end-begin)*sizeof(InstanceBoneMatrix)};
    }
    if(!command.UploadBuffers(uploads.data(),uploadCount))return Fail(DeviceError("Upload skinned instance palettes"));
    ++_Statistics.InstanceBufferUploads;
    for(std::uint32_t i=0;i<uploadCount;++i)_Statistics.InstanceSkinPaletteUploadBytes+=uploads[i].Size;
    _SkinPaletteLayoutDirty=false;
    return true;
}

bool Renderer::PrepareColorInstances(GRHI::ICommandBuffer& command,const FrameView& view) {
    if(!_ColorInstanceBatchesKnown||_ColorInstancingEnabled!=view.EnableGPUInstancing) {
        // Probe and local-light choices are known only after the material sort.
        // Keep opaque vegetation with identical lighting together even when
        // adjacent authored plants alternate between lighting volumes.
        if(!_VegetationCells.empty()&&(_HadLocalLighting||!_ReflectionProbeSettings.empty())) {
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
                    return std::tie(a.LocalLightIndices,a.ReflectionProbeIndex)<std::tie(b.LocalLightIndices,b.ReflectionProbeIndex);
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
    const bool hasVegetation=!_VegetationCells.empty();
    if(_HasStorageSkin&&!PrepareSingleInstanceIndices())return false;
    if(view.EnableGPUInstancing||_HasStorageSkin||hasVegetation)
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
        if(!DrawBuiltin(pass,draw,view,projection,format,lights,environment,reflections,batch.IndexOffset,batch.Count))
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
