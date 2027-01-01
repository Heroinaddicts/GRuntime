#include "RuntimeRenderer.h"
#include "RuntimeCellVisibility.h"
#include "Components/LightComponent.h"
#include "RuntimeShadowsMath.h"
#include "RuntimeShadowVisibility.h"
#include "RuntimeShadowOrder.h"
#include "RuntimeRenderWorkers.h"
#include "GRuntime.h"
#include "Scene.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace GRuntime {
namespace {
struct ShadowPassScope {
    GRHI::ICommandBuffer& Command;
    GRHI::IRenderPass* Pass;
    ~ShadowPassScope(){if(Pass)Command.EndRenderPass(Pass);}
};
bool SameShadowProjection(const CameraSettings& x,const CameraSettings& y) {
    return x.Projection==y.Projection&&x.VerticalFovRadians==y.VerticalFovRadians&&
        x.OrthographicHeight==y.OrthographicHeight&&x.NearPlane==y.NearPlane&&
        x.FarPlane==y.FarPlane&&x.CullingMask==y.CullingMask;
}
bool SameVector(Vector3 x,Vector3 y) {
    return x.X==y.X&&x.Y==y.Y&&x.Z==y.Z;
}
Bounds CasterBounds(const Bounds& local,const Mat4& model) {
    const auto center=model*Vector4{local.Center.X,local.Center.Y,local.Center.Z,1};
    const auto e=local.Extents;
    return {{center.X,center.Y,center.Z},{
        std::fabs(model(0,0))*e.X+std::fabs(model(0,1))*e.Y+std::fabs(model(0,2))*e.Z,
        std::fabs(model(1,0))*e.X+std::fabs(model(1,1))*e.Y+std::fabs(model(1,2))*e.Z,
        std::fabs(model(2,0))*e.X+std::fabs(model(2,1))*e.Y+std::fabs(model(2,2))*e.Z}};
}
using RuntimeShadowMath::CasterVisibility;
using RuntimeShadowMath::IntersectsShadowClip;
using RuntimeShadowMath::ProjectShadowBounds;
}

bool Renderer::PrepareShadowMask(const DrawObject& object,const MeshSection& section,
    const MaterialRenderData& material,const Material*& mask,bool& pending) {
    mask=nullptr;
    if(!material.Shader.Guid.empty()) {
        mask=object.CachedMaterials()[section.MaterialSlot];
        return mask&&mask->BoundShader&&mask->BoundShader->DepthFragment;
    }
    if(material.ShadingModel!=MaterialShadingModel::Lit||(!material.AlphaClip&&!material.Billboard))return true;
    auto* cached=object.TerrainBase;
    if(!cached&&section.MaterialSlot<object.CachedMaterials().size())
        cached=object.CachedMaterials()[section.MaterialSlot];
    if(!cached)return false;
    // Off-screen and ShadowsOnly casters may not have prepared a color draw.
    // Never substitute a solid white card while the cutout texture is pending.
    if(object.Geometry->Data.UVOffset>=0&&!material.BaseColorTexture.Guid.empty()) {
        bool loading=false;
        if(!MaterialTexture(*cached,false,loading)) {
            pending|=loading;
            return false;
        }
    }
    mask=cached;
    return true;
}

bool Renderer::DrawShadow(GRHI::IRenderPass& pass,const ShadowBatch& batch,const Mat4& lightViewProjection,
    const InstanceStream& instances,const FrameCamera& camera) {
    const auto& draw=*batch.Caster;
    if(draw.Mask&&draw.Mask->BoundShader) {
        MeshProjection projection;
        projection.CameraRelativeToClip=Mat4d(lightViewProjection);
        projection.Eye=_Space.Origin;
        Mat4d toRelative;
        toRelative(0,3)=-projection.Eye.X;toRelative(1,3)=-projection.Eye.Y;toRelative(2,3)=-projection.Eye.Z;
        projection.AbsoluteWorldToClip=projection.CameraRelativeToClip*toRelative;
        MeshSection section{};
        section.FirstIndex=draw.FirstIndex;section.IndexCount=draw.IndexCount;
        if(!DrawShaderMaterial(pass,*draw.Mask,*draw.Mask->BoundShader,*draw.Mesh,draw.Mask->Data.Shader,
            section,*draw.Object,projection,GRHI::TextureFormat::Unknown,true,false,true))return false;
        ++_Statistics.ShadowDrawCalls;
        return true;
    }
    const bool instanced=batch.IndexOffset!=NoInstanceStream||RequiresSkinStorage(*draw.Object);
    const auto wind=draw.Object->Vegetation?_VegetationWind:Vector4{};
    const auto& data=draw.Mesh->Data;
    PipelineKey key;key.Shadow=true;key.Stride=data.VertexStride;key.Position=data.PositionOffset;
    key.DoubleSided=draw.DoubleSided;key.Negative=draw.Object->Negative;key.Instanced=instanced;
    if(draw.Mask||draw.VegetationFade) {
        key.MaskedShadow=true;key.Normal=data.NormalOffset;key.UV=data.UVOffset;
        if(data.TerrainMaterials.empty()&&(!draw.Object->Skinned||draw.Mesh->SkinHasNonWhiteVertexColor))
            key.Color=data.ColorOffset;
    }
    key.Morph=bool(draw.Object->Shape);
    auto* vertices=draw.Object->Skinned?SkinVertexInput(key,*draw.Mesh):draw.Mesh->Buffer;
    auto* pipeline=Pipeline(key);if(!pipeline)return false;
    pass.SetPipeline(pipeline);
    if(!key.Morph||key.MorphSlot())pass.SetVertexBuffer(0,vertices,0);
    if(key.Morph)pass.SetVertexBuffer(key.MorphSlot(),draw.Object->Shape->Output.get(),0);
    const auto instanceBase=instanced?BindResidentInstances(pass,*draw.Object,instances,batch.IndexOffset):0u;
    // The position-only index buffer merges coincident vertices even at UV
    // seams. Masked casters must retain the color pass's full vertex identity.
    auto* skinIndices=draw.Object->Skinned&&!key.Morph?
        (key.MaskedShadow?draw.Mesh->SkinColorIndices.get():draw.Mesh->SkinDepthIndices.get()):nullptr;
    pass.SetIndexBuffer(skinIndices?skinIndices:draw.Mesh->Buffer,GRHI::IndexFormat::UInt32,
        skinIndices?0:static_cast<std::size_t>(data.IndexOffset));
    if(key.MaskedShadow) {
        // Opaque and unassigned materials need the same per-instance fade,
        // but do not need a base texture to determine their coverage.
        const auto& material=draw.Mask?draw.Mask->Data:_DefaultMaterial;
        DrawUniform uniform;
        if(instanced) {
            uniform.ViewProjection=lightViewProjection;
            uniform.ProjectionOrigin=_Space.GpuOrigin();
        } else {
            uniform.Model=draw.Object->Model;
            uniform.Normal=draw.Object->Normal;
            uniform.ViewProjection=lightViewProjection*draw.Object->Model;
        }
        uniform.BaseColor=material.BaseColor;
        uniform.TextureST=material.BaseColorTextureST;
        uniform.ProjectionOrigin.W=material.Billboard?BillboardMode(*draw.Mesh):0.f;
        uniform.CardEye={camera.Position.X,camera.Position.Y,camera.Position.Z,std::abs(camera.View(2,1))};
        uniform.Wind=wind;
        pass.SetVertexUniform(0,&uniform,sizeof(uniform));
        const auto* texture=draw.Mask&&key.UV>=0?draw.Mask->BaseColorTexture:nullptr;
        pass.SetFragmentTextureSampler(0,texture?texture->Texture:_White,texture?texture->Sampler:_DefaultSampler);
        const Vector4 mask[]{
            {camera.Position.X,camera.Position.Y,camera.Position.Z,0},
            {material.AlphaClip?material.AlphaCutoff:-1.f,material.Billboard?BillboardMode(*draw.Mesh):0.f,
                std::abs(camera.View(2,1)),0},VegetationAA(*draw.Object)};
        pass.SetFragmentUniform(0,mask,sizeof(mask));
    } else {
        struct ShadowDrawUniform { Mat4 Model,ViewProjection; Vector4 RenderOrigin,Wind; };
        static_assert(sizeof(ShadowDrawUniform)==160,"Shadow draw matrices and wind must match HLSL layout");
        const ShadowDrawUniform uniform{instanced?Mat4{}:draw.Object->Model,lightViewProjection,_Space.GpuOrigin(),wind};
        pass.SetVertexUniform(0,&uniform,sizeof(uniform));
    }
    if(draw.Object->Skinned&&!instanced) {
        SkinUniform skin;std::copy(draw.Object->SkinMatrices.begin(),draw.Object->SkinMatrices.end(),skin.Bones);
        pass.SetVertexUniform(1,&skin,sizeof(skin));
    }
    pass.DrawIndexed(draw.IndexCount,batch.Count,draw.FirstIndex,0,instanceBase);
    ++_Statistics.ShadowDrawCalls;return true;
}

