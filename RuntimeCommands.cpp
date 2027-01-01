#include "GRuntime.h"
#include "../Tools/FrameTiming.h"
#include "GameObject.h"
#include "Scene.h"
#include "RuntimeMath.h"
#include "Components/ComponentFactory.h"
#include "Components/TransformComponent.h"
#include <algorithm>

namespace GRuntime {
void Runtime::EndOperation() noexcept {
    if (_Depth) --_Depth;
    if (!_Depth && !_Flushing) FlushCommands();
}
bool Runtime::CanReparent(GameObjectState& child,GameObjectState* parent,bool keepWorld,Mat4d* local) const {
    if(child.IsSceneRoot() || &child==parent) return false;
    if(parent && child.SceneOwner && parent->SceneOwner && child.SceneOwner!=parent->SceneOwner) return false;
    if(parent && parent->SceneOwner) {
        std::vector<const GameObjectState*> subtree{&child};
        for(std::size_t index=0;index<subtree.size();++index) {
            // A retained subtree may be detached for undo. Its internal links
            // stay valid, but it cannot leave a live peer in another scene.
            const auto* node=subtree[index];
            if(!node->SceneOwner && _Deformations) {
                const auto foreign=[&](std::uint64_t id) {
                    const auto* peer=id ? Find(id):nullptr;
                    return peer && peer->SceneOwner && peer->SceneOwner!=parent->SceneOwner;
                };
                const auto& links=*_Deformations;
                if(const auto it=links.Followers.find(node->ID);it!=links.Followers.end() &&
                   std::any_of(it->second.begin(),it->second.end(),foreign))return false;
                if(const auto* renderer=node->Object->GetComponent<IMeshRendererComponent>()) {
                    if(const auto* surface=renderer->GetSurfaceBinding();surface && foreign(surface->SourceObjectID))return false;
                    if(const auto it=links.Drivers.find(node->ID);it!=links.Drivers.end() && foreign(it->second))return false;
                }
                if(_AnimationObjects.contains(node->ID))
                    for(const auto& [target,animator]:links.Drivers)
                        if(animator==node->ID && foreign(target))return false;
            }
            const auto identity=_ObjectFileIDs.find(subtree[index]->ID);
            if(identity!=_ObjectFileIDs.end() && identity->second.SceneID!=parent->SceneOwner->GetInstanceID()) return false;
            // Components can be bound independently of their owner's FileID.
            if(identity==_ObjectFileIDs.end() && !subtree[index]->SceneOwner && !_ComponentFileIDs.empty())
                for(const auto& entry:subtree[index]->Components) {
                    const auto component=_ComponentFileIDs.find(entry.Pointer);
                    if(component!=_ComponentFileIDs.end() && component->second.SceneID!=parent->SceneOwner->GetInstanceID())return false;
                }
            subtree.insert(subtree.end(),subtree[index]->Children.begin(),subtree[index]->Children.end());
        }
    }
    for (GameObjectState* ancestor=parent;ancestor;ancestor=ancestor->Parent) if (ancestor==&child) return false;
    if (!keepWorld) return true;
    try {
        Mat4d inverse;
        if(parent && !RuntimeMath::TryInverseAffine(parent->Object->GetTransform()->GetWorldMatrix(),inverse)) return false;
        const Mat4d candidate=inverse*child.Object->GetTransform()->GetWorldMatrix();
        Vector3d position; Vector3 scale;Quaternion rotation;
        if(!RuntimeMath::TryDecomposeTRS(candidate,position,rotation,scale)) return false;
        if(local) *local=candidate;
        return true;
    } catch (...) { return false; }
}
bool Runtime::RequestReparent(GameObjectState* child,GameObjectState* parent,bool keepWorld) {
    if(!IsUsable(child) || (parent && !IsUsable(parent))) return false;
    // Only the private template builder can synchronously link newly allocated
    // nodes. Older nodes and all unrelated commands retain the outer barrier.
    if(_PrefabAssemblyBase&&child->ID>_PrefabAssemblyBase)
        return ReparentNow(*child,parent,keepWorld);
    const bool pendingMove=std::any_of(_Commands.begin(),_Commands.end(),[&](const Command& command){
        return command.ObjectID==child->ID && (command.Type==CommandType::Reparent || command.Type==CommandType::Attach);
    });
    if(child->IsSceneRoot()) return false;
    if(child->Parent==parent && !pendingMove) return true;
    if(!CanReparent(*child,parent,keepWorld)) return false;
    _Commands.push_back({CommandType::Reparent,child->ID,parent?parent->ID:0,keepWorld});
    return true;
}
bool Runtime::ReparentNow(GameObjectState& child,GameObjectState* parent,bool keepWorld) {
    if(!IsUsable(&child) || (parent && !IsUsable(parent))) return false;
    if(child.Parent==parent) {child.PendingAttach=false;return true;}
    Mat4d local;
    if(!CanReparent(child,parent,keepWorld,&local)) return false;
    // Geometric vector growth is intentional; reserve(size+1) on every append
    // reallocates and copies the entire sibling array for wide imported scenes.
    if(parent&&parent->Children.size()==parent->Children.capacity())
        parent->Children.reserve(std::max(std::size_t{4},parent->Children.size()*2));
    std::vector<GameObjectState*> subtree{&child};
    for(std::size_t index=0;index<subtree.size();++index)
        subtree.insert(subtree.end(),subtree[index]->Children.begin(),subtree[index]->Children.end());
    const bool wasInScene=IsInScene(&child);
    const bool willBeInScene=parent && IsInScene(parent);
    Scene* oldScene=child.SceneOwner;
    Scene* newScene=parent?parent->SceneOwner:nullptr;
    if(keepWorld && !SetLocalTransform(child.Object->GetTransform(),local)) return false;
    if(!willBeInScene) for(auto* node:subtree) _DetachedObjects.insert(node->ID);
    if(wasInScene)ResetPhysicsPresentation(oldScene->GetInstanceID(),&child);
    if(wasInScene&&!willBeInScene)InvalidateDetachedScriptReferences(oldScene);
    const auto oldParent=child.Parent?child.Parent->ID:0;
    if(child.Parent) std::erase(child.Parent->Children,&child);
    if(wasInScene && !willBeInScene) for(auto* node:subtree) {
        Notify(*node,SceneNodeEventType::Destroy);
        if(oldScene) oldScene->ClearMainCameraForNode(node->ID);
    }
    if(parent) {
        child.SiblingHint=static_cast<std::uint32_t>(parent->Children.size());
        parent->Children.push_back(&child);
        child.DetachedHeld=false;
    }
    child.Parent=parent;child.PendingAttach=false;child.Initializing=false;
    if(auto* transform=dynamic_cast<TransformComponent*>(child.Object->GetTransform()))
        transform->_WorldMatrixChangeEpoch=0;
    InvalidateTransforms();
    for(auto* node:subtree) {
        node->SceneOwner=newScene;
        if(willBeInScene) _DetachedObjects.erase(node->ID);
    }
    if(willBeInScene) {
        if(!wasInScene) for(auto* node:subtree) Notify(*node,SceneNodeEventType::Create);
        else Notify(child,SceneNodeEventType::Reparent,"",oldParent);
        QueueObjectInitialization(child,true);
        RefreshScriptObjectReferences();
    }
    return true;
}
bool Runtime::RequestDestroy(GameObjectState* object,bool scene) {
    if(!object || _ShuttingDown || object->Destroying) return false;
    if(object->PendingDestroy) return true;
    if(!IsUsable(object) || object->IsSceneRoot()!=scene) return false;
    _Commands.push_back({scene?CommandType::DestroyScene:CommandType::DestroyObject,object->ID});
    object->PendingDestroy=true;
    NotifyPhysicsChange(*object,SceneNodeEventType::Destroy,"");
    return true;
}
bool Runtime::RequestRemoveComponent(GameObjectState* object,IComponent* component,std::uint64_t serial) {
    if(!IsUsable(object)) return false;
    Command command{CommandType::RemoveComponent,object->ID};
    command.Component=component;command.Serial=serial;
    _Commands.push_back(command);
    NotifyPhysicsChange(*object,SceneNodeEventType::ComponentRemoved,component->GetTypeName());
    return true;
}
void Runtime::DestroyNow(GameObjectState& state) {
    GAMESPROUT_FRAME_SCOPE(Runtime,"lifecycle/destroy_subtree");
    // 关闭场景时先释放直属子树，再回收尚未挂载的同场景对象。
    if(state.IsSceneRoot()) {
        while(!state.Children.empty())DestroyNow(*state.Children.back());
        // A partial construction can own detached/pending objects. Freeze their
        // IDs once, rather than rescanning all Runtime scenes for each child.
        std::vector<std::uint64_t> detached;
        for(const auto& [id,node]:_Nodes)
            if(node!=&state&&node->SceneOwner==state.SceneOwner)detached.push_back(id);
        for(const auto id:detached)if(auto* other=Find(id);other&&other->SceneOwner==state.SceneOwner)DestroyNow(*other);
    }
    GameObjectState* current=&state;
    for (;;) {
        if(!current->Children.empty()) {current=current->Children.back();continue;}
        const bool finished=current==&state;
        GameObjectState* parent=current->Parent;
        IGameObject* object=current->Object;
        if(current->SceneOwner) current->SceneOwner->ClearMainCameraForNode(current->ID);
        Notify(*current,SceneNodeEventType::Destroy);
        current->Destroying=true;
        {
            GAMESPROUT_FRAME_SCOPE(Runtime,"lifecycle/invalidate_object");
            InvalidateScriptObjectReferences(object);
        }
        ForgetSceneObjectIdentity(current->ID);
        ForgetObjectAnimationBindings(current->ID);
        _PropertyObservations.erase(current->ID);
        {
            GAMESPROUT_FRAME_SCOPE(Runtime,"lifecycle/release_components");
            GAMESPROUT_FRAME_COUNT(Runtime,"lifecycle/released_components",current->Components.size());
            current->ReleaseComponents();
        }
        if(parent) {
            if(!parent->Children.empty()&&parent->Children.back()==current)parent->Children.pop_back();
            else std::erase(parent->Children,current);
        }
        if(current->IsSceneRoot()) {
            ReleasePhysicsScene(current->ID);
            std::erase(_Scenes,current->SceneOwner);
        }
        ForgetObjectTag(*current);
        _DetachedObjects.erase(current->ID);
        _Nodes.erase(current->ID);
        _ByPointer.erase(object);
        delete object;
        if(finished) break;
        current=parent;
    }
}
void Runtime::FlushCommands() noexcept {
    if(_Flushing || _Depth || _Commands.empty()) return;
    _Flushing=true;
    _CommandAuthoringBatch=_ConstructionDepth?_ConstructionAuthoringBatch:++_NextAuthoringBatch;
    while(!_Commands.empty()) {
        const Command command=_Commands.front();_Commands.pop_front();
        GameObjectState* object=Find(command.ObjectID);
        if(!object) continue;
        try {
            bool success=true;
            switch(command.Type) {
            case CommandType::Attach: {
                GameObjectState* parent=Find(command.ParentID);
                success=parent && ReparentNow(*object,parent,false);
                if(!success) {object->PendingAttach=false;object->SceneOwner=nullptr;}
                break;
            }
            case CommandType::Reparent: {
                GameObjectState* parent=Find(command.ParentID);
                success=(!command.ParentID || parent) && ReparentNow(*object,parent,command.KeepWorld);
                break;
            }
            case CommandType::DestroyObject:
            case CommandType::DestroyScene: DestroyNow(*object);break;
            case CommandType::RemoveComponent: object->RemoveComponentNow(command.Component,command.Serial);break;
            }
            if(!success && Find(command.ObjectID)) Notify(*object,SceneNodeEventType::OperationFailed);
        } catch (...) {
            if(GameObjectState* remaining=Find(command.ObjectID)) {
                if(remaining->PendingDestroy)
                    NotifyPhysicsChange(*remaining,SceneNodeEventType::Destroy,"");
                remaining->PendingDestroy=false;
                Notify(*remaining,SceneNodeEventType::OperationFailed);
                if(command.Type==CommandType::Attach) DestroyNow(*remaining);
            }
        }
    }
    _CommandAuthoringBatch=0;
    _Flushing=false;
}
}
