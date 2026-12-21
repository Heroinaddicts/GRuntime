#include "RuntimePhysicsSystem.h"
#include "Components/TransformComponent.h"
#include "GameObject.h"
#include <set>

namespace GRuntime {
RuntimePhysicsSystem::~RuntimePhysicsSystem() {
    Reset();
}
void RuntimePhysicsSystem::InvalidateScene(uint64_t scene) {
    const auto found = _Worlds.find(scene);
    if (found != _Worlds.end() && found->second)
        ++found->second->Revision;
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
bool RuntimePhysicsSystem::Prepare(std::string &error) {
    error.clear();
    ForgetMissingScenes();
    for (std::size_t i = 0; i < _Runtime.GetSceneCount(); ++i) {
        IScene *scene = _Runtime.GetScene(i);
        if (!scene->IsSimulationEnabled())
            continue;
        auto *&world = _Worlds[scene->GetInstanceID()];
        if (!world) {
            world = new SceneWorld;
            if (!world->Backend.Initialize(error, &_CookedMeshes)) {
                delete world;
                world = nullptr;
                return false;
            }
        }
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
        auto *&world = _Worlds[scene->GetInstanceID()];
        if (!world) {
            world = new SceneWorld;
            if (!world->Backend.Initialize(error, &_CookedMeshes)) {
                delete world;
                world = nullptr;
                return false;
            }
        }
        if (!Synchronize(scene, *world, delta, error))
            return false;
        // A newly changed world still drains backend removals/Exit events once.
        // Stable static-only pairs cannot generate contacts or moving poses.
        if(world->DynamicBodies.empty() && !world->BackendNeedsStep)continue;
        std::vector<GPhysics::Contact> events;
        if (!world->Backend.Step(delta, events, error) || !PublishTransforms(*world, true, error))
            return false;
        world->BackendNeedsStep = false;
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
            if (auto* rigid=dynamic_cast<RigidbodyComponent*>(object->GetComponentAt(i))) {
                    rigid->LinearVelocity = {};
                    rigid->AngularVelocity = {};
                    rigid->LinearVelocityPending = rigid->AngularVelocityPending = false;
                    rigid->Force = {};
                    rigid->Impulse = {};
                    rigid->HasTeleport = false;
                    rigid->HasKinematicTarget = false;
                    rigid->Sleeping = false;
                    rigid->WakeRequested = false;
            }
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
