#include "RuntimeRenderer.h"
#include "Components/MeshComponent.h"
#include "Components/MeshRendererComponent.h"
#include "Components/ScriptComponent.h"
#include "Components/SkinnedMeshRendererComponent.h"
#include "Components/TransformComponent.h"
#include "GameObject.h"
#include "GRuntime.h"
#include "RuntimeRenderResourceCache.h"
#include "RuntimeRetainedMesh.h"
#include "Scene.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace GRuntime {
namespace {
constexpr auto InvalidTransformIndex=std::numeric_limits<std::size_t>::max();
constexpr auto UnboundTransformIndex=InvalidTransformIndex-1;

struct NativeDraw {
    MeshComponent* Mesh=nullptr;
    MeshRendererComponent* Renderer=nullptr;
    SkinnedMeshRendererComponent* Skin=nullptr;
    ITerrainVegetationComponent* Vegetation=nullptr;

    bool Read(const GameObjectState& node,std::optional<bool>& scriptBindings) {
        if(!node.BuiltinTransform)return false;
        // The intrinsic Transform occupies slot zero throughout its lifetime.
        for(std::size_t i=1;i<node.Components.size();++i) {
            const auto& entry=node.Components[i];
            if(entry.PendingRemove)return false;
            if(!entry.BuiltinType) {
                if(typeid(*entry.Pointer)!=typeid(ScriptComponent))return false;
                // GetComponent consults the script registry on every native
                // miss. Its catalog cannot change during this traversal.
                if(!scriptBindings)scriptBindings=node.Owner.FindScriptType(typeid(IMeshRendererComponent))||
                    node.Owner.FindScriptType(typeid(ITerrainVegetationComponent))||
                    node.Owner.FindScriptType(typeid(IMeshComponent))||
                    node.Owner.FindScriptType(typeid(ISkinnedMeshRendererComponent));
                if(*scriptBindings)return false;
                continue;
            }
            const auto& type=*entry.BuiltinType;
            if(type==typeid(IMeshComponent))Mesh=static_cast<MeshComponent*>(entry.Pointer);
            else if(type==typeid(IMeshRendererComponent))Renderer=static_cast<MeshRendererComponent*>(entry.Pointer);
            else if(type==typeid(ISkinnedMeshRendererComponent))Skin=static_cast<SkinnedMeshRendererComponent*>(entry.Pointer);
            else if(type==typeid(ITerrainVegetationComponent))Vegetation=static_cast<ITerrainVegetationComponent*>(entry.Pointer);
            else if(type==typeid(IScriptComponent))return false;
        }
        return true;
    }
};

template<class MeshCache>
void BindResidentSkin(auto& draw,MeshCache& meshes) {
    // A resident mesh can participate in the first bounds batch. Leave
    // misses and failed loads to Mesh() to preserve diagnostics and ordering.
    if(!draw.Skinned||draw.Inactive||draw.Mesh.Guid.empty()||!draw.Mesh.LocalID||meshes.empty())return;
    const auto found=meshes.find(typename MeshCache::key_type(draw.Mesh));
    if(found!=meshes.end()&&found->second.Buffer)draw.Geometry=&found->second;
}

void DescribeMesh(auto& data,IGameObject& object,const IMeshRendererComponent& renderer,bool inactive,const NativeDraw* native) {
    data.ObjectID=object.GetInstanceID();data.Layer=object.GetLayer();data.Name=object.GetName();
    data.Inactive=inactive;
    data.ShadowMode=renderer.GetShadowCastingMode();
    data.ReceiveShadows=renderer.GetReceiveShadows();
    data.Skinned=native?native->Skin!=nullptr:object.GetComponent<ISkinnedMeshRendererComponent>()!=nullptr;
    data.StaticShadowCaster=!data.Skinned&&
        (object.GetStaticFlags()&StaticFlags::ShadowCasterStatic)!=StaticFlags::None;
}

// Every insertion consumes a fresh serial. Erasure increases the difference
// even when a replacement takes the same address and the count is unchanged.
std::uint64_t ComponentRetirements(const GameObjectState& node) {
    return node.NextComponentSerial-node.Components.size();
}

// Never consult a previous component pointer when recovering a binding.
void BindNativeSkin(const GameObjectState& node,auto& binding,const NativeDraw* native=nullptr) {
    binding.SnapshotOwner=&node;
    binding.ComponentRetirements=ComponentRetirements(node);
    binding.OverrideRevision=0;
    binding.SnapshotSkin=native?native->Skin:nullptr;
    binding.SnapshotMesh=native?native->Mesh:nullptr;
    if(native)return;
    for(const auto& entry:node.Components) {
        if(!entry.BuiltinType||entry.PendingRemove)continue;
        if(*entry.BuiltinType==typeid(IMeshComponent))
            binding.SnapshotMesh=static_cast<MeshComponent*>(entry.Pointer);
        else if(*entry.BuiltinType==typeid(ISkinnedMeshRendererComponent))
            binding.SnapshotSkin=static_cast<SkinnedMeshRendererComponent*>(entry.Pointer);
    }
    if(!binding.SnapshotMesh)binding.SnapshotSkin=nullptr;
}

// Compare the inputs consumed by AppendVegetation. Stable dense ranges may
// keep their draw addresses, cull data and instance slots across a rebuild
// of unrelated nodes. A skipped transform must replay its diagnostic.
bool MatchesPlantRange(const auto& cell,const auto& objects,std::size_t first,
        const TerrainVegetationData& data,const GameObjectState& node,const Mat4d& world,
        std::uint64_t cellRevision,std::uint64_t prototypeRevision) {
    if(cell.First!=first||cell.SkippedTransforms||!cell.ResourcesReady||cell.LocalTransforms.empty()||
       first>objects.size()||cell.LocalTransforms.size()>objects.size()-first||
       cell.Parts.empty()||cell.Parts.size()!=data.Parts.size()||cell.PlantOrigins.size()!=data.Instances.size()||
       cell.LocalTransforms.size()%cell.Parts.size()||cell.LocalTransforms.size()/cell.Parts.size()!=data.Instances.size()||
       std::memcmp(world.Data,cell.World.Data,sizeof(world.Data)))return false;
    const auto& head=objects[first];
    if(head.ObjectID!=node.ID||head.Layer!=node.Layer||
       head.StaticShadowCaster!=((node.Static&StaticFlags::ShadowCasterStatic)!=StaticFlags::None))return false;
    for(const auto& part:cell.Parts)if(!part.Geometry)return false;
    if(!data.Cell.Guid.empty())
        return cell.CellKey==data.Cell&&cell.PrototypeKey==data.Prototype&&
               cell.CellRevision==cellRevision&&cell.PrototypeRevision==prototypeRevision;
    // Inline groups have no provider revision. Compare the complete rendered
    // placement, including the independent origin used for wind and LOD.
    if(!cell.CellKey.Guid.empty())return false;
    for(std::size_t i=0;i<data.Parts.size();++i) {
        const auto& part=cell.Parts[i];
        const auto& source=data.Parts[i];
        const auto& draw=objects[first+i];
        if(part.Mesh!=source.Mesh||part.Materials!=source.Materials||
           part.MinDistance!=source.MinDistance||part.MaxDistance!=source.MaxDistance||
           draw.ShadowMode!=source.Casting||draw.ReceiveShadows!=source.ReceiveShadows||
           std::memcmp(part.LocalTransform.Data,source.LocalTransform.Data,sizeof(source.LocalTransform.Data)))return false;
    }
    std::size_t index=0;
    for(std::size_t i=0;i<data.Instances.size();++i) {
        const auto& instance=data.Instances[i].LocalTransform;
        const auto& origin=cell.PlantOrigins[i];
        if(origin.X!=instance(0,3)||origin.Y!=instance(1,3)||origin.Z!=instance(2,3))return false;
        for(const auto& part:data.Parts) {
            const auto local=instance*part.LocalTransform;
            if(std::memcmp(local.Data,cell.LocalTransforms[index++].Data,sizeof(local.Data)))return false;
        }
    }
    return true;
}

Mat4 DrawMatrix(const Mat4d& model) {
#if defined(__SSE2__) || defined(_M_X64)
    // Validate both halves before narrowing each column. Preserve the same
    // range error as the scalar conversion for overflow, infinity and NaN.
    const auto sign=_mm_set1_pd(-0.0);
    const auto limit=_mm_set1_pd(std::numeric_limits<float>::max());
    Mat4 result;
    for(unsigned i=0;i<16;i+=4) {
        const auto a=_mm_loadu_pd(model.Data+i),b=_mm_loadu_pd(model.Data+i+2);
        const auto valid=_mm_and_pd(_mm_cmple_pd(_mm_andnot_pd(sign,a),limit),
                                    _mm_cmple_pd(_mm_andnot_pd(sign,b),limit));
        if(_mm_movemask_pd(valid)!=3)return RenderSpace::GpuMatrix(model);
        _mm_storeu_ps(result.Data+i,_mm_movelh_ps(_mm_cvtpd_ps(a),_mm_cvtpd_ps(b)));
    }
    return result;
#else
    return RenderSpace::GpuMatrix(model);
#endif
}

// Compare two live nodes of one scene in the same pre-order as cold extraction.
// Sibling hints are advisory: deleting another child may have shifted the index.
bool Before(const GameObjectState* left,const GameObjectState* right) {
    const auto depth=[](const GameObjectState* node) {
        std::size_t n=0;
        for(;node->Parent;node=node->Parent)++n;
        return n;
    };
    const auto index=[](const GameObjectState* node) {
        const auto& siblings=node->Parent->Children;
        const std::size_t hint=node->SiblingHint;
        if(hint<siblings.size()&&siblings[hint]==node)return hint;
        return static_cast<std::size_t>(std::find(siblings.begin(),siblings.end(),node)-siblings.begin());
    };
    auto a=depth(left),b=depth(right);
    const bool ancestor=a<b;
    while(a>b){left=left->Parent;--a;}
    while(b>a){right=right->Parent;--b;}
    if(left==right)return ancestor;
    while(left->Parent!=right->Parent){left=left->Parent;right=right->Parent;}
    return index(left)<index(right);
}
}

