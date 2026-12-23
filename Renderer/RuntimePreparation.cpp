#include "RuntimeRenderer.h"
#include "GRuntime.h"
#include "Components/MeshComponent.h"
#include "Components/SkinnedMeshRendererComponent.h"
#include "Scene.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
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
        if(!mesh||!source||!skin.SnapshotMesh||source->_SkinPose.empty()||!mesh->HasCompleteSkinBindings()||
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
    if(!object.Geometry)object.Geometry=Mesh(object.Mesh);
    auto* mesh=object.Geometry;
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
    const auto palette=mesh&&node?SkinMatrices(*node,*mesh,_SkinScratch,&overrideSkin,snapshotSkin):std::nullopt;
    auto* component=snapshotSkin?skin.SnapshotMesh:
        (node?dynamic_cast<MeshComponent*>(node->GetComponent<IMeshComponent>()):nullptr);
    if(!snapshotSkin&&matchingStructure&&overrideSkin&&component) {
        // Only a validated built-in override takes this path. Custom and
        // animator-provided palettes keep their existing component lookups.
        skin.SnapshotSkin=overrideSkin;
        skin.SnapshotMesh=component;
    }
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
    const auto previousBoneCount=object.SkinMatrices.size();
    const bool usePrepared=prepared&&!prepared->NeedsExactFallback;
    bool ready=palette.has_value();
    if(ready) {
        if(!IsSameSkinPose(object,skin,*palette,overrideSkin)) {
            if(HasCachedSkinBounds(*mesh,overrideSkin)) {
                skin.LocalBounds=overrideSkin->_SkinPoseBounds;
            } else {
                if(usePrepared)skin.LocalBounds=prepared->Local;
                else ready=SkinPoseBounds(*mesh,*palette,skin.LocalBounds);
                if(ready&&overrideSkin) {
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
    if(previousBoneCount!=object.SkinMatrices.size())_SkinPaletteLayoutDirty=true;
    if(!ready)return;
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
    if(!material->Data.Shader.Guid.empty())return terrain.size()>1?&_DefaultMaterial:nullptr;
    return &material->Data;
}

bool Renderer::PrepareMaterialTextures(PreparedDraw& draw) {
    const auto& material=*draw.Material;
    const bool hasUV=draw.Mesh->Data.UVOffset>=0;
    if(!draw.Shader && hasUV && !material.BaseColorTexture.Guid.empty()) {
        bool pending=false;
        draw.Texture=MaterialTexture(*draw.CachedMaterial,false,pending);
        // A white placeholder would temporarily fill holes in masked foliage.
        if(!draw.Texture&&(!pending||material.AlphaClip||material.Billboard))return false;
    }
    if(material.ShadingModel!=MaterialShadingModel::Lit)return true;
    if(!material.NormalTexture.Guid.empty()) {
        if(!hasUV){Diagnostic("Lit normal map requires mesh UV coordinates");return false;}
        bool pending=false;
        draw.NormalTexture=MaterialTexture(*draw.CachedMaterial,true,pending);
        if(!draw.NormalTexture&&!pending)return false;
        if(draw.NormalTexture&&draw.NormalTexture->SRGB){Diagnostic("Lit normal map must be imported in Linear color space");return false;}
    }
    if(!draw.CachedMaterial)return true;
    const auto linearMap=[&](const ResourceReference& reference,const char* label) -> TextureGPU* {
        if(reference.Guid.empty())return nullptr;
        if(!hasUV){Diagnostic(std::string(label)+" requires mesh UV coordinates");return nullptr;}
        bool pending=false;
        auto* map=Texture(reference,&pending);
        if(map&&map->SRGB){Diagnostic(std::string(label)+" must be imported in Linear color space");return nullptr;}
        return map;
    };
    const auto& surface=draw.CachedMaterial->Surface;
    draw.ORMTexture=linearMap(surface.ORM,"Lit ORM map");
    if(surface.TransmissionStrength>0)
        draw.TransmissionTexture=linearMap(surface.Transmission,"Lit transmission map");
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
    if(_PreparedKnown&&(_VegetationCells.empty()||_PreparedVegetationCamera==view.RenderView::Camera.Position)&&
       !std::memcmp(_PreparedViewProjection.Data,viewProjection.Data,sizeof(viewProjection.Data))&&
       !std::memcmp(_PreparedCamera.View.Data,view.Camera.View.Data,sizeof(view.Camera.View.Data))&&
       current.Projection==previous.Projection&&current.VerticalFovRadians==previous.VerticalFovRadians&&
       current.OrthographicHeight==previous.OrthographicHeight&&current.NearPlane==previous.NearPlane&&
       current.FarPlane==previous.FarPlane&&current.CullingMask==previous.CullingMask&&
       position.X==_PreparedCamera.Position.X&&position.Y==_PreparedCamera.Position.Y&&position.Z==_PreparedCamera.Position.Z) {
        _Statistics.VisibleObjects+=_PreparedVisible;_Statistics.SkippedObjects+=_PreparedSkipped;
        _Statistics.VisibleVegetationInstances+=_PreparedVisiblePlants;
        _VegetationLODStats=_PreparedVegetationLOD;
        Diagnostic(_PreparedDiagnostic);return;
    }
    // DrawObject/material addresses are stable until Extract or SyncRevision
    // invalidates this list. Camera movement rebuilds visibility and transparent sorting.
    _PreparedKnown=false;_PreparedDraws.clear();_ColorInstanceBatchesKnown=false;
    const auto visibleBefore=_Statistics.VisibleObjects,skippedBefore=_Statistics.SkippedObjects;
    const auto diagnosticBefore=_Error.size();
    auto& objects=_SceneObjects;
    static const ResourceReference defaultMaterialReference;
    auto& visible=_VisibleDrawScratch;
    visible.clear();
    _VisibleTransparentSlots.clear();
    constexpr auto invisible=std::numeric_limits<std::size_t>::max();
    PrepareVegetationCells(frustum,view.RenderView::Camera.Position);
    const bool rebuildOpaqueOrder=!_OpaqueDrawOrderKnown;
    std::size_t lastVisiblePlant=invisible;
    _PreparedVisiblePlants=0;
    _PreparedVegetationLOD={};
    // In mixed scenes the resident order covers vegetation only. Mesh,
    // material and activation changes on ordinary objects must not sort all
    // authored plants (including every off-camera LOD) again.
    const bool splitOrder=!_VegetationCells.empty();
    std::vector<std::size_t> ordinary;
    std::vector<PreparedDraw> opaqueSections;
    _VisibleOpaqueSlots.clear();
    if(!rebuildOpaqueOrder)_VisibleOpaqueSlots.resize(_OpaqueDrawOrder.size(),invisible);
    std::size_t nextOpaqueSlot=0;
    bool hasOpaqueShader=false,hasTerrainLayers=false;
    for(std::size_t i=0;i<objects.size();++i) {
        auto& object=objects[i];
        if(object.Vegetation&&!rebuildOpaqueOrder) {
            const auto& cell=*object.Vegetation->Cell;
            if(cell.Outside) {
                nextOpaqueSlot+=cell.OpaqueSlots;
                _Statistics.SkippedObjects+=static_cast<std::uint32_t>(cell.LocalTransforms.size());
                i+=cell.LocalTransforms.size()-1;
                continue;
            }
            if(object.VegetationRangeCulled) {
                nextOpaqueSlot+=object.OpaqueSlots;
                ++_Statistics.SkippedObjects;
                continue;
            }
        }
        if(rebuildOpaqueOrder)object.OpaqueSlots=0;
        if(object.Inactive||(object.Skinned&&!object.SkinPoseReady)) {++_Statistics.SkippedObjects;continue;}
        if(!object.Geometry&&!object.Vegetation)object.Geometry=Mesh(object.Mesh);
        auto* mesh=object.Geometry;
        // 更新已加载资源的派生 bounds；不修改节点属性、主相机、Undo 或源场景快照。
        if(!object.Vegetation&&!object.Skinned&&!object.MeshPreview&&!object.BoundsInitialized)if(auto* node=_Runtime.QueryGameObject(object.ObjectID)) {
            if(auto* component=dynamic_cast<MeshComponent*>(node->GetComponent<IMeshComponent>());
               component && component->_Mesh==object.Mesh) {
                component->_Bounds=mesh?mesh->Data.LocalBounds:Bounds{};
                object.BoundsInitialized=true;
            }
        }
        if(!mesh) {++_Statistics.SkippedObjects;continue;}
        bool outside=object.Skinned&&object.SkinOutsideFrustum;
        if(!object.Skinned&&mesh->CullBoundsKnown) {
            if(!object.CullBoxKnown) {
                object.CullBox=RenderFrustum::Box(mesh->CullMinimum,mesh->CullMaximum,
                    _Space.RelativeModel(object.WorldModel),object.WindPadding);
                object.CullBoxKnown=true;
            }
            outside=!frustum.Intersects(object.CullBox);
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
                if(!reference.Guid.empty() || reference.LocalID) {
                    auto*& cached=object.CachedMaterials()[section.MaterialSlot];
                    if(!cached)cached=MaterialData(reference);
                    if(!cached&&terrain.empty()){skipped=true;continue;}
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
            if(shadowsOnly)continue;
            // The main viewport owns the planar pass and accepts only explicit
            // receivers. Exclude them from its mirrored view.
            if(_PlanarShadowSource&&material->PlanarReflection)continue;
            const bool builtin=material->Shader.Guid.empty();
            auto opaqueSlot=invisible;
            if(builtin&&(!splitOrder||object.Vegetation)) {
                opaqueSlot=nextOpaqueSlot++;
                if(rebuildOpaqueOrder) {
                    if(object.Vegetation) {
                        ++object.Vegetation->Cell->OpaqueSlots;
                        ++object.OpaqueSlots;
                    }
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
                constexpr float prefetchDistanceSquared=80.0f*80.0f;
                const Vector3d difference=object.WorldModel.Translation()-view.RenderView::Camera.Position;
                if(difference.X*difference.X+difference.Y*difference.Y+difference.Z*difference.Z<=prefetchDistanceSquared)
                    PredictMaterialTextures(*cachedMaterial);
            }
            if(outside&&builtin){skipped=true;continue;}
            ShaderGPU* shader=nullptr;bool transparent=false;
            if(!builtin) {
                if(object.Skinned){Diagnostic("User Shader currently supports static meshes; skinned Shader variants are not implemented");skipped=true;continue;}
                shader=Shader(material->Shader);
                if(!shader||!PrepareShaderMaterial(*cachedMaterial,*shader)||
                    !EnsureShaderVertices(*mesh,object.Mesh,object.MeshPreview)){skipped=true;continue;}
                transparent=shader->Data.Passes[0].Blend!=ShaderBlendMode::Opaque;
            }
            PreparedDraw draw{&object,mesh,section,material,materialReference,nullptr,nullptr,cachedMaterial,
                shader,transparent,0,sectionOrdinal};
            if(!PrepareMaterialTextures(draw)) {
                if(terrain.empty()||shader){skipped=true;continue;}
                draw={&object,mesh,section,&_DefaultMaterial,&defaultMaterialReference,nullptr,nullptr,
                    nullptr,nullptr,false,0,sectionOrdinal};
            }
            draw.VegetationFade=fade;
            if(transparent) {
                const Vector3d difference=object.WorldModel.Translation()-view.RenderView::Camera.Position;
                draw.DistanceSquared=difference.X*difference.X+difference.Y*difference.Y+difference.Z*difference.Z;
                _VisibleTransparentSlots.push_back(visible.size());
            }else if(builtin) {
                if(opaqueSlot==invisible)ordinary.push_back(visible.size());
                else _VisibleOpaqueSlots[opaqueSlot]=visible.size();
            }else hasOpaqueShader=true;
            visible.push_back(draw);
            hasTerrainLayers|=mesh->TerrainChannels!=0;
            drawn=true;
        }
        if(drawn) ++_Statistics.VisibleObjects;
        if(drawn&&object.Vegetation&&lastVisiblePlant!=object.PlantIndex) {
            ++_PreparedVisiblePlants;lastVisiblePlant=object.PlantIndex;
            if(object.Vegetation->Cell->HasLOD)++_PreparedVegetationLOD.VisibleInstances[object.VegetationLOD];
        }
        if(skipped || (!drawn&&!shadowsOnly)) ++_Statistics.SkippedObjects;
    }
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
    if(hasOpaqueShader) {
        // An opaque custom shader is an order barrier among draws of its
        // priority. Keep original traversal order on either side of it.
        SortPrepared(visible);
        _PreparedDraws.swap(visible);
    }else {
        _PreparedDraws.reserve(visible.size());
        std::stable_sort(ordinary.begin(),ordinary.end(),[&](auto a,auto b) {
            return before(visible[a],visible[b]);
        });
        // OpaqueDrawBefore breaks ties between ordinary and vegetation
        // draws. Stable order within each sequence is therefore sufficient.
        auto next=ordinary.begin();
        for(const auto slot:_OpaqueDrawOrder) {
            const auto index=_VisibleOpaqueSlots[slot];
            if(index==invisible)continue;
            while(next!=ordinary.end()&&before(visible[*next],visible[index]))
                _PreparedDraws.push_back(visible[*next++]);
            _PreparedDraws.push_back(visible[index]);
        }
        for(;next!=ordinary.end();++next)_PreparedDraws.push_back(visible[*next]);
        std::stable_sort(_VisibleTransparentSlots.begin(),_VisibleTransparentSlots.end(),[&](auto left,auto right) {
            return PriorityAndDepthBefore(visible[left],visible[right]);
        });
        for(const auto slot:_VisibleTransparentSlots)_PreparedDraws.push_back(visible[slot]);
    }
    if(hasTerrainLayers) {
        // Sort each section once by its base. Targets must follow that surface
        // before the next object, irrespective of their own sorting priority.
        visible.clear();
        for(const auto& base:_PreparedDraws) {
            visible.push_back(base);
            if(base.Mesh->TerrainChannels)AppendTerrainLayers(base,visible);
        }
        _PreparedDraws.swap(visible);
    }
    _PreparedViewProjection=viewProjection;_PreparedCamera=view.Camera;
    _PreparedVegetationCamera=view.RenderView::Camera.Position;
    _PreparedVisible=_Statistics.VisibleObjects-visibleBefore;_PreparedSkipped=_Statistics.SkippedObjects-skippedBefore;
    _Statistics.VisibleVegetationInstances+=_PreparedVisiblePlants;
    _VegetationLODStats=_PreparedVegetationLOD;
    _PreparedDiagnostic=_Error.substr(diagnosticBefore);
    if(!_PreparedDiagnostic.empty()&&_PreparedDiagnostic.front()=='\n')_PreparedDiagnostic.erase(0,1);
    _PreparedKnown=true;
}
}
