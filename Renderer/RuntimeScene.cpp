#include "RuntimeRenderer.h"
#include "Components/MeshRendererComponent.h"
#include "Components/TransformComponent.h"
#include "GameObject.h"
#include "GRuntime.h"
#include "RuntimeRenderResourceCache.h"
#include "RuntimeRetainedMesh.h"
#include "Scene.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <cstring>
#include <limits>

namespace GRuntime {
namespace {
constexpr auto InvalidTransformIndex=std::numeric_limits<std::size_t>::max();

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
    draw.LocalLightGeneration=0;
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
    object.WorldModel=transform.Model;
    if(!object.Inactive)object.Model=RenderSpace::GpuMatrix(_Space.RelativeModel(transform.Model));
    object.Normal=transform.Normal;
    object.Negative=transform.Negative;
    object.LocalLightGeneration=0;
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
        draw.CullBox=RenderFrustum::Box(draw.Geometry->CullMinimum,draw.Geometry->CullMaximum,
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
    if(draw.Mesh==mesh->GetMesh())return true;
    draw.Mesh=mesh->GetMesh();
    if(draw.Skinned)_SkinPaletteLayoutDirty=true;
    draw.Geometry=nullptr;
    draw.MeshPreview=nullptr;
    draw.BoundsInitialized=false;
    draw.CullBoxKnown=false;
    draw.SkinPoseReady=false;
    draw.SkinOutsideFrustum=false;
    draw.SkinMatrices.clear();
    draw.LocalLightGeneration=0;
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
    const bool sameBindings=draw.Materials==bindings;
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
        if(!_InstanceTransformsDirty)_ChangedInstanceTransforms.push_back(draw.InstanceIndex);
    } else draw.Inactive=inactive;
    // Prepared packets borrow individual entries from the binding vector.
    // The geometry, transforms and skin palette remain resident.
    _PreparedKnown=false;
    if(_VegetationCells.empty())_OpaqueDrawOrderKnown=false;
    if(!sameBindings) {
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
    for(const auto& change:changes) {
        const auto id=change.ObjectID;
        if(change.Kind!=RenderObjectChangeKind::Transform) {
            const auto found=_SceneObjectIndices.find(id);
            if(change.Kind==RenderObjectChangeKind::Layer) {
                const auto* node=_Runtime.QueryGameObject(id);
                if(!node||node->GetScene()!=&scene)return false;
                const auto layer=node->GetLayer();
                const bool included=(_ObjectCullingMask&(1u<<layer))!=0;
                // The slot set includes dormant meshes. A filtered reader
                // cannot infer re-entry by scanning its existing draws alone.
                if(included!=(found!=_SceneObjectIndices.end())) {
                    GAMESPROUT_FRAME_COUNT(Runtime,"render/layer_membership_changed",1);
                    return false;
                }
                if(!included)continue;
                if(found->second==InvalidTransformIndex)return false;
                auto& draw=draws[found->second];
                if(draw.Layer!=layer) {
                    draw.Layer=layer;
                    _PreparedKnown=false;
                    _OpaqueDrawOrderKnown=false;
                    // A static caster may just have left the light mask.
                    _ShadowValid=false;
                    _SpotShadowValid=false;
                }
                continue;
            }
            if(found==_SceneObjectIndices.end())continue;
            if(found->second==InvalidTransformIndex)return false;
            const auto* node=_Runtime.QueryGameObject(id);
            if(!node||node->GetScene()!=&scene)return false;
            auto& draw=draws[found->second];
            if(change.Kind==RenderObjectChangeKind::Mesh?!UpdateDrawMesh(draw,*node):!UpdateDrawRenderer(draw,*node))return false;
            // Resource lookups may invalidate the scene cache before the next change.
            if(!scene.HasSameRenderStructure(revision))return false;
            continue;
        }
        const auto rootBranch=_SceneTransformBranches.find(id);
        if(rootBranch==_SceneTransformBranches.end()||rootBranch->second.VisitedRevision==revision)continue;
        // Extract verified that the scene structure is unchanged. Commands
        // queued during rendering cannot release a node until Render returns.
        const auto* root=rootBranch->second.Node;
        if(!_Runtime.IsInScene(root))return false;
        pending.push_back(&rootBranch->second);
        while(!pending.empty()) {
            auto* branch=pending.back();pending.pop_back();
            const auto* node=branch->Node;
            branch->VisitedRevision=revision;
            if(branch->Vegetation&&!MoveVegetation(*branch->Vegetation,
                node->Object->GetTransform()->GetPresentationWorldMatrix(),preparedFrustum))return false;
            if(branch->DrawIndex) {
                // Crossing the singular-transform boundary changes extraction
                // membership and diagnostics. Rebuild only for that case.
                if(*branch->DrawIndex==InvalidTransformIndex)return false;
                auto& draw=draws[*branch->DrawIndex];
                if(shareTransforms) {
                    auto*& shared=branch->SharedTransform;
                    if(!shared)shared=scene.BindRenderObjectTransform(*node);
                    else if(shared->Revision!=scene.GetRenderRevision()&&!scene.RefreshRenderObjectTransform(*shared,*node))return false;
                    if(!shared||!UpdateDrawTransform(draw,shared->Value,preparedFrustum))return false;
                } else if(const auto* transform=node->BuiltinTransform;transform&&!_Runtime.HasPresentationOverrides()) {
                    if(!UpdateDrawTransform(draw,transform->ResolveBuiltinWorldMatrix(),preparedFrustum))return false;
                } else if(!UpdateDrawTransform(draw,node->Object->GetTransform()->GetPresentationWorldMatrix(),preparedFrustum))return false;
            }
            for(auto* child=branch->FirstChild;child;child=child->NextSibling)
                if(child->VisitedRevision!=revision)pending.push_back(child);
        }
    }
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
        const GameObjectState* node=nullptr;
        if(!shareTransforms||meshChanges||rendererChanges) {
            node=_Runtime.Find(draw.ObjectID);
            if(!_Runtime.IsInScene(node)||node->SceneOwner!=&scene||(meshChanges&&!UpdateDrawMesh(draw,*node->Object))||
               (rendererChanges&&!UpdateDrawRenderer(draw,*node->Object)))return false;
        }
        if(draw.Inactive)continue;
        if(shareTransforms) {
            const auto* transform=scene.GetRenderObjectTransform(draw.ObjectID,node);
            if(!transform||!UpdateDrawTransform(draw,*transform,preparedFrustum))return false;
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
    if(_ObjectAuthoringBatch==_Runtime._NextAuthoringBatch)return true;
    // A command batch can release a cached node or component. Rebind by ID
    // before using pointers again. UI-only and unrelated edits keep the draw snapshot.
    for(auto& [id,branch]:_SceneTransformBranches) {
        const auto* node=_Runtime.Find(id);
        if(!node||node->SceneOwner!=&scene)return false;
        branch.Node=node;
    }
    for(auto& skin:_SkinnedDraws) {
        skin.SnapshotSkin=nullptr;
        skin.SnapshotMesh=nullptr;
    }
    _ObjectAuthoringBatch=_Runtime._NextAuthoringBatch;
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
    auto [entry,added]=_SceneTransformBranches.try_emplace(node.ID);
    auto* branch=&entry->second;
    auto& drawBranch=*branch;
    branch->Node=&node;
    branch->SharedTransform=transform;
    // Retain just the paths to eligible draws, including singular ones.
    // Map element addresses survive rehashes as the snapshot is built.
    for(auto* parent=node.Parent;added&&parent;parent=parent->Parent) {
        auto [parentEntry,parentAdded]=_SceneTransformBranches.try_emplace(parent->ID);
        auto* parentBranch=&parentEntry->second;
        parentBranch->Node=parent;
        branch->NextSibling=parentBranch->FirstChild;
        parentBranch->FirstChild=branch;
        branch=parentBranch;
        added=parentAdded;
    }
    return drawBranch;
}

Renderer::DrawObject Renderer::ExtractMeshDraw(IGameObject& object,const IMeshComponent& mesh,
    const IMeshRendererComponent& renderer,const RenderObjectTransform& transform,bool inactive) {
    DrawObject data;
    data.ObjectID=object.GetInstanceID();data.Layer=object.GetLayer();data.Name=object.GetName();
    data.Inactive=inactive;
    data.ShadowMode=renderer.GetShadowCastingMode();
    data.ReceiveShadows=renderer.GetReceiveShadows();
    data.Skinned=object.GetComponent<ISkinnedMeshRendererComponent>()!=nullptr;
    data.StaticShadowCaster=!data.Skinned&&
        (object.GetStaticFlags()&StaticFlags::ShadowCasterStatic)!=StaticFlags::None;
    SetDrawTransform(data,transform);
    data.Mesh=mesh.GetMesh();
    data.Materials.reserve(renderer.GetMaterialCount());
    for(std::size_t slot=0;slot<renderer.GetMaterialCount();++slot)data.Materials.push_back(renderer.GetMaterial(slot));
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
    _SkinPaletteLayoutDirty=true;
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
    if(sameStructure&&(!refreshCells||_ExtractionDiagnostic.empty())&&
        (!scene.HasMeshAttachments(_ObjectSceneRevision)||InsertAttachedMeshes(scene))) {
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
            return true;
        }
    }
    GAMESPROUT_FRAME_SCOPE(Runtime, "render/extract_rebuild");
    if(!known)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_cold",1);
    else if(!sameView)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_view",1);
    else if(!sameRevision)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_structure",1);
    else if(!sameStructure)GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_bindings",1);
    else GAMESPROUT_FRAME_COUNT(Runtime,"render/rebuild_refresh",1);
    _ObjectSnapshotKnown=false;
    _PreparedKnown=false;
    _OpaqueDrawOrderKnown=false;
    _ChangedInstanceTransforms.clear();
    _SkinnedDraws.clear();
    _SkinPaletteLayoutDirty=true;
    objects.clear();
    _VegetationCells.clear();
    _StreamHosts.clear();
    _StreamScratch.clear();
    _VegetationStream.Begin();
    _SceneObjectIndices.clear();
    _SceneTransformBranches.clear();
    const auto skippedBefore=_Statistics.SkippedObjects;
    const auto diagnosticBefore=_Error.size();
    // A lone renderer already owns the previous transform and can compare it
    // directly. Only pay for the scene lookup when another renderer can reuse it.
    const bool shareTransforms=_ResourceCache.Leases>1||_Runtime._RenderResourceCaches.size()>1;
    ++_Statistics.SceneSnapshotRebuilds;
    std::vector<const GameObjectState*> pending{&scene.State()};
    while(!pending.empty()) {
        const auto* node=pending.back();pending.pop_back();
        auto* object=node->Object;
        for(std::size_t index=node->Children.size();index>0;--index)pending.push_back(node->Children[index-1]);
        auto* renderer=object->GetComponent<IMeshRendererComponent>();
        auto* vegetation=object->GetComponent<ITerrainVegetationComponent>();
        if(!renderer&&!vegetation) continue;
        if((object->GetStaticFlags()&view.RequiredStaticFlags)!=view.RequiredStaticFlags)continue;
        auto* mesh=object->GetComponent<IMeshComponent>();
        const bool drawMesh=renderer&&renderer->IsVisible()&&mesh;
        // Keep a dormant slot even if a formerly non-leaf node loses its
        // last non-rendering child without changing scene render structure.
        const bool inactive=!object->IsActiveInHierarchy();
        const bool retainInactive=drawMesh&&RetainsInactiveMesh(*node);
        if((!drawMesh&&!vegetation)||(inactive&&!retainInactive)||!(mask&(1u<<object->GetLayer()))) {
            ++_Statistics.SkippedObjects;continue;
        }
        auto* sharedTransform=shareTransforms?scene.BindRenderObjectTransform(*node):nullptr;
        const auto transform=sharedTransform?sharedTransform->Value:[&] {
            const auto* component=object->GetTransform();
            return component?RenderObjectTransform::FromModel(component->GetPresentationWorldMatrix()):RenderObjectTransform{};
        }();
        auto* drawBranch=&BindDrawBranch(*node,sharedTransform);
        if(!transform.Valid) {
            drawBranch->DrawIndex=InvalidTransformIndex;
            _SceneObjectIndices.emplace(node->ID,InvalidTransformIndex);
            ++_Statistics.SkippedObjects;if(!inactive)Diagnostic("Skipped singular/nonfinite mesh transform: "+object->GetName());continue;
        }
        if(vegetation) {
            std::string error;
            const auto& binding=vegetation->GetData();
            if(!binding.Cell.Guid.empty())_StreamHosts.push_back({node->ID,objects.size()});
            if(const auto* data=_VegetationStream.Resolve(node->ID,binding,transform.Model,eye,_Resources,error)) {
                auto& cell=_VegetationCells[node->ID];
                drawBranch->Vegetation=&cell;
                if(!binding.Cell.Guid.empty()) {
                    cell.CellKey=binding.Cell;
                    cell.PrototypeKey=data->Prototype;
                    cell.CellRevision=_Resources.GetResourceRevision(binding.Cell);
                    cell.PrototypeRevision=_Resources.GetResourceRevision(data->Prototype);
                }
                if(!AppendVegetation(cell,*data,*object,transform.Model)){_VegetationStream.End();return false;}
            } else if(!error.empty()) {
                ++_Statistics.SkippedObjects;
                Diagnostic(error);
            }
        }
        if(!drawMesh)continue;
        drawBranch->DrawIndex=objects.size();
        auto data=ExtractMeshDraw(*object,*mesh,*renderer,transform,inactive);
        if(objects.size()>=std::numeric_limits<std::uint32_t>::max())
            return Fail("Scene exceeds the renderer instance index range");
        data.InstanceIndex=static_cast<std::uint32_t>(objects.size());
        data.MeshSlot=data.InstanceIndex;
        _SceneObjectIndices.emplace(data.ObjectID,objects.size());
        if(data.Skinned) {
            data.SkinStateIndex=_SkinnedDraws.size();
            _SkinnedDraws.push_back({objects.size(),{}});
        }
        objects.push_back(std::move(data));
    }
    _VegetationStream.End();
    if(_VegetationStream.Empty())std::vector<DrawObject>().swap(_StreamScratch);
    if(!LayoutResidentInstances(!_VegetationStream.Empty()))return false;
    _ObjectSceneID=sceneID;_ObjectSceneRevision=revision;_ObjectCullingMask=mask;
    _ObjectAuthoringBatch=_Runtime._NextAuthoringBatch;
    _ObjectRequiredStaticFlags=view.RequiredStaticFlags;
    _ExtractionSkipped=_Statistics.SkippedObjects-skippedBefore;
    _ExtractionDiagnostic=_Error.substr(diagnosticBefore);
    if(!_ExtractionDiagnostic.empty()&&_ExtractionDiagnostic.front()=='\n')_ExtractionDiagnostic.erase(0,1);
    _ObjectSnapshotKnown=true;
    return true;
}
}