void Renderer::RebaseDraw(DrawObject& draw) {
    // Rebasing changes only the translation. Always narrow from the
    // original double precision point to avoid drift across tile edges.
    const auto point=_Space.Point(draw.WorldModel.Translation());
    draw.Model(0,3)=point.X;draw.Model(1,3)=point.Y;draw.Model(2,3)=point.Z;
    draw.CullBoxKnown=false;
    draw.ReflectionProbeGeneration=0;
}

void Renderer::SetRenderSpace(RenderSpace next) {
    if(_Space.Origin==next.Origin)return;
    _Space=next;
    _PreparedKnown=false;
    _ShadowValid=false;
    _SpotShadowValid=false;
    _LightSnapshotKnown=false;
    for(auto& draw:_SceneObjects) {
        // Range-culled parts have no color or shadow consumers. Rebase
        // them lazily on re-entry, including after multiple tile crossings.
        if(!draw.Inactive&&!draw.VegetationRangeCulled)RebaseDraw(draw);
    }
    for(auto& [id,cell]:_VegetationCells)
        if(cell.HasBounds)cell.WorldBox={cell.Minimum,cell.Maximum,_Space.RelativeModel(cell.World),cell.WindPadding};
}

void Renderer::SetDrawTransform(DrawObject& object,const RenderObjectTransform& transform) {
    if(!object.Inactive)object.Model=DrawMatrix(_Space.RelativeModel(transform.Model));
    object.WorldModel=transform.Model;
    object.Normal=transform.Normal;
    object.Negative=transform.Negative;
    object.ReflectionProbeGeneration=0;
    object.CullBoxKnown=false;
}

bool Renderer::UpdateDrawTransform(DrawObject& draw,const Mat4d& model,const RenderFrustum::Frustum& frustum) {
    if(!std::memcmp(draw.WorldModel.Data,model.Data,sizeof(model.Data)))return true;
    return UpdateDrawTransform(draw,RenderObjectTransform::FromModel(model,draw.WorldModel,draw.Normal,draw.Negative),frustum);
}

bool Renderer::UpdateDrawTransform(DrawObject& draw,const RenderObjectTransform& transform,const RenderFrustum::Frustum& frustum) {
    if(!transform.Valid)return false;
    if(!std::memcmp(draw.WorldModel.Data,transform.Model.Data,sizeof(transform.Model.Data)))return true;
    const bool hadCullBox=_PreparedKnown&&!draw.Skinned&&draw.CullBoxKnown;
    const bool wasInFrustum=hadCullBox&&frustum.Intersects(draw.CullBox);
    const bool wasNegative=draw.Negative;
    SetDrawTransform(draw,transform);
    if(draw.Negative!=wasNegative&&(draw.Vegetation||_VegetationCells.empty()))_OpaqueDrawOrderKnown=false;
    if(!_InstanceTransformsDirty)_ChangedInstanceTransforms.push_back(draw.InstanceIndex);
    if(hadCullBox) {
        draw.CullBox=RenderFrustum::Box(draw.Minimum(*draw.Geometry),draw.Maximum(*draw.Geometry),
            _Space.RelativeModel(draw.WorldModel),draw.WindPadding);
        draw.CullBoxKnown=true;
    }
    // Prepared draws borrow this object. Its packets survive a movement that
    // keeps winding, frustum membership and the built-in material path.
    if(_PreparedKnown) {
        if(draw.Negative!=wasNegative||(hadCullBox&&frustum.Intersects(draw.CullBox)!=wasInFrustum)||
           (draw.TerrainBase&&!draw.TerrainBase->Data.Shader.Guid.empty())) {
            _PreparedKnown=false;
        } else {
            for(const auto* material:draw.CachedMaterials())
                if(material&&!material->Data.Shader.Guid.empty()) {
                    _PreparedKnown=false;
                    break;
                }
        }
    }
    return true;
}

bool Renderer::UpdateDrawMesh(DrawObject& draw,const IGameObject& node) {
    const auto* mesh=node.GetComponent<IMeshComponent>();
    if(!mesh)return false;
    auto reference=mesh->GetMesh();
    if(draw.Mesh==reference)return true;
    draw.Mesh=std::move(reference);
    draw.Geometry=nullptr;
    draw.MorphResolved=false;draw.Shape.reset();
    draw.MeshPreview=nullptr;
    draw.BoundsInitialized=false;
    draw.CullBoxKnown=false;
    draw.SkinPoseReady=false;
    draw.SkinOutsideFrustum=false;
    draw.SkinMatrices.clear();
    BindResidentSkin(draw,_Meshes);
    draw.ReflectionProbeGeneration=0;
    _PreparedKnown=false;
    if(_VegetationCells.empty())_OpaqueDrawOrderKnown=false;
    return true;
}

