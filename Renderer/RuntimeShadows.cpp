#include "RuntimeRenderer.h"
#include "Components/LightComponent.h"
#include "RuntimeShadowsMath.h"
#include "GRuntime.h"
#include "Scene.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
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
struct ShadowClipBounds {
    double Minimum[3]{},Maximum[3]{};
};
ShadowClipBounds ProjectShadowBounds(const Bounds& bounds,const Mat4& projection) {
    const double center[]{bounds.Center.X,bounds.Center.Y,bounds.Center.Z};
    const double extent[]{bounds.Extents.X,bounds.Extents.Y,bounds.Extents.Z};
    ShadowClipBounds result;
    for(std::size_t row=0;row<3;++row) {
        double midpoint=projection(row,3),radius=0,magnitude=std::fabs(midpoint);
        for(std::size_t column=0;column<3;++column) {
            const double term=projection(row,column)*center[column];
            midpoint+=term;
            magnitude+=std::fabs(term);
            radius+=std::fabs(projection(row,column))*extent[column];
        }
        const double guard=32.0*std::numeric_limits<float>::epsilon()*(magnitude+radius+1);
        result.Minimum[row]=midpoint-radius-guard;
        result.Maximum[row]=midpoint+radius+guard;
    }
    return result;
}
bool IntersectsShadowClip(const Bounds& world,const Mat4& projection,const RuntimeShadowMath::ReceiverFootprint* receivers) {
    const auto bounds=ProjectShadowBounds(world,projection);
    if(receivers&&(bounds.Maximum[0]<receivers->Minimum[0]||bounds.Minimum[0]>receivers->Maximum[0]||
        bounds.Maximum[1]<receivers->Minimum[1]||bounds.Minimum[1]>receivers->Maximum[1]))return false;
    return bounds.Maximum[0]>=-1&&bounds.Minimum[0]<=1&&bounds.Maximum[1]>=-1&&bounds.Minimum[1]<=1&&
        bounds.Maximum[2]>=0&&bounds.Minimum[2]<=1&&(!receivers||receivers->Rays.MayReach(world));
}
}

bool Renderer::PrepareShadowMask(const DrawObject& object,const MeshSection& section,
    const MaterialRenderData& material,const Material*& mask,bool& pending) {
    mask=nullptr;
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
    const bool instanced=batch.Count>1||draw.Object->Vegetation||RequiresSkinStorage(*draw.Object);
    const auto wind=draw.Object->Vegetation?_VegetationWind:Vector4{};
    const auto& data=draw.Mesh->Data;
    PipelineKey key;key.Shadow=true;key.Stride=data.VertexStride;key.Position=data.PositionOffset;
    key.DoubleSided=draw.DoubleSided;key.Negative=draw.Object->Negative;key.Instanced=instanced;
    if(draw.Mask||draw.VegetationFade) {
        key.MaskedShadow=true;key.Normal=data.NormalOffset;key.UV=data.UVOffset;
        if(data.TerrainMaterials.empty()&&(!draw.Object->Skinned||draw.Mesh->SkinHasNonWhiteVertexColor))
            key.Color=data.ColorOffset;
    }
    auto* vertices=draw.Object->Skinned?SkinVertexInput(key,*draw.Mesh):draw.Mesh->Buffer;
    auto* pipeline=Pipeline(key);if(!pipeline)return false;
    pass.SetPipeline(pipeline);pass.SetVertexBuffer(0,vertices,0);
    if(instanced)BindResidentInstances(pass,*draw.Object,instances,batch.IndexOffset,batch.Count);
    // The position-only index buffer merges coincident vertices even at UV
    // seams. Masked casters must retain the color pass's full vertex identity.
    auto* skinIndices=draw.Object->Skinned?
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
    pass.DrawIndexed(draw.IndexCount,batch.Count,draw.FirstIndex,0,0);
    ++_Statistics.ShadowDrawCalls;return true;
}

