#include "RuntimeRenderer.h"
#include "RuntimeCellVisibility.h"
#include "RuntimeRenderResourceCache.h"
#include "GRuntime.h"
#include "Components/MeshComponent.h"
#include "Components/SkinnedMeshRendererComponent.h"
#include "Scene.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <numeric>

namespace GRuntime {
void Renderer::RefreshSkinPoses(const Scene& scene,const RenderFrustum::Frustum& frustum) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/skin_pose_and_bounds");
    _HasStorageSkin=false;
    constexpr std::size_t minimumBatch=128,maximumBatch=1024;
    const bool matchingScene=_ObjectSnapshotKnown&&_ObjectSceneID==scene.GetInstanceID();
    auto& workers=_Runtime.GetRenderWorkers();
    if(_SkinnedDraws.size()<minimumBatch||workers.WorkerCount()==0) {
        for(auto& skin:_SkinnedDraws)
            if(!_SceneObjects[skin.ObjectIndex].Inactive)RefreshSkinPose(skin,scene,matchingScene,frustum);
        return;
    }

    struct WorkItem {
        std::size_t SkinIndex;
        const MeshGPU* Geometry;
        std::span<const Mat4> Palette;
        Mat4d Model;
        const RenderFrustum::Box* CachedWorld;
        bool CalculateLocal;
        PreparedSkinBounds Result;
    };
    struct WorkBatch {
        std::vector<WorkItem> Items;
        const RenderFrustum::Frustum& Frustum;
    } batch{{},frustum};
    batch.Items.reserve(std::min(maximumBatch,_SkinnedDraws.size()));
    const auto calculate=[](void* context,std::size_t begin,std::size_t end) noexcept {
        auto& work=*static_cast<WorkBatch*>(context);
        auto* items=work.Items.data();
        for(auto i=begin;i<end;++i) {
            auto& item=items[i];
            auto& result=item.Result;
            if(item.CalculateLocal&&!TryConservativeSkinPoseBounds(*item.Geometry,item.Palette,result.Local)) {
                result.NeedsExactFallback=true;
                continue;
            }
            if(!item.CachedWorld)
                result.World.emplace(result.Local.Center-result.Local.Extents,result.Local.Center+result.Local.Extents,item.Model);
            result.Outside=!work.Frustum.Intersects(item.CachedWorld?*item.CachedWorld:*result.World);
        }
    };
    const auto flush=[&] {
        const bool dispatch=batch.Items.size()>=minimumBatch;
        if(dispatch) {
            GAMESPROUT_FRAME_COUNT(Runtime, "render/skin_bounds_worker_jobs", batch.Items.size());
            GAMESPROUT_FRAME_SCOPE(Runtime, "render/skin_bounds_worker_batch");
            workers.RunBlocks(batch.Items.size(),&batch,calculate);
        }
        for(const auto& item:batch.Items) {
            auto& skin=_SkinnedDraws[item.SkinIndex];
            ApplySkinPose(skin,skin.SnapshotMesh,skin.SnapshotSkin,item.Palette,frustum,dispatch?&item.Result:nullptr);
        }
        batch.Items.clear();
    };

    for(std::size_t i=0;i<_SkinnedDraws.size();++i) {
        auto& skin=_SkinnedDraws[i];
        const auto& object=_SceneObjects[skin.ObjectIndex];
        if(object.Inactive)continue;
        const auto* mesh=object.Geometry;
        const bool matchingStructure=matchingScene&&_ObjectAuthoringBatch==_Runtime._NextAuthoringBatch&&
            scene.HasSameRenderStructure(_ObjectSceneRevision);
        const auto* source=matchingStructure?skin.SnapshotSkin:nullptr;
        if(!mesh||mesh->Morph||object.FollowsSurface()||!source||!skin.SnapshotMesh||source->_SkinPose.empty()||!mesh->HasCompleteSkinBindings()||
           source->_SkinPose.size()!=mesh->Data.Bones.size()||
           !_Runtime.IsInScene(source->_OwnerState)) {
            // Complete earlier draws before resource providers, Animator or custom
            // getters can run. Their callbacks may read or invalidate current data.
            flush();
            RefreshSkinPose(skin,scene,matchingScene,frustum);
            continue;
        }
        // These render-owned values and validated built-in palettes are stable
        // until the synchronous batch is joined. _SkinScratch is never borrowed.
        const std::span<const Mat4> palette(source->_SkinPose);
        const bool samePose=IsSameSkinPose(object,skin,palette,source);
        const auto* cachedWorld=samePose&&object.CullBoxKnown?&object.CullBox:nullptr;
        const bool calculateLocal=!samePose&&!HasCachedSkinBounds(*mesh,source);
        const auto& local=samePose?skin.LocalBounds:source->_SkinPoseBounds;
        batch.Items.push_back({i,mesh,palette,_Space.RelativeModel(object.WorldModel),cachedWorld,calculateLocal,{local}});
        if(batch.Items.size()==maximumBatch)flush();
    }
    flush();
}

void Renderer::RefreshSkinPose(SkinnedDrawState& skin,const Scene& scene,bool matchingScene,
    const RenderFrustum::Frustum& frustum) {
    auto& object=_SceneObjects[skin.ObjectIndex];
    if(!object.Geometry)object.Geometry=Mesh(object.Mesh,false,object.FollowsSurface());
    auto* mesh=object.Geometry;
    const bool shapeChanged=mesh&&(mesh->Morph||object.FollowsSurface())&&!object.MorphResolved;
    if(shapeChanged&&!ResolveGeometry(object,*mesh,true)) {
        object.SkinPoseReady=false;
        _PreparedKnown=false;
        return;
    }
    // Check after resource-provider calls. A command batch can retire an
    // object even when it removes the last world renderer before destruction.
    // The enclosing RuntimeOperation defers frees while this pass is running.
    const bool matchingStructure=matchingScene&&_ObjectAuthoringBatch==_Runtime._NextAuthoringBatch&&
        scene.HasSameRenderStructure(_ObjectSceneRevision);
    if(!matchingStructure) {
        skin.SnapshotSkin=nullptr;
        skin.SnapshotMesh=nullptr;
    }
    auto* snapshotSkin=skin.SnapshotSkin;
    if(snapshotSkin&&snapshotSkin->_SkinPose.empty())snapshotSkin=nullptr;
    auto* node=snapshotSkin?snapshotSkin->_OwnerState->Object:_Runtime.QueryGameObject(object.ObjectID);
    SkinnedMeshRendererComponent* overrideSkin=nullptr;
    auto palette=mesh&&node?SkinMatrices(*node,*mesh,_SkinScratch,&overrideSkin,snapshotSkin):std::nullopt;
    auto* component=snapshotSkin?skin.SnapshotMesh:
        (node?dynamic_cast<MeshComponent*>(node->GetComponent<IMeshComponent>()):nullptr);
    if(!snapshotSkin&&matchingStructure&&overrideSkin&&component) {
        // Only a validated built-in override takes this path. Custom and
        // animator-provided palettes keep their existing component lookups.
        skin.SnapshotSkin=overrideSkin;
        skin.SnapshotMesh=component;
    }
    if(shapeChanged&&palette&&IsSameSkinPose(object,skin,*palette,overrideSkin)&&
       !SkinPoseBounds(*mesh,*palette,skin.LocalBounds,object.Shape.get()))palette=std::nullopt;
    ApplySkinPose(skin,component,overrideSkin,palette,frustum);
}

bool Renderer::IsSameSkinPose(const DrawObject& object,const SkinnedDrawState& skin,std::span<const Mat4> palette,
    const SkinnedMeshRendererComponent* overrideSkin) {
    return object.SkinPoseReady&&object.SkinMatrices.size()==palette.size()&&
        (overrideSkin?skin.OverrideRevision!=0&&skin.OverrideRevision==overrideSkin->_SkinPoseRevision:
            (palette.empty()||!std::memcmp(palette.data(),object.SkinMatrices.data(),palette.size_bytes())));
}