bool Renderer::UpdateDrawRenderer(DrawObject& draw,const IGameObject& node) {
    const auto* renderer=dynamic_cast<const MeshRendererComponent*>(node.GetComponent<IMeshRendererComponent>());
    if(!renderer)return false;
    const auto& bindings=renderer->GetMaterialBindings();
    const bool inactive=!node.IsActiveInHierarchy();
    const bool changed=CaptureAppearance(draw,*renderer);
    const bool sameBindings=!changed&&draw.Materials==bindings;
    if(changed) {
        _ShadowValid=false;_SpotShadowValid=false;
        _StaticShadowCandidates.clear();_StaticShadowCasters.clear();
    }
    if(draw.Inactive==inactive&&sameBindings)return true;
    if(draw.Inactive&&!inactive) {
        // Re-enter using the final world transform, even if the object moved
        // while hidden or the camera crossed several render-origin tiles.
        const auto* component=node.GetTransform();
        if(!component)return false;
        const auto transform=RenderObjectTransform::FromModel(component->GetPresentationWorldMatrix());
        if(!transform.Valid)return false;
        draw.Inactive=false;
        SetDrawTransform(draw,transform);
        // An initially dormant skin never ran the resource lookup pass.
        if(!draw.Geometry)BindResidentSkin(draw,_Meshes);
        if(!_InstanceTransformsDirty)_ChangedInstanceTransforms.push_back(draw.InstanceIndex);
    } else draw.Inactive=inactive;
    // Prepared packets borrow individual entries from the binding vector.
    // The geometry, transforms and skin palette remain resident.
    _PreparedKnown=false;
    if(_VegetationCells.empty())_OpaqueDrawOrderKnown=false;
    if(!sameBindings) {
        if(draw.Look&&draw.Materials!=bindings)draw.Look->Materials.clear();
        draw.Materials=bindings;
        draw.MaterialCache.assign(bindings.size(),nullptr);
    }
    return true;
}

bool Renderer::UpdateSceneObjects(const Scene& scene,const std::vector<RenderObjectChange>& changes,std::vector<DrawObject>& objects) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/extract_update_journal");
    GAMESPROUT_FRAME_COUNT(Runtime, "render/scene_change_entries", changes.size());
    std::vector<SceneTransformBranch*> pending;
    const auto revision=scene.GetRenderRevision();
    const RenderFrustum::Frustum preparedFrustum(_PreparedViewProjection);
    const bool shareTransforms=_ResourceCache.Leases>1||_Runtime._RenderResourceCaches.size()>1;
    auto* draws=objects.data();
    // Resolve membership before walking any moved ancestors. A later
    // deactivation can leave a child outside the GPU coordinate range.
    // Narrowing that child's final matrix using last frame's active flag
    // would make the result depend on the order of setters in this batch.
    if(scene.HasRendererChanges(_ObjectSceneRevision)||scene.HasRenderMeshChanges(_ObjectSceneRevision)||
       scene.HasRenderLayerChanges(_ObjectSceneRevision)) {
        for(const auto& change:changes) {
            if(change.Kind==RenderObjectChangeKind::Transform)continue;
            const auto id=change.ObjectID;
            // Each retained branch identifies its live node and optional draw.
            // Layer edits can also introduce a previously filtered mesh.
            const auto found=_SceneTransformBranches.find(id);
            const auto* rootBranch=found==_SceneTransformBranches.end()?nullptr:&found->second;
            const bool retained=rootBranch&&rootBranch->DrawIndex.has_value();
            if(change.Kind==RenderObjectChangeKind::Layer) {
                const auto* node=retained?rootBranch->Node->Object:_Runtime.QueryGameObject(id);
                if(!node||node->GetScene()!=&scene)return false;
                const auto layer=node->GetLayer();
                const bool included=(_ObjectCullingMask&(1u<<layer))!=0;
                // The slot set includes dormant meshes. A filtered reader
                // cannot infer re-entry by scanning its existing draws alone.
                if(included!=retained) {
                    GAMESPROUT_FRAME_COUNT(Runtime,"render/layer_membership_changed",1);
                    return false;
                }
                if(!included)continue;
                if(*rootBranch->DrawIndex==InvalidTransformIndex)return false;
                auto& draw=draws[*rootBranch->DrawIndex];
                if(draw.Layer!=layer) {
                    draw.Layer=layer;
                    _PreparedKnown=false;
                    // Mixed scenes regroup ordinary meshes each frame. Only
                    // vegetation uses the resident order in that case.
                    if(_VegetationCells.empty())_OpaqueDrawOrderKnown=false;
                    // A static caster may just have left the light mask.
                    _ShadowValid=false;
                    _SpotShadowValid=false;
                }
                continue;
            }
            if(!retained)continue;
            if(*rootBranch->DrawIndex==InvalidTransformIndex)return false;
            const auto* node=rootBranch->Node->Object;
            if(!node||node->GetScene()!=&scene)return false;
            auto& draw=draws[*rootBranch->DrawIndex];
            if(change.Kind==RenderObjectChangeKind::Mesh?!UpdateDrawMesh(draw,*node):!UpdateDrawRenderer(draw,*node))return false;
            // Resource lookups may invalidate the scene cache before the next change.
            if(!scene.HasSameRenderStructure(revision))return false;
        }
    }
    // Adjacent meshes of a moving branch frequently share the same basis.
    // Reuse only a successfully evaluated basis from this traversal. The
    // normal fast path still checks translation range and affine validity.
    const DrawObject* lastDraw=nullptr;
    std::size_t sharedBases=0;
    const auto updateNative=[&](DrawObject& draw,const Mat4d& model) {
        if(!std::memcmp(draw.WorldModel.Data,model.Data,sizeof(model.Data)))return true;
        const auto* basis=&draw;
        if(lastDraw&&!std::memcmp(lastDraw->WorldModel.Data,model.Data,12*sizeof(double))) {
            basis=lastDraw;
            ++sharedBases;
        }
        lastDraw=&draw;
        return UpdateDrawTransform(draw,RenderObjectTransform::FromModel(model,basis->WorldModel,
            basis->Normal,basis->Negative),preparedFrustum);
    };
    const auto updateBranch=[&](SceneTransformBranch* branch) {
        // An earlier root from this block may have covered this subtree.
        if(branch->VisitedRevision==revision)return true;
        // Extract verified that the scene structure is unchanged. Commands
        // queued during rendering cannot release a node until Render returns.
        if(!_Runtime.IsInScene(branch->Node))return false;
        lastDraw=nullptr;
        // Leaf edits need no traversal stack. Preserve sibling visitation order
        // for ancestor edits and for transforms supplied by custom components.
        for(;;) {
            const auto* node=branch->Node;
            branch->VisitedRevision=revision;
            if(branch->Vegetation&&!MoveVegetation(*branch->Vegetation,
                node->Object->GetTransform()->GetPresentationWorldMatrix(),preparedFrustum))return false;
            // Singular slots need their membership and diagnostic checked.
            // Like RefreshDrawObjects, defer a dormant slot's world matrix
            // until UpdateDrawRenderer reactivates it. Still walk its children.
            if(branch->DrawIndex==InvalidTransformIndex)return false;
            if(branch->DrawIndex&&!draws[*branch->DrawIndex].Inactive) {
                auto& draw=draws[*branch->DrawIndex];
                if(shareTransforms) {
                    auto*& shared=branch->SharedTransform;
                    if(!shared)shared=scene.BindRenderObjectTransform(*node);
                    else if(shared->Revision!=scene.GetRenderRevision()&&!scene.RefreshRenderObjectTransform(*shared,*node))return false;
                    if(!shared||!UpdateDrawTransform(draw,shared->Value,preparedFrustum))return false;
                } else if(const auto* transform=node->BuiltinTransform) {
                    if(_Runtime.HasPresentationOverrides()) {
                        if(!updateNative(draw,transform->GetPresentationWorldMatrix()))return false;
                    } else if(!updateNative(draw,transform->ResolveBuiltinWorldMatrix()))return false;
                } else if(!UpdateDrawTransform(draw,node->Object->GetTransform()->GetPresentationWorldMatrix(),preparedFrustum))return false;
            }
            for(auto* child=branch->FirstChild;child;child=child->NextSibling)
                if(child->VisitedRevision!=revision)pending.push_back(child);
            if(pending.empty())break;
            branch=pending.back();pending.pop_back();
        }
        return true;
    };
    // Overlap independent hash probes and cold node reads. Only gather
    // addresses here. Matrix queries, callbacks and failures stay in order.
    std::array<SceneTransformBranch*,12> roots;
    for(std::size_t first=0;first<changes.size();first+=roots.size()) {
        std::size_t count=0;
        const auto end=std::min(changes.size(),first+roots.size());
        for(auto i=first;i<end;++i) {
            const auto& change=changes[i];
            if(change.Kind!=RenderObjectChangeKind::Transform)continue;
            const auto found=_SceneTransformBranches.find(change.ObjectID);
            if(found==_SceneTransformBranches.end())continue;
            auto& branch=found->second;
            if(branch.VisitedRevision==revision)continue;
            roots[count++]=&branch;
#if defined(__SSE2__) || defined(_M_X64)
            if(branch.Node) {
                _mm_prefetch(reinterpret_cast<const char*>(branch.Node),_MM_HINT_T0);
                _mm_prefetch(reinterpret_cast<const char*>(&branch.Node->BuiltinTransform),_MM_HINT_T0);
            }
            if(branch.FirstChild)_mm_prefetch(reinterpret_cast<const char*>(branch.FirstChild),_MM_HINT_T0);
            if(branch.DrawIndex&&*branch.DrawIndex<objects.size()) {
                const auto& draw=draws[*branch.DrawIndex];
                _mm_prefetch(reinterpret_cast<const char*>(&draw.WorldModel),_MM_HINT_T0);
                _mm_prefetch(reinterpret_cast<const char*>(&draw.Inactive),_MM_HINT_T0);
            }
#endif
        }
        for(std::size_t i=0;i<count;++i)if(!updateBranch(roots[i]))return false;
    }
    if(sharedBases)GAMESPROUT_FRAME_COUNT(Runtime,"render/extract_shared_bases",sharedBases);
    return true;
}