bool Renderer::StaticShadowCasterKey::operator==(const StaticShadowCasterKey& other) const {
    return ObjectID==other.ObjectID&&Mesh==other.Mesh&&FirstIndex==other.FirstIndex&&
        IndexCount==other.IndexCount&&DoubleSided==other.DoubleSided&&Mask==other.Mask&&VegetationFade==other.VegetationFade&&
        std::memcmp(Model.Data,other.Model.Data,sizeof(Model.Data))==0&&
        SameVector(World.Center,other.World.Center)&&SameVector(World.Extents,other.World.Extents);
}

namespace {
constexpr std::size_t ParallelShadowSections=2048;

template<bool plantPacket,class Candidate>
bool MarkCascades(RuntimeRenderWorkers& workers,std::vector<Candidate>& candidates,
                  const CasterVisibility& visibility,std::size_t sectionCount) {
    struct Work {
        const CasterVisibility& Visibility;
        std::span<Candidate> Candidates;
        std::atomic_bool Changed=false;
        bool Test(std::span<Candidate> part) const noexcept {
            if constexpr(plantPacket)return Visibility.MarkCells(part);
            else return Visibility.Mark(part);
        }
    } work{visibility,candidates};
    if(sectionCount<ParallelShadowSections||candidates.size()<2)return work.Test(candidates);
    const auto mark=[](void* context,std::size_t first,std::size_t end) noexcept {
        auto& batch=*static_cast<Work*>(context);
        const bool changed=batch.Test(batch.Candidates.subspan(first,end-first));
        if constexpr(plantPacket)if(changed)batch.Changed.store(true,std::memory_order_relaxed);
    };
    // Workers read the frozen render snapshot and only write disjoint mask
    // bytes. Compact on the caller after the join to keep equal-key order.
    if constexpr(plantPacket)RunCellVisibility(workers,candidates.size(),&work,mark);
    else workers.RunBlocks(candidates.size(),&work,mark);
    return plantPacket&&work.Changed.load(std::memory_order_relaxed);
}

// Put the ordinary RunBlocks partitions ahead of the cells in the same
// queue. The first participant to finish its partition can immediately
// help with cells. Only cell changes invalidate retained plant batches.
constexpr std::size_t ShadowBlockWeight=16; // One current RunCellVisibility run.
template<class Candidate,class Cell>
bool MarkMixedCascades(RuntimeRenderWorkers& workers,std::vector<Candidate>& ordinary,
                       std::vector<Cell>& cells,const CasterVisibility& visibility) {
    const std::size_t blocks=workers.WorkerCount()+1;
    struct Work {
        const CasterVisibility& Visibility;
        std::span<Candidate> Ordinary;
        std::span<Cell> Cells;
        std::size_t CellBase,Width,Extra;
        std::atomic_bool Changed=false;
    } work{visibility,ordinary,cells,blocks*ShadowBlockWeight,ordinary.size()/blocks,ordinary.size()%blocks};
    RunCellVisibility(workers,work.CellBase+cells.size(),&work,[](void* context,std::size_t first,std::size_t end) noexcept {
        auto& w=*static_cast<Work*>(context);
        if(first<w.CellBase) {
            // Assign each block to the run containing its start, including
            // when serial execution covers the entire queue in one call.
            for(auto block=(first+ShadowBlockWeight-1)/ShadowBlockWeight;
                block*ShadowBlockWeight<std::min(end,w.CellBase);++block) {
                const auto begin=block*w.Width+std::min(block,w.Extra);
                w.Visibility.Mark(w.Ordinary.subspan(begin,w.Width+(block<w.Extra)));
            }
        }
        if(end>w.CellBase) {
            const auto begin=std::max(first,w.CellBase);
            if(w.Visibility.MarkCells(w.Cells.subspan(begin-w.CellBase,end-begin)))
                w.Changed.store(true,std::memory_order_relaxed);
        }
    });
    return work.Changed.load(std::memory_order_relaxed);
}
}

void Renderer::MarkShadowCandidates(std::vector<ShadowCandidate>& candidates,
    const RuntimeShadowMath::CasterVisibility& visibility) {
    MarkCascades<false>(_Runtime.GetRenderWorkers(),candidates,visibility,candidates.size());
}

void Renderer::FilterShadowCandidates(std::vector<ShadowCandidate>& candidates,
    const RuntimeShadowMath::CasterVisibility& visibility) {
    MarkShadowCandidates(candidates,visibility);
    std::erase_if(candidates,[](const ShadowCandidate& caster){return !caster.VisibleCascades;});
}

bool Renderer::ShadowBefore(const ShadowCandidate& a,const ShadowCandidate& b) {
    if(a.Mesh->SortRank!=b.Mesh->SortRank)return a.Mesh->SortRank<b.Mesh->SortRank;
    if(a.FirstIndex!=b.FirstIndex)return a.FirstIndex<b.FirstIndex;
    if(a.IndexCount!=b.IndexCount)return a.IndexCount<b.IndexCount;
    if(bool(a.Mask)!=bool(b.Mask))return !a.Mask;
    if(a.Mask&&a.Mask->Root()->SortRank!=b.Mask->Root()->SortRank)
        return a.Mask->Root()->SortRank<b.Mask->Root()->SortRank;
    if(!a.Mask&&bool(a.VegetationFade)!=bool(b.VegetationFade))return !a.VegetationFade;
    if(a.DoubleSided!=b.DoubleSided)return a.DoubleSided<b.DoubleSided;
    if(a.Instancing!=b.Instancing)return a.Instancing<b.Instancing;
    if(a.Plant!=b.Plant)return !a.Plant;
    if(a.Plant)return a.MirroredPlant<b.MirroredPlant;
    if(a.Object->Skinned!=b.Object->Skinned)return a.Object->Skinned<b.Object->Skinned;
    return a.Object->Negative<b.Object->Negative;
}

void Renderer::SortShadowCandidates(std::vector<ShadowCandidate>& candidates) {
    std::stable_sort(candidates.begin(),candidates.end(),ShadowBefore);
}