bool Renderer::HasCachedSkinBounds(const MeshGPU& mesh,const SkinnedMeshRendererComponent* overrideSkin) {
    return overrideSkin&&mesh.SkinBoundsIdentity&&overrideSkin->_SkinBoundsMeshIdentity==mesh.SkinBoundsIdentity;
}

void Renderer::ApplySkinPose(SkinnedDrawState& skin,MeshComponent* component,SkinnedMeshRendererComponent* overrideSkin,
    std::optional<std::span<const Mat4>> palette,const RenderFrustum::Frustum& frustum,const PreparedSkinBounds* prepared) {
    auto& object=_SceneObjects[skin.ObjectIndex];
    const auto* mesh=object.Geometry;
    const bool usePrepared=prepared&&!prepared->NeedsExactFallback;
    bool ready=palette.has_value();
    if(ready) {
        if(!IsSameSkinPose(object,skin,*palette,overrideSkin)) {
            if(!object.FollowsSurface()&&HasCachedSkinBounds(*mesh,overrideSkin)) {
                skin.LocalBounds=overrideSkin->_SkinPoseBounds;
            } else {
                if(usePrepared)skin.LocalBounds=prepared->Local;
                else ready=SkinPoseBounds(*mesh,*palette,skin.LocalBounds,object.Shape.get());
                if(ready&&overrideSkin&&!object.FollowsSurface()) {
                    overrideSkin->_SkinBoundsMeshIdentity=mesh->SkinBoundsIdentity;
                    overrideSkin->_SkinPoseBounds=skin.LocalBounds;
                }
            }
            if(ready) {
                if(overrideSkin) {
                    object.SkinMatrices.resize(palette->size());
                    std::copy_n(palette->data(),palette->size(),object.SkinMatrices.data());
                } else object.SkinMatrices.swap(_SkinScratch);
                object.SkinUploadDirty=true;
                object.CullBoxKnown=false;
            }
        }
        if(ready&&component&&component->_Mesh==object.Mesh)component->_Bounds=skin.LocalBounds;
    } else if(!mesh&&component&&component->_Mesh==object.Mesh)component->_Bounds={};
    if(object.SkinPoseReady!=ready) {
        _PreparedKnown=false;
        if(_VegetationCells.empty())_OpaqueDrawOrderKnown=false;
    }
    object.SkinPoseReady=ready;
    skin.OverrideRevision=overrideSkin?overrideSkin->_SkinPoseRevision:0;
    if(!ready) {object.SkinMatrices.clear();object.CullBoxKnown=false;}
    if(!ready)return;
    if(object.SkinMatrices.size()>skin.PaletteCapacity)_SkinPaletteRemap=true;
    _HasStorageSkin|=RequiresSkinStorage(object);
    // Bounds are derived from the current skin palette, including vertices
    // that move across the frustum independently of their object transform.
    // The shadow passes still read every caster's palette and pose bounds.
    if(!object.CullBoxKnown) {
        const auto& bounds=skin.LocalBounds;
        object.CullBox=usePrepared?*prepared->World:
            RenderFrustum::Box(bounds.Center-bounds.Extents,bounds.Center+bounds.Extents,_Space.RelativeModel(object.WorldModel));
        object.CullBoxKnown=true;
    }
    const bool outside=usePrepared?prepared->Outside:!frustum.Intersects(object.CullBox);
    if(outside!=object.SkinOutsideFrustum)_PreparedKnown=false;
    object.SkinOutsideFrustum=outside;
}

const MaterialRenderData* Renderer::ShadowSectionMaterial(const DrawObject& object,const MeshSection& section) const {
    // The opaque base determines the surface's silhouettes and sidedness.
    // A painted section casts once regardless of how many targets it uses.
    const auto& terrain=object.Geometry->Data.TerrainMaterials;
    auto* material=object.TerrainBase;
    if(!material&&section.MaterialSlot<object.CachedMaterials().size()) {
        material=object.CachedMaterials()[section.MaterialSlot];
        if(!material&&terrain.empty()&&!object.MaterialBindings()[section.MaterialSlot].Guid.empty())return nullptr;
    }
    if(!material)return &_DefaultMaterial;
    if(!material->Data.Shader.Guid.empty()) {
        if(terrain.size()>1)return &_DefaultMaterial;
        if(!material->BoundShader||!material->BoundShader->DepthFragment||
           (material->BoundShader->Data.Passes.front().Vertex.UsesTangent&&object.Geometry->Data.TangentOffset<0)||
           (object.Skinned&&!material->BoundShader->SkinnedVertex))return nullptr;
    }
    return &material->Data;
}

bool Renderer::PrepareMaterialTextures(PreparedDraw& draw) {
    const auto& material=*draw.Material;
    const bool hasUV=draw.Mesh->Data.UVOffset>=0;
    if(!draw.Shader && hasUV && !material.BaseColorTexture.Guid.empty()) {
        bool pending=false;
        if(draw.CachedMaterial->BaseColorTexture)draw.Texture=draw.CachedMaterial->BaseColorTexture;
        else {
            GAMESPROUT_FRAME_SCOPE(Runtime,"render/resolve_base_texture");
            draw.Texture=MaterialTexture(*draw.CachedMaterial,false,pending);
        }
        // A white placeholder would temporarily fill holes in masked foliage.
        if(!draw.Texture&&(!pending||material.AlphaClip||material.Billboard))return false;
    }
    if(material.ShadingModel!=MaterialShadingModel::Lit)return true;
    if(!material.NormalTexture.Guid.empty()) {
        if(!hasUV){Diagnostic("Lit normal map requires mesh UV coordinates");return false;}
        bool pending=false;
        if(draw.CachedMaterial->NormalTexture)draw.NormalTexture=draw.CachedMaterial->NormalTexture;
        else {
            GAMESPROUT_FRAME_SCOPE(Runtime,"render/resolve_normal_texture");
            draw.NormalTexture=MaterialTexture(*draw.CachedMaterial,true,pending);
        }
        if(!draw.NormalTexture&&!pending)return false;
        if(draw.NormalTexture&&draw.NormalTexture->SRGB){Diagnostic("Lit normal map must be imported in Linear color space");return false;}
    }
    if(!draw.CachedMaterial)return true;
    auto& surface=draw.CachedMaterial->Surface;
    if(surface.BoundGeneration!=_ResourceGeneration) {
        surface.BoundGeneration=_ResourceGeneration;
        surface.BoundORM=surface.BoundTransmission=nullptr;
    }
    const auto linearMap=[&](const ResourceReference& reference,const char* label,TextureGPU*& ready) -> TextureGPU* {
        if(reference.Guid.empty())return nullptr;
        if(!hasUV){Diagnostic(std::string(label)+" requires mesh UV coordinates");return nullptr;}
        if(ready)return ready;
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/resolve_surface_texture");
        bool pending=false;
        auto* map=Texture(reference,&pending);
        if(map&&map->SRGB){Diagnostic(std::string(label)+" must be imported in Linear color space");return nullptr;}
        return ready=map;
    };
    draw.ORMTexture=linearMap(surface.ORM,"Lit ORM map",surface.BoundORM);
    if(surface.TransmissionStrength>0)
        draw.TransmissionTexture=linearMap(surface.Transmission,"Lit transmission map",surface.BoundTransmission);
    return true;
}