bool Renderer::RefreshDrawObjects(const Scene& scene,std::vector<DrawObject>& objects,bool meshChanges,bool rendererChanges) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/extract_refresh_draws");
    // A burst of animation may outgrow the bounded journal without changing
    // membership. Read only previously extracted renderables and keep their
    // resources, skin data and batch slots attached to the existing objects.
    const bool layerChanges=scene.HasRenderLayerChanges(_ObjectSceneRevision);
    if(meshChanges||rendererChanges||layerChanges) {
        std::vector<RenderObjectChange> bindings;
        if(scene.GetRenderBindingChanges(_ObjectSceneRevision,bindings)) {
            if(!UpdateSceneObjects(scene,bindings,objects))return false;
            meshChanges=rendererChanges=false;
        } else if(layerChanges)return false;
    }
    const RenderFrustum::Frustum preparedFrustum(_PreparedViewProjection);
    const bool shareTransforms=_ResourceCache.Leases>1||_Runtime._RenderResourceCaches.size()>1;
    std::size_t meshCount=objects.size();
    for(std::size_t i=0;i<objects.size();++i) {
        auto& draw=objects[i];
        if(draw.Vegetation) {
            auto& cell=*draw.Vegetation->Cell;
            const auto count=cell.LocalTransforms.size();
            if(i!=cell.First||!count||count>objects.size()-i)return false;
            const auto* node=_Runtime.Find(draw.ObjectID);
            if(!_Runtime.IsInScene(node)||node->SceneOwner!=&scene||
               !MoveVegetation(cell,node->Object->GetTransform()->GetPresentationWorldMatrix(),preparedFrustum))return false;
            meshCount-=count;
            i+=count-1;
            continue;
        }
        // An inactive slot has no transform consumers. UpdateDrawRenderer
        // resolves its final world matrix before it becomes visible again.
        if(draw.Inactive&&!meshChanges&&!rendererChanges)continue;
        // Overflow drops the edit list, not the bindings verified by Extract.
        // Shared slots belong to the scene and are retired on structure edits.
        const auto found=_SceneTransformBranches.find(draw.ObjectID);
        if(found==_SceneTransformBranches.end())return false;
        auto& branch=found->second;
        const auto* node=branch.Node;
        if(!_Runtime.IsInScene(node)||node->SceneOwner!=&scene||
           (meshChanges&&!UpdateDrawMesh(draw,*node->Object))||
           (rendererChanges&&!UpdateDrawRenderer(draw,*node->Object))||
           !scene.HasSameRenderStructure(_ObjectSceneRevision))return false;
        if(draw.Inactive)continue;
        if(shareTransforms) {
            auto*& shared=branch.SharedTransform;
            if(!shared)shared=scene.BindRenderObjectTransform(*node);
            else if(shared->Revision!=scene.GetRenderRevision()&&!scene.RefreshRenderObjectTransform(*shared,*node))return false;
            if(!shared||!UpdateDrawTransform(draw,shared->Value,preparedFrustum))return false;
        } else if(const auto* transform=node->BuiltinTransform;transform&&!_Runtime.HasPresentationOverrides()) {
            if(!UpdateDrawTransform(draw,transform->ResolveBuiltinWorldMatrix(),preparedFrustum))return false;
        } else if(!UpdateDrawTransform(draw,node->Object->GetTransform()->GetPresentationWorldMatrix(),preparedFrustum))return false;
    }
    if(_SceneObjectIndices.size()!=meshCount) {
        for(const auto& [id,index]:_SceneObjectIndices)if(index==InvalidTransformIndex) {
            const auto* transform=scene.GetRenderObjectTransform(id);
            if(rendererChanges||!transform||transform->Valid)return false;
        }
    }
    return true;
}