void Renderer::AppendShadowBatch(const ShadowCandidate& caster,bool instancing,
    std::vector<ShadowBatch>& batches,std::vector<std::uint32_t>& indices) {
    if((instancing||caster.Plant)&&caster.Instancing&&!batches.empty()) {
        auto& batch=batches.back();
        const auto& first=*batch.Caster;
        if(first.Plant==caster.Plant&&first.Instancing&&first.Mesh==caster.Mesh&&first.Object->Shape==caster.Object->Shape&&first.FirstIndex==caster.FirstIndex&&
            first.IndexCount==caster.IndexCount&&first.DoubleSided==caster.DoubleSided&&first.Mask==caster.Mask&&
            (first.Mask||bool(first.VegetationFade)==bool(caster.VegetationFade))&&
            (first.Plant?first.MirroredPlant==caster.MirroredPlant:
                (first.Object->Skinned==caster.Object->Skinned&&first.Object->Negative==caster.Object->Negative))) {
            if(batch.IndexOffset==NoInstanceStream) {
                batch.IndexOffset=indices.size();
                indices.push_back(InstanceSlot(*first.Object,first.VegetationFade));
            }
            indices.push_back(caster.Plant?caster.PlantSlot:InstanceSlot(*caster.Object,caster.VegetationFade));
            ++batch.Count;
            return;
        }
    }
    // A lone plant reads its fade, and a lone skin can reuse the same bone
    // palette across sections, cascades and the color pass.
    const bool streamed=caster.Plant||(instancing&&caster.Instancing&&caster.Object->Skinned);
    batches.push_back({&caster,streamed?indices.size():NoInstanceStream});
    if(streamed)indices.push_back(caster.Plant?caster.PlantSlot:InstanceSlot(*caster.Object,caster.VegetationFade));
}

void Renderer::PrepareVegetationShadows(const RuntimeShadowMath::CasterVisibility&) {
    auto& plants=_PlantPackets;
    // Visibility has joined. Rebuild only the selected batches in cell order.
    auto& order=plants.CasterOrder;
    auto& selected=plants.VisibleCasters;
    {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/vegetation_shadow_order");
        // A stable sort commutes with filtering. Skip sections rejected by
        // every cascade, preserving traversal order even for equal sort keys.
        selected.clear();
        for(const auto& cell:plants.CasterCells) {
            if(cell.Hidden)continue;
            for(const auto& section:cell.Sections)
                if(section.VisibleCascades)selected.push_back(&section);
        }
        GAMESPROUT_FRAME_COUNT(Runtime,"render/vegetation_shadow_sections",selected.size());
        const auto before=[&](std::size_t a,std::size_t b) {
            return ShadowBefore(*selected[a],*selected[b]);
        };
        // Hash only leading sort keys. ShadowBefore resolves all collisions,
        // including fade coverage, sidedness and mirrored transforms.
        const auto hash=[&](std::size_t index)->std::size_t {
            const auto& caster=*selected[index];
            return ((caster.Mesh->SortRank*31+caster.FirstIndex)*31+caster.IndexCount)*31+
                (caster.Mask?caster.Mask->Root()->SortRank:0);
        };
        RuntimeShadowMath::BuildCasterOrder(order,selected.size(),before,hash);
    }
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/vegetation_shadow_batches");
    for(auto& cascade:plants.Cascades) {
        cascade.Batches.clear();
        cascade.Slots.clear();
    }
    for(const auto index:order) {
        const auto& caster=*selected[index];
        for(auto bits=caster.VisibleCascades;bits;bits&=bits-1) {
            auto& cascade=plants.Cascades[std::countr_zero(bits)];
            AppendShadowBatch(caster,true,cascade.Batches,cascade.Slots);
        }
    }
}

bool Renderer::DrawShadowAtlas(GRHI::ICommandBuffer& command,GRHI::ITexture& atlas,
    const FrameView& view,const RuntimeShadowMath::CascadeSet& cascades,
    std::uint32_t tile,std::uint32_t columns,const std::vector<ShadowCandidate>& candidates,
    InstanceStream& stream,std::uint32_t cascadeMask,const std::vector<ShadowRegion>* repair,bool plantBatches) {
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/shadow_atlas");
    struct TileDraws {
        GRHI::Viewport Viewport;
        Mat4 Projection;
        std::vector<const ShadowCandidate*> Repairs;
        std::vector<ShadowBatch> Batches;
    };
    std::vector<TileDraws> tiles;
    const std::uint32_t allCascades=(std::uint32_t{1}<<cascades.Count)-1;
    cascadeMask&=allCascades;
    tiles.reserve(repair?repair->size():cascades.Count);
    stream.Indices.clear();
    const bool instancing=view.EnableGPUInstancing;
    for(std::uint32_t cascade=0;cascade<cascades.Count;++cascade) {
        if(!(cascadeMask&(std::uint32_t{1}<<cascade)))continue;
        const auto& projection=cascades.Entries[cascade].ViewProjection;
        const auto x=(cascade%columns)*tile,y=(cascade/columns)*tile;
        if(!repair) {
            auto& work=tiles.emplace_back(TileDraws{{float(x),float(y),float(tile),float(tile),0,1},projection,{},{}});
            const RenderFrustum::Frustum frustum(projection);
            const VegetationCell* previousCell=nullptr;
            bool cellOutside=false;
            for(const auto& candidate:candidates) {
                if(candidate.VisibleCascades) {
                    if(candidate.VisibleCascades&(1u<<cascade))
                        AppendShadowBatch(candidate,instancing,work.Batches,stream.Indices);
                    continue;
                }
                const auto& object=*candidate.Object;
                if(object.Vegetation) {
                    const auto* cell=object.Vegetation->Cell;
                    if(cell!=previousCell) {
                        previousCell=cell;
                        cellOutside=cell->HasBounds&&!frustum.Intersects(cell->WorldBox);
                    }
                    if(cellOutside)continue;
                }
                if(object.CullBoxKnown&&!object.Skinned) {
                    // Reuse the transformed local mesh bounds. A world AABB
                    // expands again when projected onto the light's tilted axes.
                    if(frustum.Intersects(object.CullBox))AppendShadowBatch(candidate,instancing,work.Batches,stream.Indices);
                    continue;
                }
                if(IntersectsShadowClip(candidate.World,projection,nullptr))
                    AppendShadowBatch(candidate,instancing,work.Batches,stream.Indices);
            }
            if(plantBatches) {
                // Vegetation is an explicit state key. No batch spans both
                // lists, and the vertex stream can be addressed in any order.
                const auto& retained=_PlantPackets.Cascades[cascade];
                const auto offset=stream.Indices.size(),middle=work.Batches.size();
                stream.Indices.insert(stream.Indices.end(),retained.Slots.begin(),retained.Slots.end());
                work.Batches.reserve(middle+retained.Batches.size());
                for(auto batch:retained.Batches) {
                    batch.IndexOffset+=offset;
                    work.Batches.push_back(batch);
                }
                std::inplace_merge(work.Batches.begin(),work.Batches.begin()+middle,work.Batches.end(),
                    [](const auto& a,const auto& b){return ShadowBefore(*a.Caster,*b.Caster);});
            }
            continue;
        }

        struct PatchBounds {double Left,Right,Bottom,Top;};
        std::vector<PatchBounds> patches;
        const auto firstPatch=tiles.size();
        for(const auto& region:*repair)if(region.Cascade==cascade) {
            const auto& viewport=region.Viewport;
            const double left=region.LogicalLeft,top=region.LogicalTop;
            patches.push_back({2*left/tile-1,2*(left+viewport.Width)/tile-1,
                1-2*(top+viewport.Height)/tile,1-2*top/tile});
            tiles.push_back({viewport,region.Projection,{},{}});
        }
        if(patches.empty())continue;
        // Project a caster once per cascade before testing its small repair rectangles.
        for(const auto& candidate:candidates) {
            const auto bounds=ProjectShadowBounds(candidate.World,projection);
            if(bounds.Maximum[2]<0||bounds.Minimum[2]>1)continue;
            for(std::size_t index=0;index<patches.size();++index) {
                const auto& patch=patches[index];
                if(!(bounds.Maximum[0]<patch.Left||bounds.Minimum[0]>patch.Right||
                     bounds.Maximum[1]<patch.Bottom||bounds.Minimum[1]>patch.Top))
                    tiles[firstPatch+index].Repairs.push_back(&candidate);
            }
        }
    }

    for(auto& work:tiles)for(const auto* caster:work.Repairs)
        AppendShadowBatch(*caster,instancing,work.Batches,stream.Indices);
    if(_HasMorphs)for(const auto& tile:tiles)for(const auto& batch:tile.Batches)
        if(!RecordMorph(command,*batch.Caster->Object))return false;
    if(!UploadInstanceStream(command,stream))return false;

    const bool preserveOtherTiles=repair||cascadeMask!=allCascades;
    GRHI::RenderPassDesc passDescription;
    passDescription.DepthTarget=atlas.GetDepthTargetView();
    passDescription.DepthLoad=preserveOtherTiles?GRHI::LoadOp::Load:GRHI::LoadOp::Clear;
    passDescription.DepthStore=GRHI::StoreOp::Store;
    passDescription.ClearDepth=1;
    auto* pass=command.BeginRenderPass(passDescription);
    if(!pass)return Fail(DeviceError("Begin depth-only directional shadow pass"));
    TagGpuPass(GpuStage::DirectionalShadow);
    ShadowPassScope passScope{command,pass};
    for(const auto& work:tiles) {
        pass->SetViewport(work.Viewport);
        if(preserveOtherTiles&&!ClearShadowRegion(*pass))return false;
        for(const auto& batch:work.Batches)
            if(!DrawShadow(*pass,batch,work.Projection,stream,view.Camera))return false;
    }
    command.EndRenderPass(pass);
    passScope.Pass=nullptr;
    ++_Statistics.ShadowMapUpdates;
    return true;
}