void Renderer::AppendTerrainLayers(const PreparedDraw& base,std::vector<PreparedDraw>& draws) {
    const auto& materials=base.Mesh->Data.TerrainMaterials;
    const auto first=draws.size();
    std::uint8_t laterChannels=0;
    // Resolve backwards to account only for layers that will actually draw.
    for(std::size_t index=materials.size()-1;index>0;--index) {
        const auto bit=std::uint8_t(1u<<(index-1));
        const auto& reference=materials[index];
        if(!(base.Mesh->TerrainChannels&bit)||reference.Guid.empty())continue;
        auto* material=MaterialData(reference);
        if(!material)continue;
        if(!material->Data.Shader.Guid.empty()) {
            Diagnostic("Terrain target layers require built-in Preview or Lit materials");
            continue;
        }
        if(_PlanarShadowSource&&material->Data.PlanarReflection)continue;
        PreparedDraw layer{base.Object,base.Mesh,base.Section,&material->Data,&reference,nullptr,nullptr,material};
        if(!PrepareMaterialTextures(layer))continue;
        layer.SectionOrdinal=base.SectionOrdinal;
        layer.TerrainDoubleSided=base.Material->DoubleSided;
        layer.TerrainChannel=static_cast<std::uint8_t>(index);
        layer.LaterTerrainChannels=laterChannels;
        draws.push_back(layer);
        laterChannels|=bit;
    }
    std::reverse(draws.begin()+first,draws.end());
}