bool Renderer::RefreshSceneBindings(const Scene& scene) {
    // Runtime allocates each node ID once. A new live node increments both
    // counters; releasing a node or failing a creation only increases the
    // difference. Check this before dereferencing any borrowed owner.
    const auto retired=_Runtime._NextID-_Runtime._Nodes.size();
    const auto authored=scene.GetAuthoringRevision();
    const bool ownersLive=retired==_SnapshotNodeRetirements;
    if(ownersLive&&_ObjectAuthoringBatch==_Runtime._NextAuthoringBatch) {
        _ObjectAuthoringRevision=authored;
        return true;
    }
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/extract_check_bindings");
    const auto& history=scene._AuthoringChanges;
    const auto changes=authored-_ObjectAuthoringRevision;
    std::size_t rebound=0;
    const auto checkSkin=[&](auto& skin,const GameObjectState& node) {
        if(skin.ComponentRetirements==ComponentRetirements(node))return;
        BindNativeSkin(node,skin);
        ++rebound;
    };
    const auto checkBranch=[&](std::uint64_t id,SceneTransformBranch& branch) {
        const auto* node=_Runtime.Find(id);
        if(!node||node->SceneOwner!=&scene)return false;
        branch.Node=node;
        if(branch.DrawIndex&&*branch.DrawIndex!=InvalidTransformIndex) {
            const auto& draw=_SceneObjects[*branch.DrawIndex];
            if(draw.Skinned)checkSkin(_SkinnedDraws[draw.SkinStateIndex],*node);
        }
        return true;
    };
    if(changes<=history.size()&&changes<=_SceneTransformBranches.size()) {
        // The scene revision covers ordinary setters too. A batch in another
        // scene needs no old command marker here. A slow viewport consumes
        // the exact same suffix independently.
        for(auto i=history.size()-static_cast<std::size_t>(changes);i<history.size();++i) {
            const auto& change=history[i].Change;
            if(change.Type!=SceneNodeEventType::Destroy&&change.Type!=SceneNodeEventType::Reparent&&
               change.Type!=SceneNodeEventType::ComponentRemoved)continue;
            const auto found=_SceneTransformBranches.find(change.ObjectID);
            if(found!=_SceneTransformBranches.end()&&!checkBranch(change.ObjectID,found->second))return false;
        }
    } else if(ownersLive) {
        // Transform traffic can evict the command history. Both callers
        // verified render structure. All nodes still exist, but components
        // have an independent lifetime. Probe only the retained skin owners.
        GAMESPROUT_FRAME_COUNT(Runtime,"render/checked_skin_owners",_SkinnedDraws.size());
        for(auto& skin:_SkinnedDraws) {
            const auto* node=skin.SnapshotOwner;
            if(!node||node->SceneOwner!=&scene)return false;
            checkSkin(skin,*node);
        }
    } else {
        // Missing history plus actual retirements: only the live ID index
        // can establish owner identity. Never follow an old owner pointer.
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/extract_rebind_all");
        GAMESPROUT_FRAME_COUNT(Runtime,"render/rebound_branches",_SceneTransformBranches.size());
        for(auto& [id,branch]:_SceneTransformBranches)
            if(!checkBranch(id,branch))return false;
    }
    if(rebound)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebound_skin_bindings",rebound);
    _ObjectAuthoringBatch=_Runtime._NextAuthoringBatch;
    _ObjectAuthoringRevision=authored;
    _SnapshotNodeRetirements=retired;
    return true;
}

// The host hierarchy is unchanged and the scene journal is up to date. Keep traversal
// order (including coplanar ties), but decode only incoming or revised cells.
// CPU indices are dense and can move independently of resident GPU slots.
bool Renderer::RefreshStreamCells(WorldPoint eye) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/refresh_stream_cells");
    _ObjectSnapshotKnown=false;
    _PreparedKnown=false;
    _OpaqueDrawOrderKnown=false;
    std::unordered_set<std::uint64_t> moved;
    for(const auto index:_ChangedInstanceTransforms)
        if(_SceneObjects[index].Vegetation)moved.insert(_SceneObjects[index].ObjectID);
    _StreamScratch.swap(_SceneObjects);
    _SceneObjects.clear();
    const auto capacity=_InstanceTransformsBuffer?_InstanceTransformsBuffer->GetSize()/sizeof(InstanceVertex):0;
    _SceneObjects.reserve(std::max(capacity,_StreamScratch.size()));
    const auto skippedBefore=_Statistics.SkippedObjects;
    const auto diagnosticBefore=_Error.size();
    std::size_t cursor=0;
    const auto retain=[&](std::size_t end) {
        for(;cursor<end;++cursor) {
            auto& draw=_SceneObjects.emplace_back(std::move(_StreamScratch[cursor]));
            const auto next=std::uint32_t(_SceneObjects.size()-1);
            if(draw.Vegetation) {
                auto& cell=*draw.Vegetation->Cell;
                if(!cell.Retained) {
                    cell.First=next;
                    cell.OpaqueSlots=0;
                    cell.Retained=true;
                }
                draw.PlantIndex=next-(draw.InstanceIndex-draw.PlantIndex);
            } else {
                _SceneObjectIndices.at(draw.ObjectID)=next;
                _SceneTransformBranches.at(draw.ObjectID).DrawIndex=next;
                if(draw.Skinned)_SkinnedDraws[draw.SkinStateIndex].ObjectIndex=next;
            }
            draw.InstanceIndex=next;
        }
    };
    for(auto& [id,cell]:_VegetationCells)cell.Retained=false;
    _VegetationStream.Begin();
    for(auto& host:_StreamHosts) {
        retain(host.First);
        host.First=_SceneObjects.size();
        auto& branch=_SceneTransformBranches.at(host.ID);
        auto* object=branch.Node->Object;
        const auto& binding=object->GetComponent<ITerrainVegetationComponent>()->GetData();
        const auto world=object->GetTransform()->GetPresentationWorldMatrix();
        std::string error;
        const auto* data=_VegetationStream.Resolve(host.ID,binding,world,eye,_Resources,error);
        auto* old=branch.Vegetation;
        const auto count=old?old->LocalTransforms.size():0;
        const auto cellRevision=data?_Resources.GetResourceRevision(binding.Cell):0;
        const auto typeRevision=data?_Resources.GetResourceRevision(data->Prototype):0;
        if(data&&old&&old->CellKey==binding.Cell&&old->PrototypeKey==data->Prototype&&
           old->CellRevision==cellRevision&&old->PrototypeRevision==typeRevision&&
           !std::memcmp(old->World.Data,world.Data,sizeof(world.Data))) {
            retain(cursor+count);
            continue;
        }
        cursor+=count;
        if(old) {
            branch.Vegetation=nullptr;
            _VegetationCells.erase(host.ID);
        }
        if(data) {
            auto& cell=_VegetationCells[host.ID];
            branch.Vegetation=&cell;
            cell.CellKey=binding.Cell;
            cell.PrototypeKey=data->Prototype;
            cell.CellRevision=cellRevision;
            cell.PrototypeRevision=typeRevision;
            if(!AppendVegetation(cell,*data,*object,world)){_VegetationStream.End();return false;}
        } else if(!error.empty()) {
            ++_Statistics.SkippedObjects;
            Diagnostic(error);
        }
    }
    _VegetationStream.End();
    retain(_StreamScratch.size());
    _StreamScratch.clear();
    if(_VegetationCells.empty())std::vector<DrawObject>().swap(_StreamScratch);
    for(const auto id:moved)
        if(const auto cell=_VegetationCells.find(id);cell!=_VegetationCells.end())cell->second.Retained=false;
    if(!LayoutResidentInstances(true))return false;
    _ExtractionSkipped+=_Statistics.SkippedObjects-skippedBefore;
    _Statistics.SkippedObjects=skippedBefore+_ExtractionSkipped;
    _ExtractionDiagnostic=_Error.substr(diagnosticBefore);
    _ObjectSnapshotKnown=true;
    return true;
}

Renderer::SceneTransformBranch& Renderer::BindDrawBranch(const GameObjectState& node,CachedRenderObjectTransform* transform) {
    auto* branch=&_SceneTransformBranches[node.ID];
    auto& drawBranch=*branch;
    bool added=!branch->Node;
    branch->Node=&node;
    branch->SharedTransform=transform;
    // Retain just the paths to eligible draws, including singular ones.
    // Map element addresses survive rehashes as the snapshot is built.
    for(auto* parent=node.Parent;added&&parent;parent=parent->Parent) {
        auto* parentBranch=&_SceneTransformBranches[parent->ID];
        added=!parentBranch->Node;
        parentBranch->Node=parent;
        branch->NextSibling=parentBranch->FirstChild;
        parentBranch->FirstChild=branch;
        branch=parentBranch;
    }
    return drawBranch;
}

