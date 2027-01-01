#include "GRuntime.h"
#include "GameObject.h"
#include "Scene.h"
#include "Components/ScriptComponent.h"
#include "Components/TransformComponent.h"
#include "Renderer/RuntimeRetainedMesh.h"
#include "../Tools/FrameTiming.h"
#include <algorithm>
#include <limits>
#include <string_view>

namespace GRuntime {
namespace {
bool IsWorldRenderComponent(const std::type_info& type) {
    return type == typeid(IMeshRendererComponent) || type == typeid(ITerrainVegetationComponent) ||
        type == typeid(ILightComponent);
}

bool HasWorldRenderer(const GameObjectState& object) {
    return std::any_of(object.Components.begin(), object.Components.end(), [](const auto& component) {
        const auto& type = component.Pointer->GetComponentType();
        return IsWorldRenderComponent(type) || type == typeid(IAnimatorComponent);
    });
}

bool LayerAffectsWorldSnapshot(const GameObjectState& object) {
    // Layers belong to the renderer's owner. Descendants have their own
    // layers, and the layer of a bone or animation driver does not bind a pose.
    for (const auto& entry : object.Components) {
        if (entry.Pointer == object.BuiltinTransform) continue;
        if (entry.BuiltinType) {
            if (IsWorldRenderComponent(*entry.BuiltinType)) return true;
        } else if (typeid(*entry.Pointer) == typeid(ScriptComponent)) {
            // Match GetComponent's native script lookup by ID. Never start
            // a script or search the whole catalog for each interface.
            const auto& script = *static_cast<const ScriptComponent*>(entry.Pointer);
            if (entry.PendingRemove || !script.PeekNativeInstance()) continue;
            const auto* registration = object.Owner.FindScriptType(script.GetScriptTypeID());
            if (registration && IsWorldRenderComponent(*registration->CppType) && script.GetNativeInstance()) return true;
        } else if (IsWorldRenderComponent(entry.Pointer->GetComponentType())) return true;
    }
    return false;
}

bool SubtreeHasWorldRenderer(const GameObjectState& object) {
    if (HasWorldRenderer(object)) return true;
    std::vector<const GameObjectState*> pending(object.Children.begin(), object.Children.end());
    while (!pending.empty()) {
        const auto* child = pending.back();
        pending.pop_back();
        if (HasWorldRenderer(*child)) return true;
        pending.insert(pending.end(), child->Children.begin(), child->Children.end());
    }
    return false;
}

// Mesh-only hierarchies can change visibility in place, including attachments
// below bones. Keep the structural path for lights, vegetation and any renderer
// which could have been omitted by a cold extraction while inactive.
bool UpdateMeshVisibility(GameObjectState& root) {
    const auto retained=[](const GameObjectState& node) {
        return RetainsInactiveMesh(node) && node.Object->GetComponent<IMeshComponent>() &&
            node.Object->GetComponent<IMeshRendererComponent>();
    };
    if(root.Children.empty()) {
        if(!retained(root))return false;
        root.SceneOwner->InvalidateRenderSnapshot(root.ID,RenderObjectChangeKind::Renderer);
        return true;
    }
    std::vector<const GameObjectState*> pending{&root};
    std::vector<std::uint64_t> meshes;
    while(!pending.empty()) {
        const auto* node=pending.back();pending.pop_back();
        if(node->Object->GetComponent<ILightComponent>()||node->Object->GetComponent<ITerrainVegetationComponent>())return false;
        if(node->Object->GetComponent<IMeshRendererComponent>()) {
            if(!retained(*node))return false;
            meshes.push_back(node->ID);
        }
        pending.insert(pending.end(),node->Children.begin(),node->Children.end());
    }
    for(const auto id:meshes)root.SceneOwner->InvalidateRenderSnapshot(id,RenderObjectChangeKind::Renderer);
    return !meshes.empty();
}

bool AffectsWorldSnapshot(const GameObjectState& object, SceneNodeEventType type) {
    switch (type) {
    case SceneNodeEventType::LayerChanged:
        return LayerAffectsWorldSnapshot(object);
    case SceneNodeEventType::Create:
    case SceneNodeEventType::Destroy:
        // Attach/detach emit per-node events, including each descendant.
    case SceneNodeEventType::StaticFlagsChanged:
        return HasWorldRenderer(object);
    case SceneNodeEventType::Reparent:
    case SceneNodeEventType::ActiveChanged:
    case SceneNodeEventType::SiblingOrderChanged:
        return SubtreeHasWorldRenderer(object);
    default:
        return true;
    }
}

// Physics may reset presentation on this branch, but these components do
// not contribute a draw. On a mesh, a membership change can still affect
// RetainsInactiveMesh: a cold viewport may not have reserved a dormant slot.
bool CanRefreshBranch(const GameObjectState& object,SceneNodeEventType type,std::string_view component) {
    if(type!=SceneNodeEventType::ComponentChanged&&type!=SceneNodeEventType::ComponentAdded&&
       type!=SceneNodeEventType::ComponentRemoved)return false;
    if(component!="GRuntime.Camera"&&component!="GRuntime.ScriptComponent"&&component!="GRuntime.Rigidbody"&&
       component!="GRuntime.BoxCollider"&&component!="GRuntime.SphereCollider"&&
       component!="GRuntime.CapsuleCollider"&&component!="GRuntime.MeshCollider")return false;
    return type==SceneNodeEventType::ComponentChanged||!object.Object->GetComponent<IMeshRendererComponent>();
}

void CountStructureChange(SceneNodeEventType type,std::string_view component) {
#if defined(_WIN32) && !defined(GAMESPROUT_TRACY_ENABLED)
    if(!GameSproutFrameTiming::Runtime())return;
#endif
    switch(type) {
    case SceneNodeEventType::Create:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_create",1);break;
    case SceneNodeEventType::Destroy:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_destroy",1);break;
    case SceneNodeEventType::ActiveChanged:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_active",1);break;
    case SceneNodeEventType::Reparent:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_reparent",1);break;
    case SceneNodeEventType::LayerChanged:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_layer",1);break;
    case SceneNodeEventType::SiblingOrderChanged:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_sibling",1);break;
    case SceneNodeEventType::StaticFlagsChanged:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_static",1);break;
    case SceneNodeEventType::MainCameraChanged:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_camera",1);break;
    case SceneNodeEventType::ComponentAdded:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_add",1);break;
    case SceneNodeEventType::ComponentRemoved:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_remove",1);break;
    case SceneNodeEventType::ComponentChanged:
        if(component=="GRuntime.MeshRenderer")GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_renderer",1);
        else if(component=="GRuntime.Animator")GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_animator",1);
        else if(component=="GRuntime.SkinnedMeshRenderer")GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_skin",1);
        else GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_component",1);
        break;
    default:GAMESPROUT_FRAME_COUNT(Runtime,"render/invalidate_other",1);break;
    }
}
}

void Runtime::NotifyTransformChange(GameObjectState& object) {
    if(object.Initializing||!IsInScene(&object))return;
    // The setter dirties the physics transform before publishing this event.
    // Only collider and rigid body edits require a physics structure update.
    auto& scene=*object.SceneOwner;
    const auto* screenCanvas=_UICanvasObjects.empty()?nullptr:FindUIScreenCanvasRoot(*object.Object);
    if(screenCanvas&&screenCanvas!=object.Object)scene.InvalidateUI();
    if(!screenCanvas||SubtreeHasWorldRenderer(object)||AffectsAnimationBindings(object,true))
        scene.InvalidateRenderSnapshot(object.ID);
    else scene.InvalidateVisual();
    RecordNodeChange(object,SceneNodeEventType::ComponentChanged,nullptr,0,true);
}

void Runtime::Notify(GameObjectState& object,SceneNodeEventType type,const char* component,std::uint64_t oldParent,
    bool rendererMaterialsOnly) {
    if(type==SceneNodeEventType::OperationFailed)_FixedStepFailed=true;
    if(_ShuttingDown || object.Initializing || !object.SceneOwner) return;
    if(type==SceneNodeEventType::Destroy) {
        // Explicit destruction has already set PendingDestroy, and detachment
        // emits the old scene's removal before clearing its parent/scene data.
        // Follow committed parents without treating those destruction flags as
        // membership loss; a merely intended scene on PendingAttach is not enough.
        const GameObjectState* root=&object;
        for(;;) {
            if(root->PendingAttach) return;
            if(!root->Parent) break;
            root=root->Parent;
        }
        if(root->Object!=object.SceneOwner || Find(root->Object)!=root) return;
    } else if(!IsInScene(&object)) return;
    NotifyPhysicsChange(object,type,component);
    if(type!=SceneNodeEventType::Rename && type!=SceneNodeEventType::TagChanged && type!=SceneNodeEventType::OperationFailed) {
        const std::string_view componentType = component ? component : "";
        const bool transform=type==SceneNodeEventType::ComponentChanged&&componentType=="GRuntime.Transform";
        const bool mesh=type==SceneNodeEventType::ComponentChanged&&componentType=="GRuntime.Mesh";
        const bool materials=rendererMaterialsOnly&&type==SceneNodeEventType::ComponentChanged&&
            componentType=="GRuntime.MeshRenderer";
        const auto* screenCanvas = transform && !_UICanvasObjects.empty() ? FindUIScreenCanvasRoot(*object.Object) : nullptr;
        if (screenCanvas && screenCanvas != object.Object)
            object.SceneOwner->InvalidateUI();
        if(componentType=="GRuntime.RectTransform" || componentType=="GRuntime.Canvas" ||
           componentType=="GRuntime.Image" || componentType=="GRuntime.Text" ||
           componentType=="GRuntime.Button") {
            object.SceneOwner->InvalidateUI();
            // Removing the last UI component can make a dormant mesh eligible
            // for incremental activation, even when extraction gave it no slot.
            if(type==SceneNodeEventType::ComponentRemoved && RetainsInactiveMesh(object,1) &&
               !object.Object->IsActiveInHierarchy() &&
               object.Object->GetComponent<IMeshComponent>() && object.Object->GetComponent<IMeshRendererComponent>()) {
                CountStructureChange(type,componentType);
                object.SceneOwner->InvalidateRenderSnapshot();
            }
        } else if(!transform&&!mesh&&!materials&&CanRefreshBranch(object,type,componentType)) {
            GAMESPROUT_FRAME_COUNT(Runtime,"render/refresh_non_drawing",1);
            object.SceneOwner->InvalidateRenderSnapshot(object.ID);
        } else {
            // Keep the viewport event for editor overlays even when this edit
            // leaves the shared world geometry, lighting and shadows intact.
            bool worldChanged = screenCanvas ? SubtreeHasWorldRenderer(object) : AffectsWorldSnapshot(object, type);
            if (!worldChanged && (type == SceneNodeEventType::Create || type == SceneNodeEventType::Destroy ||
                type == SceneNodeEventType::Reparent || screenCanvas)) {
                // An animator can bind to nodes outside its own hierarchy.
                // The bound bone may only have its intrinsic Transform.
                worldChanged=AffectsAnimationBindings(object,screenCanvas||type==SceneNodeEventType::Reparent);
            }
            if(worldChanged) {
                // Attach emits Create for every descendant, after its final
                // parent and components are known. Detach still invalidates all
                // bindings, including IDs reattached elsewhere in this frame.
                if(type==SceneNodeEventType::Create&&RetainsInactiveMesh(object)&&
                   object.Object->GetComponent<IMeshComponent>()&&object.Object->GetComponent<IMeshRendererComponent>()) {
                    object.SceneOwner->InvalidateRenderSnapshot(object.ID,RenderObjectChangeKind::MeshAttached);
                } else if(type==SceneNodeEventType::Create&&object.BuiltinTransform&&
                          (object.Components.size()==1||(object.Components.size()==2&&object.Object->GetComponent<IAnimatorComponent>()))) {
                    // Attaching a bound bone or Animator can affect an existing
                    // palette. Neither owns a draw or light slot. Each mesh in
                    // this subtree reports its own Create event separately.
                    object.SceneOwner->InvalidateRenderSnapshot(object.ID);
                } else if(type==SceneNodeEventType::LayerChanged&&RetainsInactiveMesh(object)&&
                          object.Object->GetComponent<IMeshRendererComponent>()&&object.Object->GetComponent<IMeshComponent>()) {
                    // Camera masks are viewport-local. Each reader checks final
                    // membership against its own draw slots before reusing them.
                    GAMESPROUT_FRAME_COUNT(Runtime,"render/refresh_layer",1);
                    object.SceneOwner->InvalidateRenderSnapshot(object.ID,RenderObjectChangeKind::Layer);
                } else if(type!=SceneNodeEventType::ActiveChanged||!UpdateMeshVisibility(object)) {
                    const auto kind=mesh?RenderObjectChangeKind::Mesh:
                        (materials?RenderObjectChangeKind::Renderer:RenderObjectChangeKind::Transform);
                    const bool incremental=transform||mesh||materials;
                    if(!incremental)CountStructureChange(type,componentType);
                    object.SceneOwner->InvalidateRenderSnapshot(incremental?object.ID:0,kind);
                }
            } else object.SceneOwner->InvalidateVisual();
            if (!_UICanvasObjects.empty() &&
                (type==SceneNodeEventType::Create || type==SceneNodeEventType::Destroy ||
                 type==SceneNodeEventType::Reparent || type==SceneNodeEventType::ActiveChanged ||
                 type==SceneNodeEventType::SiblingOrderChanged))
                object.SceneOwner->InvalidateUI();
        }
    }
    RecordNodeChange(object,type,component,oldParent);
}

void Runtime::RecordNodeChange(GameObjectState& object,SceneNodeEventType type,const char* component,
    std::uint64_t oldParent,bool builtinTransform) {
    const auto authoringBatch=_ConstructionDepth?_ConstructionAuthoringBatch:_CommandAuthoringBatch;
    object.SceneOwner->RecordAuthoringChange(object.ID,type,component,authoringBatch,builtinTransform);
    if(object.HasPropertyObservers)MarkObjectPropertiesChanged(object.ID,RuntimePropertyChange::Authored);
    // A listener registered after this edit never receives its notification.
    if(_Listeners.empty())return;
    // 通知失败不能破坏已提交的对象/组件状态，事件本身不借用节点或组件指针。
    try {
        SceneNodeEvent event;
        event.Type=type;
        event.SceneID=object.SceneOwner->GetInstanceID();
        event.ObjectID=object.ID;
        event.ParentID=object.Parent?object.Parent->ID:0;
        event.OldParentID=oldParent;
        event.Name=object.Name;
        if(component)event.ComponentType=component;
        if(type==SceneNodeEventType::OperationFailed) event.Error="Deferred operation no longer satisfies hierarchy/transform constraints";
        _Events.push_back({++_EventSequence,std::move(event),builtinTransform});
    } catch (...) {}
}
bool Runtime::RegisterListener(IRuntimeListener* listener) {
    if(!listener || _ShuttingDown || _NextListener==std::numeric_limits<std::uint64_t>::max()) return false;
    for(const auto& entry:_Listeners) if(entry.second.Pointer==listener) return false;
    _Listeners.emplace(++_NextListener,Listener{listener,_EventSequence,_AnimationSequence});
    return true;
}
void Runtime::UnregisterListener(IRuntimeListener* listener) {
    for(auto it=_Listeners.begin();it!=_Listeners.end();) {
        if(it->second.Pointer==listener) it=_Listeners.erase(it);else ++it;
    }
}
void Runtime::DispatchEvents() {
    // Providers and graphics caches are owner-thread objects. Advance only
    // scenes that have work, before taking the fixed callback batch.
    if (_HasRenderPreparation) {
        _HasRenderPreparation=false;
        RuntimeOperation operation(*this);
        for (auto* scene : _Scenes)
            if (!scene->_PendingRenderChanges.empty()) scene->ProgressRenderChanges();
    }
    decltype(_RenderChangeEvents) changes;
    changes.swap(_RenderChangeEvents);
    // 固定本轮批次；回调产生的新通知保留到下一次 Update，避免无限递归派发。
    std::deque<EventRecord> batch;
    batch.swap(_Events);
    struct NodeListener {std::uint64_t ID;IRuntimeListener* Pointer;std::uint64_t AfterSequence;};
    std::vector<NodeListener> nodeListeners;
    const auto lastListener=_NextListener;
    if(!batch.empty() || !changes.empty()) {
        nodeListeners.reserve(_Listeners.size());
        for(const auto& [id,listener]:_Listeners)
            nodeListeners.push_back({id,listener.Pointer,listener.AfterSequence});
    }
    // Keep the fixed built-in component name out of each queued record. The
    // dispatched value still carries an owned string for callers that copy it.
    std::string transformType;
    for(auto& record:batch) {
        if(std::any_of(_ParkedScenes.begin(),_ParkedScenes.end(),[&](const auto* scene) {
            return scene->GetInstanceID()==record.Event.SceneID;
        }))continue;
        if(record.BuiltinTransform) {
            try {
                if(transformType.empty())transformType=TransformComponent::TypeName;
            } catch (...) {continue;}
            record.Event.ComponentType.swap(transformType);
        }
        RuntimeOperation operation(*this);
        // A registration made by this batch starts after its newest sequence.
        // Listener IDs never repeat. Resolve by ID after any change to the
        // registrations, since an earlier callback can unregister a listener.
        for(const auto& listener:nodeListeners) {
            if(record.Sequence<=listener.AfterSequence)continue;
            IRuntimeListener* target;
            if(_NextListener!=lastListener || _Listeners.size()!=nodeListeners.size()) {
                const auto found=_Listeners.find(listener.ID);
                if(found==_Listeners.end())continue;
                target=found->second.Pointer;
            } else target=listener.Pointer;
            try {target->OnSceneNodeEvent(record.Event);} catch (...) {}
        }
        if(record.BuiltinTransform)record.Event.ComponentType.swap(transformType);
    }
    for (const auto& [sequence,event] : changes) {
        auto* scene=Find(event.Ticket.Scene);
        if (!IsInScene(scene)) continue;
        RuntimeOperation operation(*this);
        for (const auto& listener : nodeListeners) {
            if (sequence<=listener.AfterSequence) continue;
            const auto it=_Listeners.find(listener.ID);
            if (it==_Listeners.end()) continue;
            try { it->second.Pointer->OnRenderChangeEvent(event); } catch (...) {}
        }
    }
    // Snapshot identities before calling listeners; callbacks may unsubscribe or
    // request deferred destruction. Clear first so newly invalidated poses wait
    // for the next boundary rather than recursively notifying this one.
    std::vector<std::uint64_t> visualScenes;
    for(std::size_t index=0;index<GetSceneCount();++index)
        if(auto* scene=dynamic_cast<Scene*>(GetScene(index));scene&&scene->TakeVisualInvalidation())
            visualScenes.push_back(scene->GetInstanceID());
    for(const auto sceneID:visualScenes) {
        if(!Find(sceneID))continue;
        std::vector<std::uint64_t> listeners;
        for(const auto& entry:_Listeners)listeners.push_back(entry.first);
        RuntimeOperation operation(*this);
        for(const auto id:listeners) {
            const auto found=_Listeners.find(id);
            if(found==_Listeners.end())continue;
            try {found->second.Pointer->OnSceneVisualChanged(sceneID);}catch(...) {}
        }
    }
}
}