bool Renderer::StaticShadowCasterKey::operator==(const StaticShadowCasterKey& other) const {
    return ObjectID==other.ObjectID&&Mesh==other.Mesh&&FirstIndex==other.FirstIndex&&
        IndexCount==other.IndexCount&&DoubleSided==other.DoubleSided&&Mask==other.Mask&&VegetationFade==other.VegetationFade&&
        std::memcmp(Model.Data,other.Model.Data,sizeof(Model.Data))==0&&
        SameVector(World.Center,other.World.Center)&&SameVector(World.Extents,other.World.Extents);
}

// Called after fitting with all caster bounds, before sorting breaks the
// adjacency of cells, mesh sections and the two sides of a LOD transition.
void Renderer::FilterShadowCandidates(std::vector<ShadowCandidate>& candidates,
    const RuntimeShadowMath::CascadeSet& cascades,const RuntimeShadowMath::ReceiverFootprint* receivers) {
    std::array<std::optional<RenderFrustum::Frustum>,4> volumes;
    for(std::uint32_t i=0;i<cascades.Count;++i) {
        const auto& r=receivers[i];
        volumes[i].emplace(cascades.Entries[i].ViewProjection,
            std::max(-1.,r.Minimum[0]),std::min(1.,r.Maximum[0]),
            std::max(-1.,r.Minimum[1]),std::min(1.,r.Maximum[1]));
    }
    const auto intersect=[&](const RenderFrustum::Box& box,std::uint8_t mask) {
        for(std::uint32_t i=0;i<cascades.Count;++i)
            if((mask&(1u<<i))&&!volumes[i]->Intersects(box))mask&=~(1u<<i);
        return mask;
    };
    const auto all=static_cast<std::uint8_t>((1u<<cascades.Count)-1);
    const VegetationCell* previousCell=nullptr;
    const DrawObject* previousObject=nullptr;
    std::uint8_t cellMask=all,objectMask=all;
    std::size_t kept=0;
    for(auto& candidate:candidates) {
        const auto* object=candidate.Object;
        if(previousObject!=object) {
            previousObject=object;
            const auto* cell=object->Vegetation?object->Vegetation->Cell:nullptr;
            if(previousCell!=cell) {
                previousCell=cell;
                cellMask=cell&&cell->HasBounds?intersect(cell->WorldBox,all):all;
            }
            objectMask=cellMask;
            if(objectMask&&object->CullBoxKnown&&!object->Skinned) {
                objectMask=intersect(object->CullBox,objectMask);
                for(std::uint32_t i=0;i<cascades.Count&&objectMask;++i)
                    if((objectMask&(1u<<i))&&!receivers[i].Rays.MayReach(candidate.World))
                        objectMask&=~(1u<<i);
            } else if(objectMask)
                for(std::uint32_t i=0;i<cascades.Count;++i)
                    if((objectMask&(1u<<i))&&!IntersectsShadowClip(candidate.World,cascades.Entries[i].ViewProjection,&receivers[i]))
                        objectMask&=~(1u<<i);
        }
        if(!objectMask)continue;
        candidate.VisibleCascades=objectMask;
        candidates[kept++]=candidate;
    }
    candidates.resize(kept);
}

void Renderer::SortShadowCandidates(std::vector<ShadowCandidate>& candidates) {
    std::stable_sort(candidates.begin(),candidates.end(),[](const ShadowCandidate& a,const ShadowCandidate& b) {
        if(a.Mesh->SortRank!=b.Mesh->SortRank)return a.Mesh->SortRank<b.Mesh->SortRank;
        if(a.FirstIndex!=b.FirstIndex)return a.FirstIndex<b.FirstIndex;
        if(a.IndexCount!=b.IndexCount)return a.IndexCount<b.IndexCount;
        if(a.Mask!=b.Mask)return !a.Mask||(b.Mask&&a.Mask->SortRank<b.Mask->SortRank);
        if(!a.Mask&&bool(a.VegetationFade)!=bool(b.VegetationFade))return !a.VegetationFade;
        if(a.DoubleSided!=b.DoubleSided)return a.DoubleSided<b.DoubleSided;
        if(a.Instancing!=b.Instancing)return a.Instancing<b.Instancing;
        if(bool(a.Object->Vegetation)!=bool(b.Object->Vegetation))return !a.Object->Vegetation;
        if(a.Object->Skinned!=b.Object->Skinned)return a.Object->Skinned<b.Object->Skinned;
        return a.Object->Negative<b.Object->Negative;
    });
}