Renderer::DrawObject Renderer::ExtractMeshDraw(IGameObject& object,const IMeshComponent& mesh,
    const IMeshRendererComponent& renderer,const RenderObjectTransform& transform,bool inactive) {
    DrawObject data;
    DescribeMesh(data,object,renderer,inactive,nullptr);
    SetDrawTransform(data,transform);
    data.Mesh=mesh.GetMesh();
    BindResidentSkin(data,_Meshes);
    data.Materials.reserve(renderer.GetMaterialCount());
    for(std::size_t slot=0;slot<renderer.GetMaterialCount();++slot)data.Materials.push_back(renderer.GetMaterial(slot));
    CaptureAppearance(data,renderer);
    data.MaterialCache.resize(data.Materials.size(),nullptr);
    return data;
}

bool Renderer::InsertAttachedMeshes(const Scene& scene) {
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/extract_insert_meshes");
    struct Insertion {const GameObjectState* Node;std::size_t At;DrawObject Draw;};
    std::vector<Insertion> incoming;
    const auto& log=scene._RenderBindingChanges;
    const auto first=std::upper_bound(log.begin(),log.end(),_ObjectSceneRevision,
        [](auto revision,const auto& entry){return revision<entry.Revision;});
    incoming.reserve(std::count_if(first,log.end(),[](const auto& event) {
        return event.Kind==RenderObjectChangeKind::MeshAttached;
    }));
    auto& objects=_SceneObjects;
    const bool shared=_ResourceCache.Leases>1||_Runtime._RenderResourceCaches.size()>1;
    const auto beforeNode=[&](const DrawObject& existing,const GameObjectState* node) {
        return Before(_SceneTransformBranches.at(existing.ObjectID).Node,node);
    };
    std::uint32_t skipped=0;
    for(auto it=first;it!=log.end();++it) {
        if(it->Kind!=RenderObjectChangeKind::MeshAttached)continue;
        const auto* node=_Runtime.Find(it->ObjectID);
        if(!_Runtime.IsInScene(node)||node->SceneOwner!=&scene||_SceneObjectIndices.contains(node->ID))return false;
        auto& object=*node->Object;
        if((object.GetStaticFlags()&_ObjectRequiredStaticFlags)!=_ObjectRequiredStaticFlags)continue;
        const auto* mesh=object.GetComponent<IMeshComponent>();
        const auto* renderer=object.GetComponent<IMeshRendererComponent>();
        if(!mesh||!renderer||!RetainsInactiveMesh(*node))return false;
        if(!renderer->IsVisible()||!(_ObjectCullingMask&(1u<<object.GetLayer()))){++skipped;continue;}
        auto* cache=shared?scene.BindRenderObjectTransform(*node):nullptr;
        const auto transform=cache?cache->Value:RenderObjectTransform::FromModel(object.GetTransform()->GetPresentationWorldMatrix());
        if(!transform.Valid)return false;
        BindDrawBranch(*node,cache);
        const auto pos=std::lower_bound(objects.begin(),objects.end(),node,beforeNode);
        incoming.push_back({node,static_cast<std::size_t>(pos-objects.begin()),
            ExtractMeshDraw(object,*mesh,*renderer,transform,!object.IsActiveInHierarchy())});
    }
    _ExtractionSkipped+=skipped;
    if(incoming.empty())return true;
    if(objects.size()+incoming.size()>std::numeric_limits<std::uint32_t>::max()/sizeof(InstanceVertex))return false;
    GAMESPROUT_FRAME_COUNT(Runtime, "render/inserted_meshes", incoming.size());
    // Merge once, preserving coplanar ties, picking order and streamed cells.
    // A cell's instances are consecutive and all share the same host node.
    std::sort(incoming.begin(),incoming.end(),[](const auto& a,const auto& b) {
        return a.At!=b.At?a.At<b.At:Before(a.Node,b.Node);
    });
    _ObjectSnapshotKnown=false;
    _PreparedKnown=false;
    // With vegetation, only its immutable section ordinals are cached.
    // Ordinary meshes are sorted and merged afresh by PrepareDraws.
    if(_VegetationCells.empty())_OpaqueDrawOrderKnown=false;
    _SkinPaletteRemap=true;
    _ShadowValid=false;
    _SpotShadowValid=false;
    std::size_t inserted=0;
    for(auto& host:_StreamHosts) {
        const auto* node=_SceneTransformBranches.at(host.ID).Node;
        while(inserted<incoming.size()&&Before(incoming[inserted].Node,node))++inserted;
        host.First+=inserted;
    }
    auto oldEnd=objects.size(),next=oldEnd+incoming.size();
    objects.resize(next);
    for(auto it=incoming.rbegin();it!=incoming.rend();++it) {
        while(oldEnd>it->At)objects[--next]=std::move(objects[--oldEnd]);
        if(it->Draw.Skinned) {
            it->Draw.SkinStateIndex=_SkinnedDraws.size();
            _SkinnedDraws.push_back({next-1,{}});
            auto& skin=_SkinnedDraws.back();
            BindNativeSkin(*it->Node,skin);
        }
        objects[--next]=std::move(it->Draw);
    }
    for(std::size_t i=next;i<objects.size();++i) {
        auto& draw=objects[i];
        const auto index=static_cast<std::uint32_t>(i);
        if(draw.Vegetation) {
            auto& cell=*draw.Vegetation->Cell;
            if(i==next||!objects[i-1].Vegetation||objects[i-1].Vegetation->Cell!=&cell)cell.First=index;
            draw.PlantIndex+=index-draw.InstanceIndex;
        } else {
            _SceneObjectIndices[draw.ObjectID]=i;
            _SceneTransformBranches.at(draw.ObjectID).DrawIndex=i;
            if(draw.Skinned)_SkinnedDraws[draw.SkinStateIndex].ObjectIndex=i;
            draw.MeshSlot=index;
        }
        draw.InstanceIndex=index;
    }
    if(!_ChangedInstanceTransforms.empty())_InstanceTransformsDirty=true;
    if(!_VegetationStream.Empty()) {
        for(auto& [id,cell]:_VegetationCells)cell.Retained=true;
        if(!LayoutResidentInstances(true))return false;
    } else if(!_InstanceTransformsDirty&&_InstanceTransformsBuffer&&
              objects.size()<=_InstanceTransformsBuffer->GetSize()/sizeof(InstanceVertex)) {
        // Non-streamed resident indices are exactly the dense CPU indices.
        // Only the suffix may have moved or entered previously unused slots.
        _ColorInstanceBatchesKnown=false;
        _ResidentSlots=objects.size();
        for(auto& [id,cell]:_VegetationCells)cell.ResidentFirst=static_cast<std::uint32_t>(cell.First);
        for(auto i=next;i<objects.size();++i)_ChangedInstanceTransforms.push_back(static_cast<std::uint32_t>(i));
    } else if(!LayoutResidentInstances(false))return false;
    _ObjectSnapshotKnown=true;
    return true;
}

