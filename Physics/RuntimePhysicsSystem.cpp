#include "RuntimePhysicsSystem.h"
#include "Components/TransformComponent.h"
#include "GameObject.h"
#include "../../Tools/FrameTiming.h"
#include <exception>
#include <memory>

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
bool RuntimePhysicsSystem::TrackBranchChange(SceneWorld &world, const GameObjectState &object, SceneNodeEventType type) {
    if (!world.SnapshotKnown || !world.PhysicsIndexValid || world.Revision != world.SnapshotRevision ||
        world.BuildingRequests || type == SceneNodeEventType::Reparent)
        return false;
    if (type == SceneNodeEventType::Create || type == SceneNodeEventType::ComponentAdded) {
        // A subsequent ancestor edit must see this pending leaf immediately.
        for (const auto *node = &object; node; node = node->Parent)
            world.PhysicsBranches.insert(node->ID);
    }
    if (type == SceneNodeEventType::Create || type == SceneNodeEventType::Destroy ||
        type == SceneNodeEventType::ComponentAdded || type == SceneNodeEventType::ComponentRemoved)
        world.PhysicsOrderDirty = true;
    // Include potential compound owners on both sides of an enabled/disabled
    // or pending removal boundary. A transform-only group can also activate
    // several independent bodies at once.
    const auto *root = &object;
    for (auto *parent = object.Parent; parent; parent = parent->Parent)
        if (parent->Object->GetComponent<IRigidbodyComponent>())
            root = parent;
    if (world.ChangedBranches.contains(root->ID) && world.ChangedBranches.contains(object.ID))
        return true;
    std::vector<const GameObjectState *> pending{root};
    while (!pending.empty()) {
        const auto *node = pending.back();
        pending.pop_back();
        auto [change, inserted] = world.ChangedBranches.try_emplace(node->ID);
        if (inserted && world.ByTransform.contains(node->ID)) {
            const auto previous = world.Bodies.find(node->ID);
            if (previous != world.Bodies.end() && !previous->second.ComponentID)
                for (const auto *ancestor = node; ancestor; ancestor = ancestor->Parent)
                    change->second.push_back(ancestor->ID);
        }
        for (const auto *child : node->Children)
            if (world.PhysicsBranches.contains(child->ID))
                pending.push_back(child);
    }
    return true;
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
        break;
    case SceneNodeEventType::Destroy:
    case SceneNodeEventType::Reparent:
    case SceneNodeEventType::ActiveChanged:
    case SceneNodeEventType::SiblingOrderChanged:
        if (world.PhysicsIndexValid && !world.PhysicsBranches.contains(object.ID))
            return;
        // Preserve the original shape order until the next full synchronization.
        if (type == SceneNodeEventType::SiblingOrderChanged) {
            world.PhysicsOrderDirty = true;
            return;
        }
        break;
    case SceneNodeEventType::LayerChanged:
        // Collision layers belong to the shape's owner and are not inherited.
        if (!HasPhysicsComponents(object))
            return;
        break;
    default:
        break;
    }
    if (TrackBranchChange(world, object, type))
        return;
    if (type != SceneNodeEventType::ActiveChanged && type != SceneNodeEventType::LayerChanged &&
        type != SceneNodeEventType::ComponentChanged)
        world.PhysicsIndexValid = false;
    if (world.SnapshotKnown && world.SnapshotRevision == world.Revision)
        GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/invalidate_scene", static_cast<unsigned>(type));
    ++world.Revision;
}
void RuntimePhysicsSystem::InvalidateTransform(uint64_t scene, uint64_t object) {
    const auto found = _Worlds.find(scene);
    if (found == _Worlds.end() || !found->second) return;
    auto &world = *found->second;
    const auto dependency = world.ByTransform.find(object);
    if (dependency == world.ByTransform.end()) return;
    if (auto *body = dependency->second.RootBody)
        body->RootPoseValid = false;
    if (!dependency->second.Statics.empty())
        world.DirtyStaticTransforms.insert(object);
}
void RuntimePhysicsSystem::ForgetScene(uint64_t scene) {
    // Called at scene removal, after any active contact batch has returned.
    // Include keys from failed syncs and colliders removed before the last sync.
    if (const auto world = _Worlds.find(scene); world != _Worlds.end()) {
        delete world->second;
        _Worlds.erase(world);
    }
    auto it = _ColliderKeys.lower_bound({scene, 0, 0});
    while (it != _ColliderKeys.end() && std::get<0>(it->first) == scene) {
        _MeshShapes.erase(it->second);
        _Identities.erase(it->second);
        it = _ColliderKeys.erase(it);
    }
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
bool RuntimePhysicsSystem::SessionReady(std::string &error) const {
    if (!_Stopped.SceneID) return true;
    error = _Stopped.Detail;
    return false;
}
bool RuntimePhysicsSystem::Prepare(std::string &error) {
    error.clear();
    if (!SessionReady(error)) return false;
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
bool RuntimePhysicsSystem::Step(float delta, StepFailure &failure) {
    if (_Stopped.SceneID) {
        failure = _Stopped;
        return false;
    }
    failure = {};
    struct CompletedWorld {
        uint64_t SceneID;
        std::vector<GPhysics::Contact> Contacts;
    };
    enum class Stage { Initialize, Synchronize, Step, Publish };
    std::vector<CompletedWorld> completed;
    completed.reserve(_Runtime.GetSceneCount());
    for (std::size_t i = 0; i < _Runtime.GetSceneCount(); ++i) {
        IScene *scene = _Runtime.GetScene(i);
        if (!scene->IsSimulationEnabled())
            continue;
        const auto id = scene->GetInstanceID();
        std::string error;
        auto stage = Stage::Initialize;
        std::vector<GPhysics::Contact> contacts;
        const auto advance = [&] {
            auto *world = EnsureWorld(scene, error);
            if (!world) return false;
            stage = Stage::Synchronize;
            {
                GAMESPROUT_CSV_FRAME_SCOPE(Runtime, "physics/sync");
                if (!Synchronize(scene, *world, delta, error)) return false;
            }
            // Stable static-only pairs have neither moving poses nor pending exits.
            if (world->DynamicBodies.empty() && !world->BackendNeedsStep) return true;
            stage = Stage::Step;
            {
                GAMESPROUT_CSV_FRAME_SCOPE(Runtime, "physics/backend");
                if (!world->Backend.Step(delta, contacts, error)) return false;
            }
            GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/contacts", contacts.size());
            stage = Stage::Publish;
            {
                GAMESPROUT_CSV_FRAME_SCOPE(Runtime, "physics/publish");
                if (!PublishTransforms(*world, true, error)) return false;
            }
            world->BackendNeedsStep = false;
            completed.push_back({id, std::move(contacts)});
            return true;
        };
        try {
            if (advance()) continue;
        } catch (const std::exception &exception) {
            error = exception.what();
        } catch (...) {
            error = "unknown exception";
        }
        failure.SceneID = id;
        auto &detail = failure.Detail;
        detail = "Physics scene " + std::to_string(id) + " failed at ";
        switch (stage) {
        case Stage::Initialize:
            detail += "initialize: " + error + ". This scene did not step";
            break;
        case Stage::Synchronize:
            detail += "synchronize: " + error + ". This scene did not step";
            break;
        case Stage::Step:
            detail += "backend step: " + error + ". Backend advancement unknown, no poses or contacts published";
            break;
        case Stage::Publish:
            detail += "publish transforms: " + error + ". Backend advanced, contacts withheld=" +
                      std::to_string(contacts.size());
            break;
        }
        for (const auto &done : completed)
            detail += ". Completed scene " + std::to_string(done.SceneID) +
                      " poses published, contacts dispatched=" + std::to_string(done.Contacts.size());
        detail += ". Remaining scenes not stepped. ";
        if (stage == Stage::Step || stage == Stage::Publish || !completed.empty()) {
            // A failed backend call cannot promise rollback. Never replay a
            // prefix of worlds or continue from a partially published pose.
            detail += "Physics stopped. Call EndExecution, correct the cause and BeginExecution to rebuild";
            _Stopped = failure;
        } else {
            detail += "Correct the cause before the next fixed step";
        }
        break;
    }
    // Even on failure, publish the committed prefix exactly once, after
    // traversal. StepPhysics holds the operation barrier across all callbacks.
    {
        GAMESPROUT_CSV_FRAME_SCOPE(Runtime, "physics/dispatch");
        for (const auto &done : completed)
            if (!done.Contacts.empty()) Dispatch(done.Contacts);
    }
    return !failure.SceneID;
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
    _Stopped = {};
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