void Renderer::AppendShadowBatch(const ShadowCandidate& caster,bool instancing,
    std::vector<ShadowBatch>& batches,std::vector<std::uint32_t>& indices) {
    if((instancing||caster.Object->Vegetation)&&caster.Instancing&&!batches.empty()) {
        auto& batch=batches.back();
        const auto& first=*batch.Caster;
        if((instancing||first.Object->Vegetation)&&first.Instancing&&first.Mesh==caster.Mesh&&first.FirstIndex==caster.FirstIndex&&
            first.IndexCount==caster.IndexCount&&first.DoubleSided==caster.DoubleSided&&first.Mask==caster.Mask&&
            (first.Mask||bool(first.VegetationFade)==bool(caster.VegetationFade))&&
            bool(first.Object->Vegetation)==bool(caster.Object->Vegetation)&&
            first.Object->Skinned==caster.Object->Skinned&&
            first.Object->Negative==caster.Object->Negative) {
            if(batch.Count==1&&!first.Object->Vegetation)indices.push_back(InstanceSlot(*first.Object,first.VegetationFade));
            indices.push_back(InstanceSlot(*caster.Object,caster.VegetationFade));
            ++batch.Count;
            return;
        }
    }
    batches.push_back({&caster,indices.size()});
    // A lone vegetation draw still reads its fade from the bound slot stream.
    if(caster.Object->Vegetation)indices.push_back(InstanceSlot(*caster.Object,caster.VegetationFade));
}