bool Renderer::Extract(const FrameView& view,std::vector<DrawObject>& objects) {
    const auto sceneID=view.Scene->GetInstanceID();
    const auto& scene=static_cast<const Scene&>(*view.Scene);
    const auto revision=scene.GetRenderRevision();
    const auto mask=view.Camera.Projection.CullingMask;
    const auto eye=view.RenderView::Camera.Position;
    const bool refreshCells=!_VegetationStream.Empty()&&(_ObjectSceneID!=sceneID||
        _VegetationStream.NeedsRefresh(_Resources,eye)||(_ObjectSceneRevision!=revision&&
        _VegetationStream.HostsChanged([&](std::uint64_t id,Mat4d& world) {
            const auto* host=_Runtime.Find(id);
            if(!_Runtime.IsInScene(host)||host->SceneOwner!=&scene)return false;
            world=host->Object->GetTransform()->GetPresentationWorldMatrix();
            return true;
        })));
    if(refreshCells){_ShadowValid=false;_SpotShadowValid=false;}
    const bool known=_ObjectSnapshotKnown;
    const bool sameView=known&&_ObjectSceneID==sceneID&&_ObjectCullingMask==mask&&
       _ObjectRequiredStaticFlags==view.RequiredStaticFlags;
    const bool sameRevision=sameView&&scene.HasSameRenderStructure(_ObjectSceneRevision);
    const bool sameStructure=sameRevision&&RefreshSceneBindings(scene);
    // PrepareDraws always re-tests visibility when the view matrix changes.
    // Avoid testing each moving draw twice against the obsolete frustum.
    if(_PreparedKnown&&std::memcmp(_PreparedCamera.View.Data,view.Camera.View.Data,sizeof(view.Camera.View.Data)))
        _PreparedKnown=false;
    if(sameStructure&&(!refreshCells||_ExtractionDiagnostic.empty())&&
        (!scene.HasMeshAttachments(_ObjectSceneRevision)||InsertAttachedMeshes(scene))) {
        // Incremental traversal marks visited branches before processing their
        // descendants. A failed conversion must not publish a partial revision
        // or let a retry skip that branch.
        _ObjectSnapshotKnown=false;
        std::vector<RenderObjectChange> changes;
        if(_ObjectSceneRevision==revision||
           (scene.GetRenderObjectChanges(_ObjectSceneRevision,changes)
                ? UpdateSceneObjects(scene,changes,objects)
                : RefreshDrawObjects(scene,objects,scene.HasRenderMeshChanges(_ObjectSceneRevision),
                    scene.HasRendererChanges(_ObjectSceneRevision)))) {
            _ObjectSceneRevision=revision;
            if(refreshCells)return RefreshStreamCells(eye);
            _Statistics.SkippedObjects+=_ExtractionSkipped;
            Diagnostic(_ExtractionDiagnostic);
            _ObjectSnapshotKnown=true;
            return true;
        }
    }
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/extract_rebuild");
    if(!known)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_cold",1);
    else if(!sameView)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_view",1);
    else if(!sameRevision)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_structure",1);
    else if(!sameStructure)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_bindings",1);
    else GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_refresh",1);
    // Scene structure can change without changing a mesh (for example,
    // changing a light type). Keep old shapes alive through lookup in this
    // submission, even if rebuilding replaces the last owning draw first.
    if(_HasMorphs) {
        auto* scope=_PlanarShadowSource?_PlanarShadowSource->_MorphSubmission:_MorphSubmission;
        if(scope) {
            if(!scope->has_value())scope->emplace();
            auto& previous=scope->value().Previous;
            for(const auto& draw:objects)if(draw.Shape)previous.push_back(draw.Shape);
        }
    }
    // A rebuild can replace a whole renderer at the same ID with equal bounds.
    // Never compare stale local material pointers or infer identical geometry
    // from the previous shape's extrema.
    if(_HasMorphs||_HasMaterialOverrides) {_ShadowValid=false;_SpotShadowValid=false;}
    const bool previousOrder=_OpaqueDrawOrderKnown;
    const bool streamed=!_VegetationStream.Empty();
    const bool recycle=sameView&&!sameRevision&&_ChangedInstanceTransforms.empty();
    bool stablePlants=recycle&&!_VegetationCells.empty();
    _ObjectSnapshotKnown=false;
    _PreparedKnown=false;
    _OpaqueDrawOrderKnown=false;
    _ChangedInstanceTransforms.clear();
    _SkinPaletteLayoutDirty=true;
    // Structural changes require a fresh hierarchy. Retain storage while
    // clearing all borrowed bindings, even for IDs that will be reused.
    std::size_t written=0;
    std::size_t retainedPlants=0;
    std::vector<std::vector<Mat4>> palettes;
    if(recycle) {
        for(auto& [id,index]:_SceneObjectIndices)index=UnboundTransformIndex;
        for(auto& [id,branch]:_SceneTransformBranches)branch={};
        // Skin storage follows the skinned subsequence. Inserting a plain
        // mesh before a rig must not discard that rig's palette allocation.
        palettes.reserve(_SkinnedDraws.size());
        for(auto it=_SkinnedDraws.rbegin();it!=_SkinnedDraws.rend();++it) {
            auto& matrices=objects[it->ObjectIndex].SkinMatrices;
            if(matrices.empty())continue;
            matrices.clear();
            palettes.push_back(std::move(matrices));
        }
    } else {
        objects.clear();
        _SceneObjectIndices.clear();
        _SceneTransformBranches.clear();
    }
    _SkinnedDraws.clear();
    if(stablePlants) {
        for(auto& [id,cell]:_VegetationCells)cell.Retained=false;
    } else _VegetationCells.clear();
    const auto discardUnmatched=[&] {
        return std::erase_if(_VegetationCells,[](const auto& entry){return !entry.second.Retained;});
    };
    _StreamHosts.clear();
    _StreamScratch.clear();
    _VegetationStream.Begin();
    const auto skippedBefore=_Statistics.SkippedObjects;
    const auto diagnosticBefore=_Error.size();
    // A lone renderer already owns the previous transform and can compare it
    // directly. Only pay for the scene lookup when another renderer can reuse it.
    const bool shareTransforms=_ResourceCache.Leases>1||_Runtime._RenderResourceCaches.size()>1;
    ++_Statistics.SceneSnapshotRebuilds;
    std::vector<const GameObjectState*> pending{&scene.State()};
    std::optional<bool> scriptBindings;
    while(!pending.empty()) {
        const auto* node=pending.back();pending.pop_back();
        auto* object=node->Object;
        for(std::size_t index=node->Children.size();index>0;--index)pending.push_back(node->Children[index-1]);
        // Intrinsic-transform-only nodes (including bones) can still have
        // drawable descendants. Avoid two negative component lookups here.
        if(node->BuiltinTransform&&node->Components.size()==1)continue;
        NativeDraw native;
        const bool direct=native.Read(*node,scriptBindings);
        auto* renderer=direct?native.Renderer:object->GetComponent<IMeshRendererComponent>();
        auto* vegetation=direct?native.Vegetation:object->GetComponent<ITerrainVegetationComponent>();
        if(!renderer&&!vegetation) continue;
        if((object->GetStaticFlags()&view.RequiredStaticFlags)!=view.RequiredStaticFlags)continue;
        auto* mesh=direct?native.Mesh:object->GetComponent<IMeshComponent>();
        const bool drawMesh=renderer&&renderer->IsVisible()&&mesh;
        // Keep a dormant slot even if a formerly non-leaf node loses its
        // last non-rendering child without changing scene render structure.
        const bool inactive=!object->IsActiveInHierarchy();
        if((!drawMesh&&!vegetation)||(inactive&&(!drawMesh||!RetainsInactiveMesh(*node)))||!(mask&(1u<<object->GetLayer()))) {
            ++_Statistics.SkippedObjects;continue;
        }
        auto* sharedTransform=shareTransforms?scene.BindRenderObjectTransform(*node):nullptr;
        const auto transform=sharedTransform?sharedTransform->Value:[&] {
            const auto* component=object->GetTransform();
            if(!component)return RenderObjectTransform{};
            const auto model=component->GetPresentationWorldMatrix();
            if(written<objects.size()) {
                const auto& previous=objects[written];
                return RenderObjectTransform::FromModel(model,previous.WorldModel,previous.Normal,previous.Negative);
            }
            return RenderObjectTransform::FromModel(model);
        }();
        auto* drawBranch=&BindDrawBranch(*node,sharedTransform);
        if(!transform.Valid) {
            drawBranch->DrawIndex=InvalidTransformIndex;
            _SceneObjectIndices[node->ID]=InvalidTransformIndex;
            ++_Statistics.SkippedObjects;if(!inactive)Diagnostic("Skipped singular/nonfinite mesh transform: "+object->GetName());continue;
        }
        if(vegetation) {
            std::string error;
            const auto& binding=vegetation->GetData();
            const bool external=!binding.Cell.Guid.empty();
            if(external)_StreamHosts.push_back({node->ID,written});
            if(const auto* data=_VegetationStream.Resolve(node->ID,binding,transform.Model,eye,_Resources,error)) {
                const auto cellRevision=external?_Resources.GetResourceRevision(binding.Cell):0;
                const auto prototypeRevision=external?_Resources.GetResourceRevision(data->Prototype):0;
                const auto old=stablePlants?_VegetationCells.find(node->ID):_VegetationCells.end();
                if(old!=_VegetationCells.end()&&MatchesPlantRange(old->second,objects,written,*data,*node,
                        transform.Model,cellRevision,prototypeRevision)) {
                    auto& cell=old->second;
                    drawBranch->Vegetation=&cell;
                    cell.Retained=true;
                    written+=cell.LocalTransforms.size();
                    retainedPlants+=cell.LocalTransforms.size();
                } else {
                    // Preserve the earlier prefix. A new or moved cell owns
                    // the next consecutive range, so rebuild the suffix.
                    objects.resize(written);
                    if(stablePlants) {
                        discardUnmatched();
                        stablePlants=false;
                    }
                    auto& cell=_VegetationCells[node->ID];
                    drawBranch->Vegetation=&cell;
                    if(external) {
                        cell.CellKey=binding.Cell;
                        cell.PrototypeKey=data->Prototype;
                        cell.CellRevision=cellRevision;
                        cell.PrototypeRevision=prototypeRevision;
                    }
                    if(!AppendVegetation(cell,*data,*object,transform.Model)){_VegetationStream.End();return false;}
                    written=objects.size();
                }
            } else if(!error.empty()) {
                ++_Statistics.SkippedObjects;
                Diagnostic(error);
            }
        }
        if(!drawMesh)continue;
        drawBranch->DrawIndex=written;
        if(written>=std::numeric_limits<std::uint32_t>::max())
            return Fail("Scene exceeds the renderer instance index range");
        DrawObject data;
        if(direct) {
            // Slots can change owners. Carry storage only, never a previous
            // pose revision, visibility result or component address.
            if(written<objects.size()&&!objects[written].Vegetation) {
                auto& previous=objects[written];
                data.Name.swap(previous.Name);
                std::swap(data.Mesh,previous.Mesh);
                data.Materials.swap(previous.Materials);
                if(!previous.Look)data.MaterialCache.swap(previous.MaterialCache);
                if(!previous.MeshPreview&&data.Mesh==native.Mesh->_Mesh)data.Geometry=previous.Geometry;
            }
            DescribeMesh(data,*object,*renderer,inactive,&native);
            SetDrawTransform(data,transform);
            data.Mesh=native.Mesh->_Mesh;
            if(!data.Geometry)BindResidentSkin(data,_Meshes);
            const auto& bindings=native.Renderer->GetMaterialBindings();
            if(CaptureAppearance(data,*renderer)||data.Materials!=bindings||data.MaterialCache.size()!=bindings.size()) {
                data.Materials=bindings;
                data.MaterialCache.assign(bindings.size(),nullptr);
            }
        } else data=ExtractMeshDraw(*object,*mesh,*renderer,transform,inactive);
        data.InstanceIndex=static_cast<std::uint32_t>(written);
        data.MeshSlot=data.InstanceIndex;
        _SceneObjectIndices[data.ObjectID]=written;
        if(data.Skinned) {
            if(!inactive&&!palettes.empty()) {
                data.SkinMatrices=std::move(palettes.back());
                palettes.pop_back();
            }
            data.SkinStateIndex=_SkinnedDraws.size();
            _SkinnedDraws.push_back({written,{}});
            auto& skin=_SkinnedDraws.back();
            BindNativeSkin(*node,skin,direct?&native:nullptr);
        }
        if(written<objects.size())objects[written]=std::move(data);
        else objects.push_back(std::move(data));
        ++written;
    }
    objects.resize(written);
    if(stablePlants&&discardUnmatched())stablePlants=false;
    if(stablePlants)_OpaqueDrawOrderKnown=previousOrder;
    else _PlantPackets.Invalidate();
    if(retainedPlants)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_retained_plant_draws",retainedPlants);
    if(recycle) {
        const auto retiredDraws=std::erase_if(_SceneObjectIndices,[](const auto& entry){return entry.second==UnboundTransformIndex;});
        const auto retiredBranches=std::erase_if(_SceneTransformBranches,[](const auto& entry){return !entry.second.Node;});
        if(retiredDraws)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_retired_draw_slots",retiredDraws);
        if(retiredBranches)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_retired_branches",retiredBranches);
    }
    _VegetationStream.End();
    if(_VegetationStream.Empty())std::vector<DrawObject>().swap(_StreamScratch);
    if(stablePlants&&!streamed&&_VegetationStream.Empty()&&!_InstanceTransformsDirty&&
       _InstanceTransformsBuffer&&written<=_InstanceTransformsBuffer->GetSize()/sizeof(InstanceVertex)) {
        // Dense inline groups stayed at their previous offsets. Only ordinary
        // draws can have entered, moved or changed owners at these slots.
        _ColorInstanceBatchesKnown=false;
        _ResidentSlots=written;
        for(const auto& [id,index]:_SceneObjectIndices)if(index<objects.size())
            _ChangedInstanceTransforms.push_back(static_cast<std::uint32_t>(index));
    } else if(!LayoutResidentInstances(!_VegetationStream.Empty()))return false;
    _ObjectSceneID=sceneID;_ObjectSceneRevision=revision;_ObjectCullingMask=mask;
    _ObjectAuthoringBatch=_Runtime._NextAuthoringBatch;
    _ObjectAuthoringRevision=scene.GetAuthoringRevision();
    _SnapshotNodeRetirements=_Runtime._NextID-_Runtime._Nodes.size();
    _ObjectRequiredStaticFlags=view.RequiredStaticFlags;
    _ExtractionSkipped=_Statistics.SkippedObjects-skippedBefore;
    _ExtractionDiagnostic=_Error.substr(diagnosticBefore);
    if(!_ExtractionDiagnostic.empty()&&_ExtractionDiagnostic.front()=='\n')_ExtractionDiagnostic.erase(0,1);
    _ObjectSnapshotKnown=true;
    return true;
}
}