void Renderer::PrepareDraws(const FrameView& view,const Mat4& viewProjection) {
    // The color list can be kept as long as the sampled poses stay on the
    // same side of the view frustum. Planar captures have their own frustum.
    const RenderFrustum::Frustum frustum(viewProjection);
    RefreshSkinPoses(static_cast<const Scene&>(*view.Scene),frustum);
    const auto& position=view.Camera.Position;
    const auto& current=view.Camera.Projection;const auto& previous=_PreparedCamera.Projection;
    const bool sameCamera=(_VegetationCells.empty()||_PreparedVegetationCamera==view.RenderView::Camera.Position)&&
       !std::memcmp(_PreparedViewProjection.Data,viewProjection.Data,sizeof(viewProjection.Data))&&
       !std::memcmp(_PreparedCamera.View.Data,view.Camera.View.Data,sizeof(view.Camera.View.Data))&&
       current.Projection==previous.Projection&&current.VerticalFovRadians==previous.VerticalFovRadians&&
       current.OrthographicHeight==previous.OrthographicHeight&&current.NearPlane==previous.NearPlane&&
       current.FarPlane==previous.FarPlane&&current.CullingMask==previous.CullingMask&&
       position.X==_PreparedCamera.Position.X&&position.Y==_PreparedCamera.Position.Y&&position.Z==_PreparedCamera.Position.Z;
    // Probes and planar receivers use per-object bounds after
    // this pass. Keep every draw available whenever one of them is active.
    auto& plants=_PlantPackets;
    const auto& lighting=view.Scene->GetEnvironmentLighting();
    const bool groupPlants=!_VegetationCells.empty()&&
        (!view.EnableReflectionProbes||lighting.ReflectionProbes.empty())&&
        (!view.EnablePlanarReflections||!lighting.PlanarReflection.Enabled);
    if(_PreparedKnown&&sameCamera&&plants.CanGroup==groupPlants) {
        _Statistics.VisibleObjects+=_PreparedVisible;_Statistics.SkippedObjects+=_PreparedSkipped;
        _Statistics.VisibleVegetationInstances+=_PreparedVisiblePlants;
        _VegetationLODStats=_PreparedVegetationLOD;
        Diagnostic(_PreparedDiagnostic);return;
    }
    // DrawObject/material addresses are stable until Extract or SyncRevision
    // invalidates this list. Camera movement rebuilds visibility and transparent sorting.
    _PreparedKnown=false;_PreparedDraws.clear();_ColorInstanceBatchesKnown=false;
    _HasShaderSkin=false;_HasMorphs=false;_HasMaterialOverrides=false;_AnimatedShadowShader=false;
    const auto visibleBefore=_Statistics.VisibleObjects,skippedBefore=_Statistics.SkippedObjects;
    const auto diagnosticBefore=_Error.size();
    bool missingShaderDefaults=false;
    auto& objects=_SceneObjects;
    static const ResourceReference defaultMaterialReference;
    auto& visible=_VisibleDrawScratch;
    visible.clear();
    _VisibleTransparentSlots.clear();
    constexpr auto invisible=std::numeric_limits<std::size_t>::max();
    {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/vegetation_selection");
        PrepareVegetationCells(frustum,view.RenderView::Camera.Position);
    }
    const bool rebuildOpaqueOrder=!_OpaqueDrawOrderKnown;
    std::size_t lastVisiblePlant=invisible;
    _PreparedVisiblePlants=0;
    _PreparedVegetationLOD={};
    // In mixed scenes the resident order covers vegetation only. Mesh,
    // material and activation changes on ordinary objects must not sort all
    // authored plants (including every off-camera LOD) again.
    const bool splitOrder=!_VegetationCells.empty();
    plants.CanGroup=groupPlants;
    const auto withinPrefetchRange=[&view](const DrawObject& object) {
        constexpr double radius=80.;
        const Vector3d delta=object.WorldModel.Translation()-view.RenderView::Camera.Position;
        return delta.Dot(delta)<=radius*radius;
    };
    const bool resetBindings=rebuildOpaqueOrder||plants.PrefetchEnabled!=_TexturePrefetchEnabled||
        plants.PrefetchRevision!=_SeenTexturePrefetchRevision;
    bool reusePlants=splitOrder&&!resetBindings&&plants.ColorKnown;
    if(splitOrder&&!resetBindings&&(!sameCamera||!reusePlants)) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/vegetation_visibility");
        // Finish all culling before material lookups. Workers only read the
        // frozen snapshot and write disjoint compact ranges. Texture requests
        // and diagnostics still follow the original traversal on the caller.
        auto& blocks=plants.Visibility;
        blocks.clear();
        std::size_t count=0;
        for(auto& [id,cell]:_VegetationCells) {
            if(cell.Outside)continue;
            for(std::size_t j=0;j<cell.Parts.size();++j) {
                const auto& cache=cell.Parts[j].MaterialCache;
                auto& binding=plants.Bindings[cell.ColorBase+j];
                binding.Resolved=std::all_of(cache.begin(),cache.end(),[](const auto* m) {
                    return m&&m->Data.Shader.Guid.empty();
                });
                // An earlier visible instance can populate a missing slot
                // between this snapshot and the first nearby offscreen one.
                binding.PendingPrediction=_TexturePrefetchEnabled&&
                    std::any_of(cache.begin(),cache.end(),[](const auto* m) {
                        return !m||(!m->TexturePrefetchConsidered&&!m->TexturePredictionDeferred);
                    });
            }
            const auto size=cell.ColorItems.size();
            count+=size;
            for(std::size_t j=0;j<size;j+=256)
                blocks.push_back({&cell,j,std::min(size,j+256)});
        }
        struct Work {
            std::span<VegetationPackets::VisibilityBlock> Blocks;
            const std::vector<DrawObject>& Objects;
            const std::vector<VegetationPackets::PartBinding>& Bindings;
            const RenderFrustum::Frustum& Volume;
            const decltype(withinPrefetchRange)& Nearby;
        } work{blocks,objects,plants.Bindings,frustum,withinPrefetchRange};
        const auto mark=[](void* context,std::size_t begin,std::size_t end) noexcept {
            const auto& w=*static_cast<const Work*>(context);
            for(auto& block:w.Blocks.subspan(begin,end-begin)) {
                auto& cell=*block.Cell;
                bool changed=false;
                for(auto j=block.First;j<block.End;++j) {
                    auto& item=cell.ColorItems[j];
                    if(item.Culled)continue;
                    const auto& draw=w.Objects[cell.First+j];
                    item.Tested=draw.CullBoxKnown;
                    const bool outside=item.Tested&&!w.Volume.Intersects(draw.CullBox);
                    item.Predict=outside&&w.Bindings[cell.ColorBase+item.Part].PendingPrediction&&
                        !item.ShadowsOnly&&w.Nearby(draw);
                    changed|=item.Outside!=outside||item.Predict||!item.Tested;
                    item.Outside=outside;
                }
                block.Changed=changed;
            }
        };
        if(count>=2048)RunCellVisibility(_Runtime.GetRenderWorkers(),blocks.size(),&work,mark);
        else mark(&work,0,blocks.size());
        reusePlants&=std::none_of(blocks.begin(),blocks.end(),[](const auto& block){return block.Changed;});
    }
    // Cache only complete packets. A pending visible texture must still
    // promote its request or report its loading failure on a later frame.
    bool completePlants=splitOrder;
    if(reusePlants) {
        GAMESPROUT_FRAME_COUNT(Runtime,"render/reused_vegetation_draws",plants.Color.size());
        _Statistics.VisibleObjects+=plants.Visible;
        _Statistics.SkippedObjects+=plants.Skipped;
        _PreparedVisiblePlants=plants.Plants;
        _PreparedVegetationLOD=plants.LOD;
    } else {
        plants.ColorKnown=false;
        plants.Color.clear();
        plants.ColorSources.clear();
        plants.ColorOrder.clear();
        plants.ColorBatches.clear();
        plants.ColorSlots.clear();
        for(auto* state:plants.VisibleStates)state->Visible.clear();
        plants.VisibleStates.clear();
        if(resetBindings) {
            plants.Bindings.clear();
            plants.ColorStates.clear();
            std::size_t parts=0;
            for(auto& [id,cell]:_VegetationCells) {
                cell.ColorBase=parts;
                parts+=cell.Parts.size();
            }
            plants.Bindings.resize(parts);
        }
        plants.Visible=plants.Skipped=0;
    }
    const auto skip=[&](const DrawObject& object,std::uint32_t count=1) {
        _Statistics.SkippedObjects+=count;
        if(object.Vegetation)plants.Skipped+=count;
    };
    auto& ordinary=_VisibleOrdinarySlots;
    OrdinaryPackets* packets=nullptr;
    const bool canPack=groupPlants&&view.EnableGPUInstancing;
    // Only reserve a table after the normal sort actually found repeated
    // instanced sections. Unique meshes and single-object views do not pay.
    if(canPack&&!rebuildOpaqueOrder&&_OrdinaryPackets&&_OrdinaryPackets->Expected) {
        packets=_OrdinaryPackets.get();
        const auto capacity=std::bit_ceil(2*packets->Expected);
        packets->Buckets.assign(capacity,{invisible,invisible});
        packets->Sequence.reserve(packets->Expected);
    }
    if(_OrdinaryPackets) {
        _OrdinaryPackets->Expected=0;
        _OrdinaryPackets->Sequence.clear();
    }
    ordinary.clear();
    std::vector<PreparedDraw> opaqueSections;
    if(rebuildOpaqueOrder&&!splitOrder)opaqueSections.reserve(std::min(objects.size(),_OpaqueDrawOrder.size()));
    _VisibleOpaqueSlots.clear();
    if(!rebuildOpaqueOrder&&!splitOrder)_VisibleOpaqueSlots.resize(_OpaqueDrawOrder.size(),invisible);
    std::size_t nextOpaqueSlot=0;
    bool hasOpaqueShader=false;
    std::size_t cachedSections=0;
    // Only the first occurrence of a state needs a complete packet. Cold or
    // incomplete variants continue through the original material path.
    const auto appendVariant=[&](const VegetationPackets::GeometryBinding& variant,
                                 const DrawObject* object,std::uint32_t slot) {
        std::uint32_t ordinal=0;
        for(const auto& section:variant.Sections) {
            auto& state=*section.State;
            if(state.Visible.empty()) {
                auto* cached=section.CachedMaterial;
                PreparedDraw draw{object,variant.Mesh,variant.Mesh->Data.Sections[ordinal],
                    cached?&cached->Data:&_DefaultMaterial,section.Reference,state.Base,state.Normal,
                    cached,nullptr,false,0,ordinal};
                draw.ORMTexture=state.ORM;
                draw.TransmissionTexture=state.Transmission;
                draw.VegetationFade=static_cast<std::uint8_t>(slot>>25);
                state.Source=static_cast<std::uint32_t>(plants.ColorSources.size());
                plants.ColorSources.push_back(draw);
                plants.VisibleStates.push_back(&state);
            }
            state.Visible.push_back(plants.Color.size());
            plants.Color.push_back({object,section.Reference,state.Source,ordinal++,slot});
        }
        cachedSections+=variant.Sections.size();
    };
    for(std::size_t i=0;i<objects.size();++i) {
        auto& object=objects[i];
        if(object.Vegetation&&!rebuildOpaqueOrder) {
            const auto& cell=*object.Vegetation->Cell;
            if(reusePlants) {
                i+=cell.LocalTransforms.size()-1;
                continue;
            }
            if(cell.Outside) {
                skip(object,static_cast<std::uint32_t>(cell.LocalTransforms.size()));
                i+=cell.LocalTransforms.size()-1;
                continue;
            }
            if(!resetBindings) {
                const auto first=i;
                const auto skippedBeforeRun=plants.Skipped;
                for(;i<cell.First+cell.ColorItems.size();++i) {
                    const auto relative=i-cell.First;
                    const auto& item=cell.ColorItems[relative];
                    if(item.Culled){++plants.Skipped;continue;}
                    if(!item.Tested||item.Predict)break;
                    const auto& binding=plants.Bindings[cell.ColorBase+item.Part];
                    if(item.Outside&&binding.Resolved&&!item.ShadowsOnly){++plants.Skipped;continue;}
                    const auto& variants=binding.Variants;
                    const auto& primary=variants[item.Level*2+item.Negative];
                    const auto* secondary=item.Fade&&!cell.HasRanges?&variants[item.Secondary*2+item.Negative]:nullptr;
                    if(!primary.Mesh||(secondary&&!secondary->Mesh))break;
                    if(item.Outside){++plants.Skipped;continue;}
                    const auto slot=(cell.ResidentFirst+static_cast<std::uint32_t>(relative))|
                        (std::uint32_t(item.Fade)<<25);
                    appendVariant(primary,&objects[i],slot);
                    if(secondary)appendVariant(*secondary,&objects[i],slot^(64u<<25));
                    ++plants.Visible;
                    const auto plant=cell.First+item.Plant;
                    if(lastVisiblePlant!=plant) {
                        lastVisiblePlant=plant;
                        ++_PreparedVisiblePlants;
                        if(cell.HasLOD)++_PreparedVegetationLOD.VisibleInstances[item.Level];
                    }
                }
                if(i!=first) {
                    const auto skipped=plants.Skipped-skippedBeforeRun;
                    _Statistics.SkippedObjects+=skipped;
                    _Statistics.VisibleObjects+=static_cast<std::uint32_t>(i-first)-skipped;
                    --i;continue;
                }
            }
            if(object.VegetationRangeCulled) {
                skip(object);
                continue;
            }
        }
        if(rebuildOpaqueOrder)object.OpaqueSlots=0;
        if(object.Inactive||(object.Skinned&&!object.SkinPoseReady)) {skip(object);continue;}
        if(!object.Geometry&&!object.Vegetation)object.Geometry=Mesh(object.Mesh,false,object.FollowsSurface());
        auto* mesh=object.Geometry;
        if(object.Look&&!object.Look->Values.Materials.empty())_HasMaterialOverrides=true;
        if(mesh&&(mesh->Morph||object.FollowsSurface())) {
            if(!object.MorphResolved&&!ResolveGeometry(object,*mesh,true)) {skip(object);continue;}
            if(object.Shape)_HasMorphs=true;
        }
        // 更新已加载资源的派生 bounds；不修改节点属性、主相机、Undo 或源场景快照。
        if(!object.Vegetation&&!object.Skinned&&!object.MeshPreview&&!object.BoundsInitialized)if(auto* node=_Runtime.QueryGameObject(object.ObjectID)) {
            if(auto* component=dynamic_cast<MeshComponent*>(node->GetComponent<IMeshComponent>());
               component && component->_Mesh==object.Mesh) {
                component->_Bounds=object.Shape?Bounds{object.Minimum(*mesh)*.5f+object.Maximum(*mesh)*.5f,
                    object.Maximum(*mesh)*.5f-object.Minimum(*mesh)*.5f}:mesh?mesh->Data.LocalBounds:Bounds{};
                object.BoundsInitialized=true;
            }
        }
        if(!mesh) {skip(object);continue;}
        bool outside=object.Skinned&&object.SkinOutsideFrustum;
        if(!object.Skinned&&mesh->CullBoundsKnown) {
            if(!object.CullBoxKnown) {
                object.CullBox=RenderFrustum::Box(object.Minimum(*mesh),object.Maximum(*mesh),
                    _Space.RelativeModel(object.WorldModel),object.WindPadding);
                object.CullBoxKnown=true;
            }
            if(object.Vegetation) {
                auto& cell=*object.Vegetation->Cell;
                auto& item=cell.ColorItems[i-cell.First];
                if(resetBindings||!item.Tested)item.Outside=!frustum.Intersects(object.CullBox);
                outside=item.Outside;
            } else outside=!frustum.Intersects(object.CullBox);
        }
        if(outside&&splitOrder&&!rebuildOpaqueOrder&&object.ShadowMode!=ShadowCastingMode::ShadowsOnly&&
           !object.TerrainBase&&mesh->Data.TerrainMaterials.empty()) {
            // Mixed scenes have no resident ordinary section offsets to advance.
            // Keep terrain, user shaders, prediction and failures on the full path.
            const auto& bindings=object.CachedMaterials();
            if(std::all_of(bindings.begin(),bindings.end(),[&](const Material* material) {
                return material&&material->Data.Shader.Guid.empty()&&
                    (!_TexturePrefetchEnabled||material->TexturePrefetchConsidered||
                     material->TexturePredictionDeferred||!withinPrefetchRange(object));
            })) {
                skip(object);
                continue;
            }
        }
        auto* primary=object.RenderGeometry();
        auto* secondary=object.HasSecondaryLOD()?object.RenderGeometry(true):nullptr;
        const bool shadowsOnly=object.ShadowMode==ShadowCastingMode::ShadowsOnly;
        const auto& terrain=primary->Data.TerrainMaterials;
        object.TerrainBase=nullptr;
        if(!terrain.empty()&&!terrain.front().Guid.empty())object.TerrainBase=MaterialData(terrain.front());
        bool drawn=false,skipped=false;
        // Each LOD owns its own index ranges. Submit both meshes only during
        // an automatic transition, while keeping object/plant statistics unique.
        const auto primaryCount=primary->Data.Sections.size();
        const auto sectionCount=primaryCount+(secondary?secondary->Data.Sections.size():0);
        VegetationPackets::GeometryBinding* learn[2]{};
        if(object.Vegetation&&!outside&&!object.VegetationRangeCulled&&!shadowsOnly) {
            const auto& cell=*object.Vegetation->Cell;
            const auto& item=cell.ColorItems[i-cell.First];
            auto& variants=plants.Bindings[cell.ColorBase+item.Part].Variants;
            const auto start=[&](unsigned index,unsigned level) {
                auto& variant=variants[level*2+object.Negative];
                if(variant.Mesh)return;
                variant.Sections.clear();
                learn[index]=&variant;
            };
            start(0,object.VegetationLOD);
            if(secondary)start(1,object.SecondaryLOD);
        }
        for(std::size_t slot=0;slot<sectionCount;++slot) {
            const bool useSecondary=slot>=primaryCount;
            mesh=useSecondary?secondary:primary;
            const auto sectionOrdinal=useSecondary?slot-primaryCount:slot;
            const auto& section=mesh->Data.Sections[sectionOrdinal];
            const auto fade=std::uint8_t(object.VegetationFade^(useSecondary?64u:0u));
            if(!section.IndexCount) continue;
            const MaterialRenderData* material=&_DefaultMaterial;
            Material* cachedMaterial=nullptr;
            const ResourceReference* materialReference=&defaultMaterialReference;
            if(object.TerrainBase) {
                cachedMaterial=object.TerrainBase;material=&cachedMaterial->Data;materialReference=&terrain.front();
            } else if(section.MaterialSlot<object.MaterialBindings().size()) {
                const auto& reference=object.MaterialBindings()[section.MaterialSlot];
                const bool bound=!reference.Guid.empty()||reference.LocalID;
                if(bound||object.Look) {
                    auto*& cached=object.CachedMaterials()[section.MaterialSlot];
                    if(!cached) {
                        auto* original=bound?MaterialData(reference):nullptr;
                        if(original||!bound)cached=ResolveAppearance(object,section.MaterialSlot,original);
                    }
                    if(!cached&&bound&&terrain.empty()){skipped=true;continue;}
                    if(cached){cachedMaterial=cached;material=&cached->Data;materialReference=&reference;}
                }
            }
            if(object.Vegetation&&!material->Shader.Guid.empty()) {
                if(object.Vegetation->ShaderDiagnosticFrame!=_Frame) {
                    Diagnostic("Vegetation instance batches require built-in Preview or Lit materials: "+materialReference->Guid);
                    object.Vegetation->ShaderDiagnosticFrame=_Frame;
                }
                skipped=true;continue;
            }
            if(terrain.size()>1&&!material->Shader.Guid.empty()) {
                Diagnostic("A painted terrain base requires a built-in Preview or Lit material");
                cachedMaterial=nullptr;material=&_DefaultMaterial;materialReference=&defaultMaterialReference;
            }
            // The shadow pass still needs the resolved geometry and materials.
            if(shadowsOnly&&material->Shader.Guid.empty())continue;
            // The main viewport owns the planar pass and accepts only explicit
            // receivers. Exclude them from its mirrored view.
            if(_PlanarShadowSource&&material->PlanarReflection)continue;
            const bool builtin=material->Shader.Guid.empty();
            auto opaqueSlot=invisible;
            if(builtin&&!splitOrder) {
                opaqueSlot=nextOpaqueSlot++;
                if(rebuildOpaqueOrder) {
                    opaqueSections.push_back({&object,mesh,section,material,materialReference,nullptr,nullptr,
                        cachedMaterial,nullptr,false,0,sectionOrdinal});
                    opaqueSections.back().VegetationFade=fade;
                    _VisibleOpaqueSlots.push_back(invisible);
                }
            }
            // Cache slots for every authored part. Changing ranges then only
            // filters visibility and keeps the opaque order and resident matrices.
            if(object.VegetationRangeCulled){skipped=true;continue;}
            // User vertex shaders have no displacement-bounds contract yet;
            // only cull built-in materials with known vertex bounds.
            if(outside&&cachedMaterial&&_TexturePrefetchEnabled&&!cachedMaterial->TexturePrefetchConsidered) {
                // A nearby object just outside the view can appear on the
                // next turn. Prefetch its material once per resource revision.
                if(withinPrefetchRange(object))PredictMaterialTextures(*cachedMaterial);
            }
            if(outside&&builtin){skipped=true;continue;}
            ShaderGPU* shader=nullptr;bool transparent=false;
            if(!builtin) {
                shader=cachedMaterial->BoundShader;
                const bool needDefaults=!_ResourceCache.ShaderDefaults&&ShaderVertexLayout(mesh->Data).NeedsDefaults();
                if(!shader||needDefaults) {
                    GAMESPROUT_FRAME_SCOPE(Runtime,"render/resolve_custom_shader");
                    if(!shader) {
                        GAMESPROUT_FRAME_SCOPE(Runtime,"render/resolve_shader_binding");
                        shader=Shader(material->Shader);
                        if(!shader||!PrepareShaderMaterial(*cachedMaterial,*shader)){skipped=true;continue;}
                    }
                    if(needDefaults) {
                        if(missingShaderDefaults){skipped=true;continue;}
                        GAMESPROUT_FRAME_SCOPE(Runtime,"render/resolve_shader_vertices");
                        // The mesh already owns validated P/N and any supplied
                        // C/UV data. Only absent attributes use this one record.
                        constexpr ShaderVertexDefaults values{};
                        const GRHI::BufferInitialData initial{&values,sizeof(values)};
                        _ResourceCache.ShaderDefaults.reset(_Device.CreateBuffer(
                            {sizeof(values),GRHI::BufferUsage::Vertex},&initial));
                        if(!_ResourceCache.ShaderDefaults) {
                            Diagnostic(DeviceError("Create shared user Shader color/UV defaults"));
                            missingShaderDefaults=true;skipped=true;continue;
                        }
                    }
                }
                const auto& pass=shader->Data.Passes.front();
                if(pass.Vertex.UsesTangent&&mesh->Data.TangentOffset<0) {
                    Diagnostic("User Shader requires a tangent stream: "+object.Name);skipped=true;continue;
                }
                if(object.Skinned) {
                    if(pass.SkinnedVertex.Codes.empty()) {
                        Diagnostic("Missing skinned variant of user Shader: "+material->Shader.Guid);skipped=true;continue;
                    }
                    if(!PrepareSkinnedShader(*shader)) {Diagnostic(DeviceError("Create skinned user Shader"));skipped=true;continue;}
                    _HasShaderSkin=true;
                }
                if(object.ShadowMode!=ShadowCastingMode::Off&&shader->DepthFragment&&!_AnimatedShadowShader) {
                    const auto usesFrame=[](const auto& program) {
                        return std::any_of(program.Uniforms.begin(),program.Uniforms.end(),
                            [](const auto& block){return block.Source==ShaderUniformSource::Frame;});
                    };
                    _AnimatedShadowShader=usesFrame(pass.Vertex)||usesFrame(shader->Data.Passes[1].Fragment);
                }
                if(shadowsOnly)continue;
                transparent=pass.Blend!=ShaderBlendMode::Opaque;
            }
            VegetationPackets::ColorState* state=nullptr;
            if(object.Vegetation) {
                const VegetationPackets::ColorKey key{mesh,material,section.FirstIndex,section.IndexCount,object.Layer,
                    object.Negative,material->ShadingModel==MaterialShadingModel::Lit&&object.ReceiveShadows};
                state=&plants.ColorStates[key];
                if(state->Ready&&!state->Visible.empty()) {
                    if(learn[useSecondary])learn[useSecondary]->Sections.push_back({state,materialReference,cachedMaterial});
                    state->Visible.push_back(plants.Color.size());
                    plants.Color.push_back({&object,materialReference,state->Source,
                        static_cast<std::uint32_t>(sectionOrdinal),InstanceSlot(object,fade)});
                    drawn=true;
                    continue;
                }
            }
            // Combine only complete built-in bindings. Retain traversal
            // order so a later shader barrier or sort-rank tie can undo
            // grouping without a second provider call or another cull.
            OrdinaryPackets::Bucket* bucket=nullptr;
            if(packets&&!state&&builtin&&material->EnableGPUInstancing&&terrain.empty()&&
               !mesh->TerrainChannels&&!object.MeshPreview) {
                auto key=(reinterpret_cast<std::uintptr_t>(material)>>3)*131+(reinterpret_cast<std::uintptr_t>(mesh)>>3);
                key=(key*131+sectionOrdinal)*257+object.Layer*8+object.Skinned*4+object.Negative*2+
                    (material->ShadingModel==MaterialShadingModel::Lit&&object.ReceiveShadows);
                const auto mask=packets->Buckets.size()-1;
                auto slot=static_cast<std::size_t>((key*0x9e3779b97f4a7c15ull)>>32)&mask;
                bool repeated=false;
                for(unsigned probe=0;probe<16;++probe,slot=(slot+1)&mask) {
                    auto& entry=packets->Buckets[slot];
                    if(entry.Head==invisible){bucket=&entry;break;}
                    const auto source=packets->Sequence[entry.Head].Source;
                    const auto& first=visible[source];
                    if(first.Material!=material||first.Mesh!=mesh||first.SectionOrdinal!=sectionOrdinal||
                       first.Object->Layer!=object.Layer||first.Object->Negative!=object.Negative||
                       first.Object->Skinned!=object.Skinned||
                       (material->ShadingModel==MaterialShadingModel::Lit&&first.Object->ReceiveShadows!=object.ReceiveShadows))continue;
                    packets->Sequence[entry.Tail].Next=packets->Sequence.size();
                    entry.Tail=packets->Sequence.size();
                    packets->Sequence.push_back({&object,materialReference,source,invisible});
                    repeated=true;
                    break;
                }
                if(repeated){drawn=true;continue;}
            }
            PreparedDraw draw{&object,mesh,section,material,materialReference,nullptr,nullptr,cachedMaterial,
                shader,transparent,0,sectionOrdinal};
            const auto errorBefore=_Error.size();
            if(state&&state->Ready) {
                draw.Texture=state->Base;
                draw.NormalTexture=state->Normal;
                draw.ORMTexture=state->ORM;
                draw.TransmissionTexture=state->Transmission;
            } else if(!PrepareMaterialTextures(draw)) {
                if(object.Vegetation)completePlants=false;
                if(terrain.empty()||shader){skipped=true;continue;}
                draw={&object,mesh,section,&_DefaultMaterial,&defaultMaterialReference,nullptr,nullptr,
                    nullptr,nullptr,false,0,sectionOrdinal};
            }
            draw.VegetationFade=fade;
            if(transparent) {
                const Vector3d difference=object.WorldModel.Translation()-view.RenderView::Camera.Position;
                draw.DistanceSquared=difference.X*difference.X+difference.Y*difference.Y+difference.Z*difference.Z;
                _VisibleTransparentSlots.push_back(visible.size());
            }else if(state) {
                if(state->Visible.empty())plants.VisibleStates.push_back(state);
                state->Visible.push_back(plants.Color.size());
            }else if(builtin) {
                if(opaqueSlot==invisible)ordinary.push_back(packets?packets->Sequence.size():visible.size());
                else _VisibleOpaqueSlots[opaqueSlot]=visible.size();
            }else hasOpaqueShader=true;
            if(state) {
                if(!state->Ready&&cachedMaterial&&mesh->Data.UVOffset>=0&&
                   ((!material->BaseColorTexture.Guid.empty()&&!draw.Texture)||
                    (!material->NormalTexture.Guid.empty()&&!draw.NormalTexture)||
                    (!cachedMaterial->Surface.ORM.Guid.empty()&&!draw.ORMTexture)||
                    (cachedMaterial->Surface.TransmissionStrength>0&&
                     !cachedMaterial->Surface.Transmission.Guid.empty()&&!draw.TransmissionTexture)))completePlants=false;
                else if(!state->Ready&&_Error.size()==errorBefore) {
                    state->Base=draw.Texture;state->Normal=draw.NormalTexture;
                    state->ORM=draw.ORMTexture;state->Transmission=draw.TransmissionTexture;
                    state->Ready=true;
                }
                state->Source=static_cast<std::uint32_t>(plants.ColorSources.size());
                if(state->Ready&&learn[useSecondary])
                    learn[useSecondary]->Sections.push_back({state,materialReference,cachedMaterial});
                plants.ColorSources.push_back(draw);
                plants.Color.push_back({&object,materialReference,state->Source,
                    static_cast<std::uint32_t>(sectionOrdinal),InstanceSlot(object,fade)});
            } else {
                if(packets) {
                    if(bucket&&_Error.size()==errorBefore&&
                       (material->BaseColorTexture.Guid.empty()||draw.Texture)&&
                       (material->NormalTexture.Guid.empty()||draw.NormalTexture)&&
                       (!cachedMaterial||((cachedMaterial->Surface.ORM.Guid.empty()||draw.ORMTexture)&&
                        (cachedMaterial->Surface.TransmissionStrength<=0||
                         cachedMaterial->Surface.Transmission.Guid.empty()||draw.TransmissionTexture))))
                        bucket->Head=bucket->Tail=packets->Sequence.size();
                    packets->Sequence.push_back({&object,draw.MaterialReference,visible.size(),invisible});
                }
                visible.push_back(draw);
            }
            drawn=true;
        }
        if(learn[0]&&primaryCount&&learn[0]->Sections.size()==primaryCount)learn[0]->Mesh=primary;
        if(learn[1]&&sectionCount>primaryCount&&learn[1]->Sections.size()==sectionCount-primaryCount)
            learn[1]->Mesh=secondary;
        // The layout pass resolves even hidden shadow-only parts. A later
        // color traversal skips the whole cell or range before resolving
        // them. Do not reuse the layout pass's different skip count.
        if(rebuildOpaqueOrder&&object.Vegetation&&shadowsOnly&&
           (object.VegetationRangeCulled||object.Vegetation->Cell->Outside))completePlants=false;
        if(drawn) ++_Statistics.VisibleObjects;
        if(drawn&&object.Vegetation)++plants.Visible;
        if(drawn&&object.Vegetation&&lastVisiblePlant!=object.Vegetation->Cell->First+object.PlantOrdinal) {
            ++_PreparedVisiblePlants;lastVisiblePlant=object.Vegetation->Cell->First+object.PlantOrdinal;
            if(object.Vegetation->Cell->HasLOD)++_PreparedVegetationLOD.VisibleInstances[object.VegetationLOD];
        }
        if(skipped || (!drawn&&!shadowsOnly))skip(object);
    }
    if(splitOrder)GAMESPROUT_FRAME_COUNT(Runtime,"render/vegetation_cached_sections",cachedSections);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/ordinary_visible_sections",packets?packets->Sequence.size():visible.size());
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/prepare_order_and_merge");
    RefreshDrawSortRanks();
    const auto before=[](const PreparedDraw& a,const PreparedDraw& b) {
        if(a.Material->SortingPriority!=b.Material->SortingPriority)
            return a.Material->SortingPriority<b.Material->SortingPriority;
        return OpaqueDrawBefore(a,b);
    };
    if(rebuildOpaqueOrder) {
        // Build from every retained opaque section. Filtering it by
        // visibility preserves state order and the original order of ties.
        _OpaqueDrawOrder.resize(opaqueSections.size());
        std::iota(_OpaqueDrawOrder.begin(),_OpaqueDrawOrder.end(),std::size_t{0});
        std::stable_sort(_OpaqueDrawOrder.begin(),_OpaqueDrawOrder.end(),[&](auto left,auto right) {
            return before(opaqueSections[left],opaqueSections[right]);
        });
        _OpaqueDrawOrderKnown=true;
    }
    const auto source=[&](std::size_t index) -> const PreparedDraw& {
        return plants.ColorSources[plants.Color[index].Source];
    };
    const auto expand=[&](std::size_t index) {
        const auto& instance=plants.Color[index];
        auto draw=source(index);
        draw.Object=instance.Object;
        draw.MaterialReference=instance.Material;
        draw.SectionOrdinal=instance.Section;
        draw.Section=draw.Mesh->Data.Sections[instance.Section];
        draw.VegetationFade=static_cast<std::uint8_t>(instance.Slot>>25);
        return draw;
    };
    const bool grouped=groupPlants&&!hasOpaqueShader;
    if(splitOrder&&!reusePlants) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/vegetation_color_order");
        // A LOD switch can replace one mesh while leaving thousands of other
        // sections untouched. Order only the distinct visible states. Each
        // state's entries already follow the original traversal order.
        auto& states=plants.VisibleStates;
        const auto stateBefore=[&](const auto* a,const auto* b) {
            return before(source(a->Visible.front()),source(b->Visible.front()));
        };
        std::stable_sort(states.begin(),states.end(),stateBefore);
        // Different resources can temporarily have the same sort rank.
        // Only ties need a flattened list to recover exact coplanar order.
        const bool tied=std::adjacent_find(states.begin(),states.end(),[&](auto* a,auto* b) {
            return !stateBefore(a,b);
        })!=states.end();
        if(tied) {
            plants.ColorOrder.resize(plants.Color.size());
            std::iota(plants.ColorOrder.begin(),plants.ColorOrder.end(),std::size_t{0});
            std::stable_sort(plants.ColorOrder.begin(),plants.ColorOrder.end(),[&](auto a,auto b) {
                return before(source(a),source(b));
            });
        }
    }
    // All plant meshes use ordinary built-in materials, and the opaque
    // comparator separates ordinary sections from every plant batch. With
    // spatial selections disabled the resident slots can be packed once.
    if(grouped&&plants.ColorBatches.empty()) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/vegetation_color_pack");
        plants.ColorSlots.reserve(plants.Color.size());
        if(plants.ColorOrder.empty()) {
            for(const auto* state:plants.VisibleStates) {
                plants.ColorBatches.push_back({state->Visible.front(),
                    static_cast<std::uint32_t>(state->Visible.size()),plants.ColorSlots.size()});
                for(const auto index:state->Visible)plants.ColorSlots.push_back(plants.Color[index].Slot);
            }
        } else for(const auto index:plants.ColorOrder) {
            const auto& draw=source(index);
            if(plants.ColorBatches.empty()||!SameInstanceState(source(plants.ColorBatches.back().First),draw))
                plants.ColorBatches.push_back({index,0,plants.ColorSlots.size()});
            ++plants.ColorBatches.back().Count;
            plants.ColorSlots.push_back(plants.Color[index].Slot);
        }
    }
    // The source packets remain stable while the final buffer grows. Emit
    // painted layers directly after their base instead of copying every
    // unrelated draw again whenever the view contains a painted surface.
    const auto ordinaryCount=packets?packets->Sequence.size():visible.size();
    _PreparedDraws.reserve(ordinaryCount+(grouped?plants.ColorBatches.size():plants.Color.size()));
    const auto ordinarySource=[&](std::size_t index)->const PreparedDraw& {
        return visible[packets?packets->Sequence[index].Source:index];
    };
    if(packets) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/ordinary_color_order");
        bool restore=hasOpaqueShader;
        if(!restore) {
            const auto less=[&](auto a,auto b){return before(ordinarySource(a),ordinarySource(b));};
            std::sort(ordinary.begin(),ordinary.end(),less);
            restore=std::adjacent_find(ordinary.begin(),ordinary.end(),[&](auto a,auto b) {
                return !less(a,b);
            })!=ordinary.end();
        }
        if(restore) {
            ordinary.clear();
            _VisibleTransparentSlots.clear();
            for(const auto& entry:packets->Sequence) {
                auto& draw=_PreparedDraws.emplace_back(visible[entry.Source]);
                draw.Object=entry.Object;
                draw.MaterialReference=entry.Reference;
                if(draw.Transparent)_VisibleTransparentSlots.push_back(_PreparedDraws.size()-1);
                else if(!draw.Shader)ordinary.push_back(_PreparedDraws.size()-1);
            }
            _PreparedDraws.swap(visible);
            _PreparedDraws.clear();
            packets=nullptr;
        } else {
            if(ordinaryCount>visible.size())packets->Expected=ordinaryCount;
            GAMESPROUT_FRAME_COUNT(Runtime,"render/ordinary_color_states",ordinary.size());
            GAMESPROUT_FRAME_COUNT(Runtime,"render/reused_ordinary_sections",ordinaryCount-visible.size());
        }
    }
    const auto append=[&](std::size_t index) {
        const auto& base=visible[index];
        _PreparedDraws.push_back(base);
        if(base.Mesh->TerrainChannels)AppendTerrainLayers(base,_PreparedDraws);
    };
    if(hasOpaqueShader) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/merge_shader_barriers");
        // An opaque custom shader is an order barrier among draws of its
        // priority. Keep original traversal order on either side of it.
        if(!plants.Color.empty()) {
            const auto firstPlant=visible.size();
            for(std::size_t index=0;index<plants.Color.size();++index)visible.push_back(expand(index));
            std::inplace_merge(visible.begin(),visible.begin()+firstPlant,visible.end(),[](const auto& a,const auto& b) {
                return a.Object->InstanceIndex<b.Object->InstanceIndex;
            });
        }
        SortPrepared(visible,ordinary);
        for(const auto index:ordinary)append(index);
    }else {
        if(!packets&&!ordinary.empty()) {
            GAMESPROUT_FRAME_SCOPE(Runtime,"render/ordinary_color_order");
            const auto less=[&](auto a,auto b) {
                return before(visible[a],visible[b]);
            };
            // In a mixed scene these two arrays have no resident ordinary
            // order. Reuse them to sort each distinct visible state once.
            // Insert backwards to preserve traversal order even on exact ties.
            const auto groupOrdinary=[&] {
                auto& heads=_OpaqueDrawOrder;
                heads.clear();
                const auto capacity=std::bit_ceil(2*ordinary.size());
                _VisibleOpaqueSlots.resize(visible.size()+capacity);
                auto* next=_VisibleOpaqueSlots.data();
                auto* buckets=next+visible.size();
                std::fill_n(buckets,capacity,invisible);
                bool reusable=canPack;
                for(auto it=ordinary.rbegin();it!=ordinary.rend();++it) {
                    const auto index=*it;
                    const auto& draw=visible[index];
                    const auto* obj=draw.Object;
                    // Hash only fields used by the comparator. Equality is
                    // always decided by that comparator, never by the hash.
                    auto key=draw.CachedMaterial?draw.CachedMaterial->Root()->SortRank:0;
                    key=(key*131+draw.Mesh->SortRank)*131+draw.Section.FirstIndex;
                    key=(key*131+draw.Section.IndexCount)*131+obj->Layer*4+obj->Negative*2+obj->Skinned;
                    auto slot=static_cast<std::size_t>((key*0x9e3779b97f4a7c15ull)>>32)&(capacity-1);
                    for(unsigned probe=0;;++probe) {
                        auto& group=buckets[slot];
                        if(group==invisible) {
                            group=heads.size();
                            heads.push_back(index);
                            next[index]=invisible;
                            break;
                        }
                        auto& head=heads[group];
                        if(!less(index,head)&&!less(head,index)) {
                            // A tie need not be an instance run (e.g. two
                            // preview meshes with the same sort rank).
                            if(reusable) {
                                const auto& first=visible[head];
                                reusable=draw.Material->EnableGPUInstancing&&!draw.Mesh->TerrainChannels&&
                                    draw.Mesh->Data.TerrainMaterials.empty()&&!obj->MeshPreview&&!first.Object->MeshPreview&&
                                    draw.Mesh==first.Mesh&&draw.Material==first.Material&&draw.SectionOrdinal==first.SectionOrdinal;
                            }
                            next[index]=head;
                            head=index;
                            break;
                        }
                        // Avoid a quadratic probe chain for adversarial ranks.
                        // The original visible list is still intact here.
                        if(probe>=15)return false;
                        slot=(slot+1)&(capacity-1);
                    }
                }
                GAMESPROUT_FRAME_COUNT(Runtime,"render/ordinary_color_states",heads.size());
                if(reusable&&heads.size()<ordinary.size()) {
                    if(!_OrdinaryPackets)_OrdinaryPackets=std::make_unique<OrdinaryPackets>();
                    _OrdinaryPackets->Expected=ordinary.size();
                }
                std::sort(heads.begin(),heads.end(),less);
                ordinary.clear();
                for(auto head:heads)
                    for(auto i=head;i!=invisible;i=next[i])ordinary.push_back(i);
                return true;
            };
            if(!groupOrdinary())std::stable_sort(ordinary.begin(),ordinary.end(),less);
        }
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/merge_color_sections");
        // OpaqueDrawBefore breaks ties between ordinary and vegetation
        // draws. Stable order within each sequence is therefore sufficient.
        auto next=ordinary.begin();
        const auto appendOrdinary=[&](std::size_t index) {
            if(!packets){append(index);return;}
            const auto& head=packets->Sequence[index];
            append(head.Source);
            for(auto j=head.Next;j!=invisible;j=packets->Sequence[j].Next) {
                const auto& entry=packets->Sequence[j];
                auto& draw=_PreparedDraws.emplace_back(visible[entry.Source]);
                draw.Object=entry.Object;
                draw.MaterialReference=entry.Reference;
            }
        };
        if(grouped) {
            GAMESPROUT_FRAME_COUNT(Runtime,"render/vegetation_color_batches",plants.ColorBatches.size());
            std::uint32_t ordinal=0;
            for(const auto& batch:plants.ColorBatches) {
                const auto plant=expand(batch.First);
                while(next!=ordinary.end()&&before(ordinarySource(*next),plant))appendOrdinary(*next++);
                _PreparedDraws.push_back(plant);
                _PreparedDraws.back().VegetationBatch=++ordinal;
            }
        } else if(splitOrder) {
            const auto appendPlant=[&](std::size_t index) {
                const auto plant=expand(index);
                while(next!=ordinary.end()&&before(visible[*next],plant))append(*next++);
                _PreparedDraws.push_back(plant);
            };
            if(plants.ColorOrder.empty()) {
                for(const auto* state:plants.VisibleStates)
                    for(const auto index:state->Visible)appendPlant(index);
            } else for(const auto index:plants.ColorOrder)appendPlant(index);
        } else {
            for(const auto slot:_OpaqueDrawOrder) {
                const auto index=_VisibleOpaqueSlots[slot];
                if(index!=invisible)append(index);
            }
        }
        for(;next!=ordinary.end();++next)appendOrdinary(*next);
        std::stable_sort(_VisibleTransparentSlots.begin(),_VisibleTransparentSlots.end(),[&](auto left,auto right) {
            return PriorityAndDepthBefore(visible[left],visible[right]);
        });
        for(const auto slot:_VisibleTransparentSlots)append(slot);
    }
    _PreparedViewProjection=viewProjection;_PreparedCamera=view.Camera;
    _PreparedVegetationCamera=view.RenderView::Camera.Position;
    _PreparedVisible=_Statistics.VisibleObjects-visibleBefore;_PreparedSkipped=_Statistics.SkippedObjects-skippedBefore;
    _Statistics.VisibleVegetationInstances+=_PreparedVisiblePlants;
    _VegetationLODStats=_PreparedVegetationLOD;
    _PreparedDiagnostic=_Error.substr(diagnosticBefore);
    if(!_PreparedDiagnostic.empty()&&_PreparedDiagnostic.front()=='\n')_PreparedDiagnostic.erase(0,1);
    if(!reusePlants) {
        plants.Plants=_PreparedVisiblePlants;
        plants.LOD=_PreparedVegetationLOD;
        plants.PrefetchEnabled=_TexturePrefetchEnabled;
        plants.PrefetchRevision=_SeenTexturePrefetchRevision;
        plants.ColorKnown=completePlants&&_PreparedDiagnostic.empty();
    }
    // Retry a transient device failure even when the camera is stationary.
    _PreparedKnown=!missingShaderDefaults;
}
}