bool Renderer::DrawShadowAtlas(GRHI::ICommandBuffer& command,GRHI::ITexture& atlas,
    const FrameView& view,const RuntimeShadowMath::CascadeSet& cascades,
    std::uint32_t tile,std::uint32_t columns,const std::vector<ShadowCandidate>& candidates,
    InstanceStream& stream,std::uint32_t cascadeMask,const std::vector<ShadowRegion>* repair,
    const RuntimeShadowMath::ReceiverFootprint* receivers) {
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
            const auto* footprint=receivers?&receivers[cascade]:nullptr;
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
                if(!footprint&&object.CullBoxKnown&&!object.Skinned) {
                    // Reuse the transformed local mesh bounds. A world AABB
                    // expands again when projected onto the light's tilted axes.
                    if(frustum.Intersects(object.CullBox))AppendShadowBatch(candidate,instancing,work.Batches,stream.Indices);
                    continue;
                }
                if(IntersectsShadowClip(candidate.World,projection,footprint))
                    AppendShadowBatch(candidate,instancing,work.Batches,stream.Indices);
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
    if(!UploadInstanceStream(command,stream))return false;

    const bool preserveOtherTiles=repair||cascadeMask!=allCascades;
    GRHI::RenderPassDesc passDescription;
    passDescription.DepthTarget=atlas.GetDepthTargetView();
    passDescription.DepthLoad=preserveOtherTiles?GRHI::LoadOp::Load:GRHI::LoadOp::Clear;
    passDescription.DepthStore=GRHI::StoreOp::Store;
    passDescription.ClearDepth=1;
    auto* pass=command.BeginRenderPass(passDescription);
    if(!pass)return Fail(DeviceError("Begin depth-only directional shadow pass"));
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
    if(filterPrimary&&_ShadowSceneID==sceneID) {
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
    bool pendingMask=false,hasBillboards=skipStatic&&_ShadowHasBillboards;
    const auto collectCaster=[&](DrawObject& object,bool dynamic) {
        if(object.Inactive||object.VegetationRangeCulled||object.ShadowMode==ShadowCastingMode::Off||!(light.CullingMask&(std::uint32_t{1}<<object.Layer))||!object.Geometry||
            (object.Skinned&&!object.SkinPoseReady))return;
        auto* mesh=object.Geometry;
        Bounds local=mesh->Data.LocalBounds;
        if(mesh->CullBoundsKnown)local={mesh->CullMinimum*.5f+mesh->CullMaximum*.5f,mesh->CullMaximum*.5f-mesh->CullMinimum*.5f};
        if(object.Skinned)local=_SkinnedDraws[object.SkinStateIndex].LocalBounds;
        auto world=CasterBounds(local,object.Model);
        world.Extents.X+=object.WindPadding;
        world.Extents.Z+=object.WindPadding;
        auto& casters=dynamic?dynamicCasters:staticCasters;
        auto& bounds=dynamic?dynamicBounds:staticBounds;
        const auto previousCount=casters.size();
        const auto collectGeometry=[&](MeshGPU* geometry,std::uint8_t fade) {
            for(const auto& section:geometry->Data.Sections) {
                if(!section.IndexCount)continue;
                const auto* material=ShadowSectionMaterial(object,section);
                if(!material)continue;
                const Material* mask=nullptr;
                if(!PrepareShadowMask(object,section,*material,mask,pendingMask))continue;
                // Distance-filtered cutouts depend on the same camera as authored cards.
                hasBillboards|=mask&&(material->Billboard||
                    (object.Vegetation&&material->AlphaClip&&_VegetationEffects.DistanceAAStrength>0));
                const bool doubleSided=material->DoubleSided||object.ShadowMode==ShadowCastingMode::TwoSided;
                casters.push_back({&object,geometry,world,section.FirstIndex,section.IndexCount,doubleSided,
                    bool(object.Vegetation)||material->EnableGPUInstancing,mask,fade});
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
                primaryBounds.emplace_back(object.InstanceIndex,world);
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
        for(std::size_t i=0;i<_SceneObjects.size();++i) {
            auto& object=_SceneObjects[i];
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
        if(!filterPrimary)SortShadowCandidates(staticCasters);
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
        previous.reserve(_PrimaryShadowCasterBounds.size());
        for(const auto& [id,bounds]:_PrimaryShadowCasterBounds)previous.emplace(id,bounds);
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
        const auto& fittingCasters=unchangedStatic?_StaticShadowCandidates:staticCasters;
        if(!RuntimeShadowMath::Build(fitCamera,fitAspect,light.TowardsLight,settings.Distance,
            settings.CascadeCount,tile,fittingBounds.data(),fittingBounds.size(),cascades,fitScale,nullptr,refitMask,
            settings.CascadeSplits,filterRadius,settings.NormalBias,light.GridOrigin-_Space.Origin))
            return Fail("Could not fit directional shadow cascades");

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
        if(filterPrimary) {
            std::array<RuntimeShadowMath::ReceiverFootprint,4> receivers;
            if(drawMask==allCascades&&!scrollMask&&!unchangedStatic&&
               RuntimeShadowMath::BuildReceiverFootprints(fitCamera,fitAspect,cascades,tile,uniform.Bias,filterRadius,receivers)) {
                FilterShadowCandidates(staticCasters,cascades,receivers.data());
                _PrimaryShadowReceiverCulled=true;
            }
            SortShadowCandidates(staticCasters);
        }
        if(drawMask&&!DrawShadowAtlas(command,*_ShadowAtlas,view,cascades,tile,columns,fittingCasters,
            _StaticShadowInstances,drawMask,scrollMask?&updates:nullptr))return false;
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
        SortShadowCandidates(dynamicCasters);
        std::array<RuntimeShadowMath::ReceiverFootprint,4> receivers;
        const bool cullReceivers=useReceiverFootprints&&RuntimeShadowMath::BuildReceiverFootprints(
            fitCamera,fitAspect,cascades,tile,uniform.Bias,filterRadius,receivers);
        if(!DrawShadowAtlas(command,*_DynamicShadowAtlas,view,cascades,tile,columns,dynamicCasters,
            _DynamicShadowInstances,allCascades,nullptr,cullReceivers?receivers.data():nullptr))return false;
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
    _ShadowRecorded=!pendingMask;
    return true;
}
}