bool Renderer::RenderShadows(GRHI::ICommandBuffer& command,const FrameView& view,float aspect) {
    _ShadowLightIndex=static_cast<std::size_t>(-1);
    for(std::size_t index=0;index<_SceneLights.size();++index) {
        if(_SceneLights[index].Shadows.Enabled&&_SceneLights[index].Shadows.Strength>0) {
            _ShadowLightIndex=index;
            break;
        }
    }
    if(_ShadowLightIndex==static_cast<std::size_t>(-1)||
        _SceneLights[_ShadowLightIndex].Shadows.Distance<=view.Camera.Projection.NearPlane) {
        _ShadowUniform.Info={};
        _ShadowValid=false;
        _PendingShadowMasks.clear();
        return true;
    }

    const auto& light=_SceneLights[_ShadowLightIndex];
    const auto& settings=light.Shadows;
    const auto* lightObject=_Runtime.QueryGameObject(light.ObjectID);
    const auto* lightComponent=lightObject?static_cast<const LightComponent*>(lightObject->GetComponent<ILightComponent>()):nullptr;
    const auto componentID=lightComponent?lightComponent->GetComponentInstanceID():0;
    const auto refreshRevision=lightComponent?lightComponent->GetShadowRefreshRevision():0;
    const bool sameLight=_ShadowLightObjectID==light.ObjectID&&_ShadowLightComponentID==componentID;
    const bool refreshRequested=sameLight&&_ShadowRefreshRevision!=refreshRevision;
    const bool incremental=settings.StaticUpdateMode==StaticShadowUpdateMode::AutomaticIncremental;
    const auto filterTier=settings.Soft?static_cast<std::size_t>(settings.FilterQuality)+1:0;
    // Distance from the query to the first clamped kernel at a tile edge.
    // Bilinear PCF needs half a texel beyond the medium/high box radius.
    constexpr float filterRadii[]{0.0f,0.5f,1.5f,2.5f};
    const float filterRadius=filterRadii[filterTier];
    auto* preview=view.TransformPreviewObjectID?_Runtime.QueryGameObject(view.TransformPreviewObjectID):nullptr;
    if(preview&&(preview==view.Scene||preview->GetScene()!=view.Scene))preview=nullptr;
    const auto previewID=preview?preview->GetInstanceID():0;
    const bool layered=settings.CacheStaticCasters||previewID!=0;
    const auto sceneID=view.Scene->GetInstanceID();
    const auto& scene=static_cast<const Scene&>(*view.Scene);
    const auto sceneRevision=scene.GetRenderRevision();
    const auto skinPoseRevision=scene.GetSkinPoseRevision();
    _Statistics.ShadowCascadeCount=settings.CascadeCount;
    _Statistics.LayeredShadows=layered;
    const std::uint32_t columns=settings.CascadeCount==1?1:2;
    const std::uint32_t tile=settings.Resolution/columns;
    const std::uint32_t allCascades=(std::uint32_t{1}<<settings.CascadeCount)-1;
    const float tileScale=float(tile)/settings.Resolution;
    const bool sameView=std::memcmp(_ShadowCamera.View.Data,view.Camera.View.Data,sizeof(view.Camera.View.Data))==0;
    const bool sameAspect=_ShadowAspect==aspect;
    const bool samePreview=_ShadowPreviewObjectID==previewID;
    const bool navigationReuse=!refreshRequested&&(!sameView||!sameAspect)&&view.ReuseShadowsWhileNavigating;
    // A planar capture borrows these shadow maps from a second view. Navigation
    // can also use the last cascade-selection view instead of the current one.
    auto planar=scene.GetEnvironmentLighting().PlanarReflection;
    planar.Height-=_Space.Origin.Y;
    const bool primaryEligible=!layered&&RuntimeShadowMath::UsesRadialCascades(view.Camera,settings.CascadeCount);
    const bool useReceiverFootprints=(settings.CacheStaticCasters||primaryEligible)&&!view.ReuseShadowsWhileNavigating&&
        !(view.EnablePlanarReflections&&planar.Enabled&&planar.Strength>0&&planar.LayerMask!=0&&
          std::any_of(_PreparedDraws.begin(),_PreparedDraws.end(),[&](const PreparedDraw& draw) {
              return IsPlanarReceiver(draw,planar,view.Camera.Position);
          }));
    const bool sameBillboardView=!_ShadowHasBillboards||(sameView&&SameVector(_ShadowCamera.Position,view.Camera.Position));
    const bool filterPrimary=primaryEligible&&useReceiverFootprints;
    // A restricted primary atlas cannot seed a navigation, reflection or
    // preview repair. Those paths can sample outside the original view.
    const bool primaryCoverage=!_PrimaryShadowReceiverCulled||(filterPrimary&&sameView&&sameAspect);
    if(!_PendingShadowMasks.empty()&&_ShadowValid) {
        // Pending coverage is strictly frame-equivalent reuse. A missing
        // billboard must not make a different camera eligible for reuse.
        if(layered||!sameView||!sameAspect||!SameVector(_ShadowCamera.Position,view.Camera.Position)||
            _ShadowSceneID!=sceneID||_ShadowSceneRevision!=sceneRevision||_ShadowSkinPoseRevision!=skinPoseRevision||
            !ShadowMasksInFlight())_ShadowValid=false;
    }
    const bool sameFitSettings=_ShadowValid&&primaryCoverage&&sameBillboardView&&sameLight&&!refreshRequested&&_ShadowSceneID==sceneID&&(sameAspect||navigationReuse)&&
        _ShadowSettings==settings&&_ShadowLightMask==light.CullingMask&&
        SameVector(_ShadowDirection,light.TowardsLight)&&_ShadowGridOrigin==light.GridOrigin&&
        SameShadowProjection(_ShadowCamera.Projection,view.Camera.Projection);
    // Authored static maps have a small guard band. The current camera still
    // chooses the cascade, and the atlas is refit before coverage runs out.
    const float splits[]{_ShadowUniform.Splits.X,_ShadowUniform.Splits.Y,_ShadowUniform.Splits.Z,_ShadowUniform.Splits.W};
    std::uint32_t coveredCascades=0;
    const bool checkCoverage=!sameView&&!navigationReuse&&!_ShadowNavigationApproximate&&sameFitSettings&&
        settings.CacheStaticCasters;
    if(checkCoverage) {
        coveredCascades=RuntimeShadowMath::CoveredCascades(view.Camera,aspect,_ShadowUniform.WorldToShadow,splits,
            settings.CascadeCount,tile,settings.NormalBias,filterRadius);
    }
    const bool reuseFit=sameFitSettings&&(sameView||navigationReuse||coveredCascades==allCascades);
    const auto& samplingCamera=navigationReuse&&reuseFit?_ShadowCamera:view.Camera;
    const bool sameSampling=std::memcmp(_ShadowUniform.CameraView.Data,samplingCamera.View.Data,sizeof(samplingCamera.View.Data))==0;
    if(reuseFit&&sameSampling&&(!_DynamicShadowReceiverCulled||useReceiverFootprints)&&
        _ShadowSceneRevision==sceneRevision&&_ShadowSkinPoseRevision==skinPoseRevision&&
        (samePreview||!previewID)) {
        // The submitted split still represents the exact committed pose.
        // Rebuild with the authored policy at the next actual invalidation.
        _Statistics.LayeredShadows=layered||_ShadowPreviewObjectID!=0;
        _ShadowNavigationApproximate=navigationReuse;
        return true;
    }

    _ShadowValid=false;
    _PendingShadowMasks.clear();
    if(_ShadowResolution!=settings.Resolution) {
        delete _ShadowAtlas;
        _ShadowAtlas=nullptr;
        delete _DynamicShadowAtlas;
        _DynamicShadowAtlas=nullptr;
        _ShadowResolution=settings.Resolution;
    }
    if(!layered&&_DynamicShadowAtlas) {
        delete _DynamicShadowAtlas;
        _DynamicShadowAtlas=nullptr;
    }
    GRHI::TextureDesc description;
    description.Width=description.Height=settings.Resolution;
    description.Format=GRHI::TextureFormat::D32_Float;
    description.Usage=GRHI::TextureUsage::DepthStencilTarget|GRHI::TextureUsage::Sampled;
    if(!_ShadowAtlas) {
        _ShadowAtlas=_Device.CreateTexture(description);
        if(!_ShadowAtlas)return Fail(DeviceError("Create sampled directional shadow atlas"));
    }
    if(!_ShadowSampler) {
        GRHI::SamplerDesc sampler;
        sampler.MinFilter=sampler.MagFilter=GRHI::FilterMode::Nearest;
        _ShadowSampler=_Device.CreateSampler(sampler);
        if(!_ShadowSampler)return Fail(DeviceError("Create directional shadow sampler"));
    }

    std::vector<ShadowCandidate> staticCasters,dynamicCasters;
    std::vector<Bounds> staticBounds,dynamicBounds;
    std::vector<StaticShadowCasterKey> staticKeys;
    std::vector<std::pair<std::uint64_t,Bounds>> primaryBounds;
    // Only the single-atlas path regenerates the entire candidate list each
    // frame. Authored static layers and preview repairs keep their own caches.
    auto& plants=_PlantPackets;
    const bool splitPlants=!layered&&!_VegetationCells.empty();
    const bool reusePlants=splitPlants&&plants.CastersKnown&&plants.LightMask==light.CullingMask;
    const bool reuseCells=splitPlants&&!reusePlants&&plants.CasterCellsKnown&&plants.LightMask==light.CullingMask;
    std::size_t reusedSections=0,cellIndex=0;
    bool completePlants=true;
    if(splitPlants&&!reusePlants) {
        plants.CasterCellsKnown=plants.CastersKnown=plants.FilteredKnown=plants.Billboards=false;
        if(reuseCells) {
            plants.Depth.World.swap(plants.PreviousWorld);
            plants.PrimaryIndices.swap(plants.PreviousPrimaryIndices);
            plants.Depth.World.reserve(plants.PreviousWorld.size());
            plants.PrimaryIndices.reserve(plants.PreviousPrimaryIndices.size());
        }
        plants.SectionCount=0;
        plants.VisibleCasters.clear();
        plants.CasterOrder.clear();
        plants.PrimaryIndices.clear();
        plants.Depth.Clear(reuseCells);
        plants.LightMask=light.CullingMask;
    }
    if(!layered&&_ShadowSceneID==sceneID) {
        // Use the previous count only as an allocation hint. Both the
        // authored LOD and the set of enabled casters may change each frame.
        const auto estimate=std::min(_PrimaryShadowCasterBounds.size(),_SceneObjects.size());
        staticCasters.reserve(estimate);
        staticBounds.reserve(estimate);
        primaryBounds.reserve(estimate);
    }
    std::unordered_set<std::uint64_t> staticTransformObjects;
    std::vector<DrawObject*> dynamicObjects;
    std::unordered_set<std::uint64_t> previewSubtree;
    if(preview) {
        std::vector<IGameObject*> pending{preview};
        while(!pending.empty()) {
            auto* object=pending.back();pending.pop_back();
            previewSubtree.insert(object->GetInstanceID());
            for(std::size_t index=0;index<object->GetChildCount();++index)pending.push_back(object->GetChild(index));
        }
    }
    std::vector<RenderObjectChange> changes;
    // Play can update meshes, bones, and transforms in the same interval as
    // the editor's transform preview.
    const bool changesKnown=(settings.CacheStaticCasters||(preview&&reuseFit))&&sameFitSettings&&!_Statistics.SceneSnapshotRebuilds&&
        scene.GetRenderObjectChanges(_ShadowSceneRevision,changes);
    const bool previewChangesOnly=preview&&reuseFit&&changesKnown&&
        std::all_of(changes.begin(),changes.end(),[&](const auto& change){return previewSubtree.contains(change.ObjectID);});
    const bool onlyPreviewMoved=previewChangesOnly&&samePreview;
    const bool cachedStaticUntouched=settings.CacheStaticCasters&&changesKnown&&
        std::none_of(changes.begin(),changes.end(),[&](const auto& change){
            if(previewSubtree.contains(change.ObjectID))return false;
            if(change.Kind==RenderObjectChangeKind::Transform)return _StaticShadowTransformObjects.contains(change.ObjectID);
            // A mesh or material replacement can introduce a new caster, or
            // change its sidedness, without changing scene structure.
            const auto found=_SceneObjectIndices.find(change.ObjectID);
            if(found==_SceneObjectIndices.end()||found->second>=_SceneObjects.size())return false;
            const auto& object=_SceneObjects[found->second];
            return object.StaticShadowCaster&&object.ShadowMode!=ShadowCastingMode::Off&&
                (light.CullingMask&(std::uint32_t{1}<<object.Layer));
        });
    const bool unchangedStatic=cachedStaticUntouched&&samePreview;
    const bool skipStatic=onlyPreviewMoved||unchangedStatic;
    bool pendingMask=false,hasBillboards=(skipStatic&&_ShadowHasBillboards)||(reusePlants&&plants.Billboards);
    std::size_t mergedShadowSections=0;
    const auto collectCaster=[&](DrawObject& object,bool dynamic) {
        if(object.Inactive||object.SurfaceFailed()||object.VegetationRangeCulled||object.ShadowMode==ShadowCastingMode::Off||!(light.CullingMask&(std::uint32_t{1}<<object.Layer))||!object.Geometry||
            (object.Skinned&&!object.SkinPoseReady))return;
        auto* mesh=object.Geometry;
        Bounds local=mesh->Data.LocalBounds;
        if(mesh->CullBoundsKnown)local={object.Minimum(*mesh)*.5f+object.Maximum(*mesh)*.5f,object.Maximum(*mesh)*.5f-object.Minimum(*mesh)*.5f};
        if(object.Skinned)local=_SkinnedDraws[object.SkinStateIndex].LocalBounds;
        auto world=CasterBounds(local,object.Model);
        world.Extents.X+=object.WindPadding;
        world.Extents.Z+=object.WindPadding;
        const bool plant=splitPlants&&object.Vegetation;
        auto& casters=plant?plants.CasterCells[cellIndex].Sections:dynamic?dynamicCasters:staticCasters;
        auto& bounds=plant?plants.Depth.World:dynamic?dynamicBounds:staticBounds;
        const auto previousCount=casters.size();
        const auto collectGeometry=[&](MeshGPU* geometry,std::uint8_t fade) {
            // Only the single, opaque depth pass can ignore material boundaries.
            // Retain per-section keys for static repairs and all plant packets.
            const bool combine=!layered&&!object.Vegetation&&!fade&&geometry->Data.Sections.size()>1&&
                geometry->Data.TerrainMaterials.empty();
            ShadowCandidate* tail=nullptr;
            for(const auto& section:geometry->Data.Sections) {
                auto* previous=tail;
                tail=nullptr;
                if(!section.IndexCount)continue;
                const auto* material=ShadowSectionMaterial(object,section);
                if(!material)continue;
                const Material* mask=nullptr;
                bool loading=false;
                if(!PrepareShadowMask(object,section,*material,mask,loading)) {
                    pendingMask|=loading;
                    if(loading&&!layered) {
                        const auto& ref=material->BaseColorTexture;
                        if(std::find(_PendingShadowMasks.begin(),_PendingShadowMasks.end(),ref)==_PendingShadowMasks.end())
                            _PendingShadowMasks.push_back(ref);
                    }
                    if(plant)completePlants=false;
                    continue;
                }
                // Distance-filtered cutouts depend on the same camera as authored cards.
                const bool billboard=mask&&(material->Billboard||
                    (object.Vegetation&&material->AlphaClip&&_VegetationEffects.DistanceAAStrength>0));
                hasBillboards|=billboard;
                if(plant)object.Vegetation->Cell->CasterBillboards|=billboard;
                const bool doubleSided=material->DoubleSided||object.ShadowMode==ShadowCastingMode::TwoSided;
                const bool instancing=object.Vegetation||(material->Shader.Guid.empty()&&material->EnableGPUInstancing);
                // An instanced skin uses the resident stream even as a singleton.
                // A rigid singleton can switch vertex paths when a batch splits.
                const bool opaque=combine&&!mask&&(object.Skinned||!view.EnableGPUInstancing||!instancing);
                if(opaque&&previous&&previous->DoubleSided==doubleSided&&previous->Instancing==instancing&&
                   std::uint64_t(previous->FirstIndex)+previous->IndexCount==section.FirstIndex) {
                    // Every section was range-checked against the same UInt32 index buffer.
                    previous->IndexCount+=section.IndexCount;
                    tail=previous;
                    ++mergedShadowSections;
                    continue;
                }
                casters.push_back({&object,geometry,world,section.FirstIndex,section.IndexCount,doubleSided,instancing,mask,fade});
                if(opaque)tail=&casters.back();
                if(layered&&!dynamic)staticKeys.push_back({object.ObjectID,geometry,object.Model,world,
                    section.FirstIndex,section.IndexCount,doubleSided,mask,fade});
            }
        };
        collectGeometry(object.RenderGeometry(),object.VegetationFade);
        if(object.HasSecondaryLOD())collectGeometry(object.RenderGeometry(true),object.VegetationFade^64);
        if(casters.size()!=previousCount) {
            bounds.push_back(world);
            if(!dynamic) {
                // Repair is restricted to unchanged scene membership. Resident
                // slots distinguish all parts/instances belonging to one node.
                if(plant)plants.PrimaryIndices.push_back(object.InstanceIndex);
                else primaryBounds.emplace_back(object.InstanceIndex,world);
                if(settings.CacheStaticCasters&&!staticTransformObjects.contains(object.ObjectID))
                    for(auto* node=_Runtime.QueryGameObject(object.ObjectID);node;node=node->Parent())
                        if(!staticTransformObjects.insert(node->GetInstanceID()).second)break;
            }
        }
    };
    // Off-camera objects can project into the camera frustum. Cache the list of
    // static casters and revisit only the dynamic subset while the scene is unchanged.
    if(unchangedStatic) {
        for(auto* object:_DynamicShadowObjects)collectCaster(*object,true);
    } else {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/shadow_collect");
        for(std::size_t i=0;i<_SceneObjects.size();++i) {
            auto& object=_SceneObjects[i];
            if(object.Vegetation&&splitPlants) {
                auto& cell=*object.Vegetation->Cell;
                const auto end=i+cell.LocalTransforms.size();
                if(!reusePlants) {
                    const auto previousBound=cell.CasterBoundStart;
                    cell.CasterBoundStart=plants.Depth.World.size();
                    const bool unchanged=reuseCells&&!cell.CasterSelectionDirty&&
                        cell.CasterSlot==cellIndex&&cellIndex<plants.CasterCells.size();
                    if(cellIndex==plants.CasterCells.size())plants.CasterCells.emplace_back();
                    cell.CasterSlot=cellIndex;
                    auto& packet=plants.CasterCells[cellIndex];
                    if(unchanged) {
                        // Only the depth fit and repair journal require dense
                        // object ranges. Leave the larger section list in place.
                        reusedSections+=packet.Sections.size();
                        const auto bounds=plants.PreviousWorld.begin()+previousBound;
                        const auto ids=plants.PreviousPrimaryIndices.begin()+previousBound;
                        plants.Depth.World.insert(plants.Depth.World.end(),bounds,bounds+cell.CasterBoundCount);
                        plants.PrimaryIndices.insert(plants.PrimaryIndices.end(),ids,ids+cell.CasterBoundCount);
                    } else {
                        packet.Sections.clear();
                        packet.Hidden=false;
                        cell.CasterBillboards=false;
                        if(cell.HasSelectedCasters)
                            for(auto part=i;part<end;++part)collectCaster(_SceneObjects[part],false);
                        cell.CasterBoundCount=plants.Depth.World.size()-cell.CasterBoundStart;
                        cell.CasterSelectionDirty=false;
                    }
                    plants.SectionCount+=packet.Sections.size();
                    ++cellIndex;
                    plants.Depth.AppendRange(cell.CasterBoundStart,unchanged);
                    plants.Billboards|=cell.CasterBillboards;
                }
                i=end-1;
                continue;
            }
            if(object.Vegetation&&!object.Vegetation->Cell->HasSelectedCasters) {
                i+=object.Vegetation->Cell->LocalTransforms.size()-1;
                continue;
            }
            if(object.ShadowMode==ShadowCastingMode::Off)continue;
            // The moving preview subtree stays out of the primary atlas.
            const bool dynamic=layered&&(object.Skinned||previewSubtree.contains(object.ObjectID)||
                (settings.CacheStaticCasters&&!object.StaticShadowCaster));
            if(settings.CacheStaticCasters&&dynamic)dynamicObjects.push_back(&object);
            if(!skipStatic||dynamic)collectCaster(object,dynamic);
        }
        if(mergedShadowSections)GAMESPROUT_FRAME_COUNT(Runtime,"render/merged_shadow_sections",mergedShadowSections);
        if(layered)SortShadowCandidates(staticCasters);
    }
    if(splitPlants) {
        if(!reusePlants)plants.CasterCells.resize(cellIndex);
        plants.PreviousWorld.clear();
        plants.PreviousPrimaryIndices.clear();
        plants.CasterCellsKnown=plants.CastersKnown=completePlants;
        hasBillboards|=plants.Billboards;
        GAMESPROUT_FRAME_COUNT(Runtime,"render/reused_vegetation_sections",reusedSections);
        GAMESPROUT_FRAME_COUNT(Runtime,"render/reused_vegetation_casters",reusePlants?plants.SectionCount:0);
    }

    const bool hadStaticLayer=_ShadowSettings.CacheStaticCasters||_ShadowPreviewObjectID!=0;
    const bool sameCasters=unchangedStatic||(layered&&hadStaticLayer&&_StaticShadowCasters==staticKeys);
    const bool reuseStatic=reuseFit&&(onlyPreviewMoved||sameCasters);
    std::vector<ShadowRegion> repair;
    bool repairStatic=false;
    if(incremental&&!reuseStatic&&reuseFit&&!samePreview&&(previewChangesOnly||cachedStaticUntouched)) {
        // A change of the dragged subtree affects the primary atlas only where
        // a caster entered or left it. Retain the previous depth normalization.
        std::unordered_map<std::uint64_t,Bounds> previous;
        // A preview starts a layered pass. The last single-atlas journal
        // still owns the corresponding offscreen plant bounds, even if the
        // current frame has invalidated them for future reuse.
        previous.reserve(_PrimaryShadowCasterBounds.size()+(plants.InPrimaryJournal?plants.PrimaryIndices.size():0));
        for(const auto& [id,bounds]:_PrimaryShadowCasterBounds)previous.emplace(id,bounds);
        if(plants.InPrimaryJournal)for(std::size_t i=0;i<plants.PrimaryIndices.size();++i)
            previous.emplace(plants.PrimaryIndices[i],plants.Depth.World[i]);
        std::vector<Bounds> removed,added;
        for(const auto& [id,bounds]:primaryBounds) {
            const auto found=previous.find(id);
            if(found==previous.end())added.push_back(bounds);
            else {
                if(!SameVector(found->second.Center,bounds.Center)||!SameVector(found->second.Extents,bounds.Extents)) {
                    removed.push_back(found->second);
                    added.push_back(bounds);
                }
                previous.erase(found);
            }
        }
        for(const auto& entry:previous)removed.push_back(entry.second);
        repairStatic=BuildShadowRepairRegions(_ShadowUniform.WorldToShadow,removed,added,_ShadowUniform.StaticScroll,
            tile,columns,settings.CascadeCount,repair);
        if(repairStatic&&!repair.empty()) {
            const auto diagnostic=_Error;
            repairStatic=PrepareShadowRepair()!=nullptr;
            _Error=diagnostic;
            if(repairStatic) {
                RuntimeShadowMath::CascadeSet cascades;
                cascades.Count=settings.CascadeCount;
                for(std::uint32_t index=0;index<cascades.Count;++index)
                    cascades.Entries[index].ViewProjection=_ShadowUniform.WorldToShadow[index];
                if(!DrawShadowAtlas(command,*_ShadowAtlas,view,cascades,tile,columns,staticCasters,
                    _StaticShadowInstances,allCascades,&repair))return false;
                ++_Statistics.StaticShadowMapUpdates;
                _Statistics.StaticShadowDrawCalls=_Statistics.ShadowDrawCalls;
                std::uint32_t repairedMask=0;
                for(const auto& region:repair)repairedMask|=std::uint32_t{1}<<region.Cascade;
                _Statistics.StaticShadowCascadesUpdated=std::popcount(repairedMask);
            }
        }
    }
    const bool retainedPrimary=reuseStatic||repairStatic;
    const FrameCamera& fitCamera=retainedPrimary?samplingCamera:view.Camera;
    const float fitAspect=retainedPrimary?_ShadowAspect:aspect;
    std::uint32_t refitMask=allCascades;
    const bool canReuseCovered=!retainedPrimary&&sameCasters&&checkCoverage;
    bool canUpdateRegions=false;
    if(canReuseCovered&&(incremental||coveredCascades)) {
        // If the regional clear is unavailable, a full clear/refit remains safe.
        const auto diagnostic=_Error;
        canUpdateRegions=PrepareShadowRepair()!=nullptr;
        if(canUpdateRegions)refitMask&=~coveredCascades;
        _Error=diagnostic;
    }
    ShadowUniform uniform=(retainedPrimary||canUpdateRegions)?_ShadowUniform:ShadowUniform{};
    uniform.CameraView=fitCamera.View;
    if(!retainedPrimary) {
        RuntimeShadowMath::CascadeSet cascades;
        constexpr double StaticReceiverFitScale=1.125;
        const bool movingPerspective=settings.CacheStaticCasters&&fitCamera.Projection.Projection==CameraProjection::Perspective;
        const bool radial=RuntimeShadowMath::UsesRadialCascades(fitCamera,settings.CascadeCount);
        // Radial maps cover a sphere in all look directions. A translation
        // guard keeps the larger cached maps valid while nearby maps scroll.
        const double fitScale=movingPerspective?(radial?1.25:StaticReceiverFitScale):1;
        const auto& fittingBounds=unchangedStatic?_StaticShadowBounds:staticBounds;
        const auto* fittingCasters=unchangedStatic?&_StaticShadowCandidates:&staticCasters;
        {
            GAMESPROUT_FRAME_SCOPE(Runtime,"render/shadow_fit");
            if(!RuntimeShadowMath::Build(fitCamera,fitAspect,light.TowardsLight,settings.Distance,
                settings.CascadeCount,tile,fittingBounds.data(),fittingBounds.size(),cascades,fitScale,nullptr,refitMask,
                settings.CascadeSplits,filterRadius,settings.NormalBias,light.GridOrigin-_Space.Origin,
                splitPlants?&plants.Depth:nullptr))
                return Fail("Could not fit directional shadow cascades");
        }

        const float maxDistance=cascades.Entries[settings.CascadeCount-1].FarDepth;
        uniform.Info={float(settings.CascadeCount),settings.Strength,maxDistance,maxDistance*settings.FadeStart};
        float splits[4]{};
        float blendStarts[4]{};
        std::vector<ShadowRegion> updates;
        std::uint32_t fullMask=0,scrollMask=0;
        for(std::uint32_t index=0;index<cascades.Count;++index) {
            const auto& fitted=cascades.Entries[index];
            splits[index]=fitted.FarDepth;
            if(radial&&index+1<cascades.Count)
                blendStarts[index]=RuntimeShadowMath::CascadeBlendStart(fitted.NearDepth,fitted.FarDepth);
            const auto bit=std::uint32_t{1}<<index;
            if(!(refitMask&bit))continue;
            const auto previous=uniform.WorldToShadow[index];
            if(incremental&&canUpdateRegions&&AppendShadowScrollRegions(updates,index,tile,columns,previous,fitted.ViewProjection,uniform.StaticScroll[index]))
                scrollMask|=bit;
            else {
                uniform.StaticScroll[index]={};
                fullMask|=bit;
            }
            uniform.WorldToShadow[index]=fitted.ViewProjection;
            uniform.Bias[index]={settings.DepthBias*fitted.WorldUnitsPerTexel/fitted.DepthRange,
                settings.NormalBias*fitted.WorldUnitsPerTexel,float(filterTier),0};
            uniform.Atlas[index]={tileScale,tileScale,float(index%columns)*tileScale,float(index/columns)*tileScale};
        }
        uniform.Splits={splits[0],splits[1],splits[2],splits[3]};
        uniform.BlendStarts={blendStarts[0],blendStarts[1],blendStarts[2],blendStarts[3]};
        auto drawMask=fullMask;
        if(scrollMask) {
            for(const auto& region:updates)drawMask|=std::uint32_t{1}<<region.Cascade;
            for(std::uint32_t index=0;index<cascades.Count;++index)if(fullMask&(std::uint32_t{1}<<index))
                AppendShadowRegion(updates,cascades.Entries[index].ViewProjection,index,tile,columns,0,0,tile,tile,0,0);
        }
        _PrimaryShadowReceiverCulled=false;
        bool plantBatches=false;
        if(!layered) {
            std::array<RuntimeShadowMath::ReceiverFootprint,4> receivers;
            if(drawMask==allCascades&&!scrollMask&&!unchangedStatic) {
                _PrimaryShadowReceiverCulled=filterPrimary&&RuntimeShadowMath::BuildReceiverFootprints(
                    fitCamera,fitAspect,cascades,tile,uniform.Bias,filterRadius,receivers);
                const CasterVisibility visibility(cascades,_PrimaryShadowReceiverCulled?receivers.data():nullptr,
                    CasterVisibility::Layer::Primary);
                bool refreshPlants=false;
                if(splitPlants) {
                    plantBatches=true;
                    // Moving casters can change depth even with a fixed camera.
                    // Compare the complete fitted matrices before reusing masks.
                    bool same=plants.FilteredKnown&&plants.Clipped==_PrimaryShadowReceiverCulled&&
                        plants.Settings==settings&&(!plants.Clipped||(plants.Aspect==fitAspect&&
                        SameShadowProjection(plants.Camera.Projection,fitCamera.Projection)&&
                        !std::memcmp(plants.Camera.View.Data,fitCamera.View.Data,sizeof(fitCamera.View.Data))));
                    for(std::uint32_t i=0;same&&i<cascades.Count;++i)
                        same=!std::memcmp(plants.Projections[i].Data,cascades.Entries[i].ViewProjection.Data,sizeof(Mat4));
                    GAMESPROUT_FRAME_COUNT(Runtime,"render/reused_vegetation_shadow_masks",same?plants.SectionCount:0);
                    refreshPlants=!same;
                }
                if(refreshPlants) {
                    auto& workers=_Runtime.GetRenderWorkers();
                    const bool mixed=staticCasters.size()>=ParallelShadowSections&&plants.SectionCount>=ParallelShadowSections&&
                        plants.CasterCells.size()>ShadowBlockWeight&&workers.WorkerCount();
                    const bool hadBatches=plants.FilteredKnown;
                    plants.FilteredKnown=false;
                    if(!mixed)FilterShadowCandidates(staticCasters,visibility);
                    bool changed;
                    {
                        GAMESPROUT_FRAME_SCOPE(Runtime,"render/vegetation_shadow_visibility");
                        if(mixed) {
                            GAMESPROUT_FRAME_COUNT(Runtime,"render/joint_shadow_sections",staticCasters.size());
                            changed=MarkMixedCascades(workers,staticCasters,plants.CasterCells,visibility);
                        } else changed=MarkCascades<true>(workers,plants.CasterCells,visibility,plants.SectionCount);
                    }
                    if(mixed)std::erase_if(staticCasters,[](const ShadowCandidate& caster){return !caster.VisibleCascades;});
                    if(changed||!hadBatches)PrepareVegetationShadows(visibility);
                    plants.Camera=fitCamera;
                    plants.Aspect=fitAspect;
                    plants.Settings=settings;
                    plants.Clipped=_PrimaryShadowReceiverCulled;
                    for(std::uint32_t i=0;i<cascades.Count;++i)plants.Projections[i]=cascades.Entries[i].ViewProjection;
                    plants.FilteredKnown=completePlants;
                } else FilterShadowCandidates(staticCasters,visibility);
            } else if(splitPlants) {
                const auto first=staticCasters.size();
                staticCasters.reserve(first+plants.SectionCount);
                for(const auto& cell:plants.CasterCells)
                    staticCasters.insert(staticCasters.end(),cell.Sections.begin(),cell.Sections.end());
                for(auto i=first;i<staticCasters.size();++i)staticCasters[i].VisibleCascades=0;
            }
            SortShadowCandidates(staticCasters);
        }
        if(drawMask&&!DrawShadowAtlas(command,*_ShadowAtlas,view,cascades,tile,columns,*fittingCasters,
            _StaticShadowInstances,drawMask,scrollMask?&updates:nullptr,plantBatches))return false;
        // Warm the small clear pipeline outside a drag. Partial repair remains
        // optional if this backend cannot allocate its resources.
        if(!preview) {
            const auto diagnostic=_Error;
            PrepareShadowRepair();
            _Error=diagnostic;
        }
        if(layered&&drawMask) {
            ++_Statistics.StaticShadowMapUpdates;
            _Statistics.StaticShadowDrawCalls=_Statistics.ShadowDrawCalls;
            _Statistics.StaticShadowCascadesUpdated=std::popcount(drawMask);
        }
    }

    // If the last dynamic caster disappears, ignore its old atlas contents.
    uniform.Bias[0].W=0;
    _DynamicShadowReceiverCulled=false;
    if(!dynamicCasters.empty()) {
        if(!_DynamicShadowAtlas) {
            _DynamicShadowAtlas=_Device.CreateTexture(description);
            if(!_DynamicShadowAtlas)return Fail(DeviceError("Create dynamic directional shadow atlas"));
        }
        RuntimeShadowMath::CascadeSet cascades;
        if(!RuntimeShadowMath::Build(fitCamera,fitAspect,light.TowardsLight,settings.Distance,
            settings.CascadeCount,tile,dynamicBounds.data(),dynamicBounds.size(),cascades,1,uniform.WorldToShadow,
            allCascades,settings.CascadeSplits,filterRadius,settings.NormalBias))
            return Fail("Could not fit dynamic directional shadow cascades");
        float depthBias[4]{};
        for(std::uint32_t index=0;index<cascades.Count;++index) {
            const auto& fitted=cascades.Entries[index];
            const auto& matrix=fitted.ViewProjection;
            uniform.DynamicDepth[index]={matrix(2,0),matrix(2,1),matrix(2,2),matrix(2,3)};
            depthBias[index]=settings.DepthBias*fitted.WorldUnitsPerTexel/fitted.DepthRange;
        }
        uniform.DynamicDepthBias={depthBias[0],depthBias[1],depthBias[2],depthBias[3]};
        uniform.Bias[0].W=1;
        std::array<RuntimeShadowMath::ReceiverFootprint,4> receivers;
        const bool cullReceivers=useReceiverFootprints&&RuntimeShadowMath::BuildReceiverFootprints(
            fitCamera,fitAspect,cascades,tile,uniform.Bias,filterRadius,receivers);
        FilterShadowCandidates(dynamicCasters,{cascades,cullReceivers?receivers.data():nullptr,CasterVisibility::Layer::Dynamic});
        SortShadowCandidates(dynamicCasters);
        if(!DrawShadowAtlas(command,*_DynamicShadowAtlas,view,cascades,tile,columns,dynamicCasters,
            _DynamicShadowInstances,allCascades))return false;
        _DynamicShadowReceiverCulled=cullReceivers;
        ++_Statistics.DynamicShadowMapUpdates;
        _Statistics.DynamicShadowDrawCalls=_Statistics.ShadowDrawCalls-_Statistics.StaticShadowDrawCalls;
    }

    _ShadowUniform=uniform;
    if(!retainedPrimary) {
        _ShadowCamera=view.Camera;
        _ShadowAspect=aspect;
    }
    _ShadowSettings=settings;
    _ShadowDirection=light.TowardsLight;
    _ShadowGridOrigin=light.GridOrigin;
    _ShadowLightMask=light.CullingMask;
    _ShadowPreviewObjectID=previewID;
    _ShadowSceneID=sceneID;
    _ShadowSceneRevision=sceneRevision;
    _ShadowSkinPoseRevision=skinPoseRevision;
    _ShadowLightObjectID=light.ObjectID;
    _ShadowLightComponentID=componentID;
    _ShadowRefreshRevision=refreshRevision;
    _ShadowNavigationApproximate=retainedPrimary&&navigationReuse;
    if(!skipStatic) {
        _StaticShadowCasters=std::move(staticKeys);
        _PrimaryShadowCasterBounds=std::move(primaryBounds);
        plants.InPrimaryJournal=splitPlants;
        _StaticShadowTransformObjects=std::move(staticTransformObjects);
        if(settings.CacheStaticCasters) {
            _StaticShadowCandidates=std::move(staticCasters);
            _StaticShadowBounds=std::move(staticBounds);
            _DynamicShadowObjects=std::move(dynamicObjects);
        } else {
            _StaticShadowCandidates.clear();
            _StaticShadowBounds.clear();
            _DynamicShadowObjects.clear();
        }
    }
    _ShadowHasBillboards=hasBillboards;
    // Only RenderFrame's successful submission promotes the recorded atlas.
    // Layered updates continue to require a complete caster set.
    _ShadowRecorded=!pendingMask||!_PendingShadowMasks.empty();
    return true;
}
}
