#include "RuntimePhysicsSystem.h"
#include "Components/TransformComponent.h"
#include "GameObject.h"
#include <memory>
#include <set>

namespace GRuntime {
namespace {
void ClearBodyState(RigidbodyComponent &body, bool keepPendingVelocity) {
    if (!keepPendingVelocity || !body.LinearVelocityPending) {
        body.LinearVelocity = {};
        body.LinearVelocityPending = false;
    }
    if (!keepPendingVelocity || !body.AngularVelocityPending) {
        body.AngularVelocity = {};
        body.AngularVelocityPending = false;
    }
    body.Force = {};
    body.Impulse = {};
    body.HasTeleport = false;
    body.HasKinematicTarget = false;
    body.Sleeping = false;
    body.WakeRequested = false;
}
} // namespace
RuntimePhysicsSystem::~RuntimePhysicsSystem() {
    // EndExecution already resets the session. An edit-mode query can also
    // leave a live world. Retire only its bindings, including inactive nodes,
    // without traversing unrelated scenes or touching replacement components.
    for (auto &[scene, world] : _Worlds) {
        if (!world) continue;
        for (const auto &[id, record] : world->Bodies) {
            if (!record.ComponentID) continue;
            auto *node = _Runtime.Find(id);
            if (!node) continue;
            // The published pose belongs to the node even if its Rigidbody
            // was removed or replaced after the last synchronization.
            if (auto *transform = dynamic_cast<TransformComponent *>(node->Object->GetTransform()))
                transform->ClearPhysicsPose();
            for (const auto &entry : node->Components) {
                if (entry.Pointer->GetComponentInstanceID() != record.ComponentID) continue;
                if (auto *body = dynamic_cast<RigidbodyComponent *>(entry.Pointer))
                    ClearBodyState(*body, true);
                break;
            }
        }
        delete world;
    }
}
bool RuntimePhysicsSystem::HasPhysicsComponents(const GameObjectState &object) {
    if (object.BuiltinTransform && object.Components.size() == 1)
        return false;
    for (const auto &entry : object.Components)
        if (dynamic_cast<RigidbodyComponent *>(entry.Pointer) || dynamic_cast<PhysicsColliderState *>(entry.Pointer))
            return true;
    return false;
}
void RuntimePhysicsSystem::InvalidateScene(uint64_t scene, const GameObjectState &object, SceneNodeEventType type) {
    const auto found = _Worlds.find(scene);
    if (found == _Worlds.end() || !found->second)
        return;
    auto &world = *found->second;
    switch (type) {
    case SceneNodeEventType::Create:
        // Attaching a detached subtree emits Create for every node.
        if (!HasPhysicsComponents(object))
            return;
        [[fallthrough]];
    case SceneNodeEventType::ComponentAdded:
    case SceneNodeEventType::ComponentRemoved:
        world.PhysicsIndexValid = false;
        break;
    case SceneNodeEventType::Destroy:
    case SceneNodeEventType::Reparent:
    case SceneNodeEventType::ActiveChanged:
    case SceneNodeEventType::SiblingOrderChanged:
        if (world.PhysicsIndexValid && !world.PhysicsBranches.contains(object.ID))
            return;
        if (type != SceneNodeEventType::ActiveChanged)
            world.PhysicsIndexValid = false;
        // Preserve the original shape order until the next full synchronization.
        if (type == SceneNodeEventType::SiblingOrderChanged)
            return;
        break;
    case SceneNodeEventType::LayerChanged:
        // Collision layers belong to the shape's owner and are not inherited.
        if (!HasPhysicsComponents(object))
            return;
        break;
    default:
        break;
    }
    ++world.Revision;
}
void RuntimePhysicsSystem::InvalidateTransform(uint64_t scene, uint64_t object) {
    const auto found = _Worlds.find(scene);
    if (found != _Worlds.end() && found->second && found->second->StaticBodiesByTransform.contains(object))
        found->second->DirtyStaticTransforms.insert(object);
}
void RuntimePhysicsSystem::ForgetMissingScenes() {
    std::set<uint64_t> live;
    for (std::size_t i = 0; i < _Runtime.GetSceneCount(); ++i)
        live.insert(_Runtime.GetScene(i)->GetInstanceID());
    for (auto it = _Worlds.begin(); it != _Worlds.end();)
        if (!live.count(it->first)) {
            delete it->second;
            it = _Worlds.erase(it);
        } else
            ++it;
}
RuntimePhysicsSystem::SceneWorld *RuntimePhysicsSystem::EnsureWorld(IScene *scene, std::string &error) {
    auto *&world = _Worlds[scene->GetInstanceID()];
    if (!world) {
        auto next = std::make_unique<SceneWorld>();
        if (!next->Backend.Initialize(error, &_CookedMeshes, _Backend))
            return nullptr;
        world = next.release();
    }
    return world;
}
bool RuntimePhysicsSystem::Prepare(std::string &error) {
    error.clear();
    ForgetMissingScenes();
    for (std::size_t i = 0; i < _Runtime.GetSceneCount(); ++i) {
        IScene *scene = _Runtime.GetScene(i);
        if (!scene->IsSimulationEnabled())
            continue;
        auto *world = EnsureWorld(scene, error);
        if (!world) return false;
        if (!Synchronize(scene, *world, 0, error) || !PublishTransforms(*world, false, error))
            return false;
    }
    return true;
}
bool RuntimePhysicsSystem::Step(float delta, std::string &error) {
    error.clear();
    ForgetMissingScenes();
    // Step all worlds before entering user code; a callback cannot invalidate
    // a provider/world while another world is still being iterated.
    std::vector<GPhysics::Contact> notifications;
    for (std::size_t i = 0; i < _Runtime.GetSceneCount(); ++i) {
        IScene *scene = _Runtime.GetScene(i);
        if (!scene->IsSimulationEnabled())
            continue;
        auto *world = EnsureWorld(scene, error);
        if (!world) return false;
        if (!Synchronize(scene, *world, delta, error))
            return false;
        // A newly changed world still drains backend removals/Exit events once.
        // Stable static-only pairs cannot generate contacts or moving poses.
        if(world->DynamicBodies.empty() && !world->BackendNeedsStep)continue;
        std::vector<GPhysics::Contact> events;
        if (!world->Backend.Step(delta, events, error) || !PublishTransforms(*world, true, error))
            return false;
        world->BackendNeedsStep = false;
        if (notifications.empty())
            notifications.swap(events);
        else
            notifications.insert(notifications.end(), std::make_move_iterator(events.begin()),
                                 std::make_move_iterator(events.end()));
    }
    Dispatch(notifications);
    return true;
}
void RuntimePhysicsSystem::Reset() {
    // An inactive body's backend record may already have been removed. Clear
    // session state on all surviving nodes, including inactive hierarchies.
    std::vector<IGameObject*> pending;
    for (std::size_t i=0;i<_Runtime.GetSceneCount();++i) pending.push_back(_Runtime.GetScene(i));
    while (!pending.empty()) {
        auto* object=pending.back();pending.pop_back();
        for (std::size_t i=0;i<object->GetChildCount();++i) pending.push_back(object->GetChild(i));
        if (auto* transform=dynamic_cast<TransformComponent*>(object->GetTransform())) transform->ClearPhysicsPose();
        for (std::size_t i=0;i<object->GetComponentCount();++i)
            if (auto* rigid=dynamic_cast<RigidbodyComponent*>(object->GetComponentAt(i)))
                ClearBodyState(*rigid, false);
    }
    for (auto& [scene,world]:_Worlds) delete world;
    _Worlds.clear();
    _ColliderKeys.clear();
    _Identities.clear();
    _NextColliderKey = 0;
    _Materials.clear();
    _MeshSources.clear();
    _PreparedMeshSources.clear();
    _MeshShapes.clear();
    _NextMeshRevision = 0;
    _ResourceRevisions.clear();
    _Provider = nullptr;
    _ProviderRevision = 0;
    _ResourceGeneration = 1;
    // _CookedMeshes owns geometry only and is reused by the next world.
}
} // namespace GRuntime
