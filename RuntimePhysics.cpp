#include "GameObject.h"
#include "GRuntime.h"
#include "Physics/MeshColliderGeometry.h"
#include "Physics/PhysicsBackend.h"
#include "Physics/RuntimePhysicsSystem.h"
#include "Scene.h"
#include <string_view>
#include <utility>

namespace GRuntime {
namespace {
template<GPhysics::PhysicsBackend Backend>
bool CookMeshCollision(const MeshCollisionBakeInput &input, CookedMeshCollisionData &output,
                       std::string &error) {
    output={};
    GPhysics::MeshGeometry geometry;
    if(!DecodeMeshColliderGeometry(input,geometry,error))return false;
    if(geometry.Vertices.empty()) {
        error="Mesh collision cooking requires prepared positions and indices";
        return false;
    }
    std::string unsupported;
    GPhysics::CookMeshArtifact(geometry,false,output.Triangle,unsupported,Backend);
    GPhysics::CookMeshArtifact(geometry,true,output.Convex,unsupported,Backend);
    return true;
}
}
MeshCollisionCooker Runtime::GetMeshCollisionCooker() const {
    std::string error;
    if (!EnsurePhysicsBackend(error)) return {};
    const auto backend = NativePhysicsBackend(_ProjectSettings.PhysicsBackend);
    const auto format = GPhysics::MeshArtifactFormat(backend);
    if (!format) return {};
    switch (backend) {
    case GPhysics::PhysicsBackend::Jolt: return {&CookMeshCollision<GPhysics::PhysicsBackend::Jolt>,format};
    case GPhysics::PhysicsBackend::PhysX: return {&CookMeshCollision<GPhysics::PhysicsBackend::PhysX>,format};
    }
    return {};
}
bool Runtime::EnsurePhysicsBackend(std::string& error) const {
    if (!IsOwnerThread() || _ShuttingDown) {
        error = "Physics requires a live Runtime on its owner thread";
        return false;
    }
    if (_PhysicsBackendReady) return true;
    if (!IsPhysicsBackendAvailable(_ProjectSettings.PhysicsBackend,error)) return false;
    _PhysicsBackendReady = true;
    return true;
}
bool Runtime::EnsurePhysicsSystem(std::string& error) {
    if (!EnsurePhysicsBackend(error)) return false;
    if (!_PhysicsSystem)
        _PhysicsSystem = new RuntimePhysicsSystem(*this, NativePhysicsBackend(_ProjectSettings.PhysicsBackend));
    return true;
}
void Runtime::InvalidatePhysicsTransform(const GameObjectState& object) {
    if (_PhysicsSystem && object.SceneOwner)
        _PhysicsSystem->InvalidateTransform(object.SceneOwner->GetInstanceID(), object.ID);
}
void Runtime::NotifyPhysicsChange(const GameObjectState& object, SceneNodeEventType type, const char* component) {
    if (!_PhysicsSystem || !object.SceneOwner)
        return;
    switch (type) {
    case SceneNodeEventType::Create:
    case SceneNodeEventType::Destroy:
        // A leaf with only its intrinsic Transform has no body, shape or
        // descendant whose physics depends on this node. Later component
        // additions and subtree moves issue their own invalidations.
        if (!object.IsSceneRoot() && object.Children.empty() &&
            object.BuiltinTransform && object.Components.size() == 1)
            return;
        break;
    case SceneNodeEventType::Reparent:
    case SceneNodeEventType::ActiveChanged:
    case SceneNodeEventType::LayerChanged:
        break;
    case SceneNodeEventType::ComponentAdded:
    case SceneNodeEventType::ComponentRemoved:
    case SceneNodeEventType::ComponentChanged: {
        const std::string_view name = component ? component : "";
        if (name != "GRuntime.Rigidbody" && name != "GRuntime.BoxCollider" &&
            name != "GRuntime.SphereCollider" && name != "GRuntime.CapsuleCollider" &&
            name != "GRuntime.MeshCollider")
            return;
        break;
    }
    default:
        return;
    }
    _PhysicsSystem->InvalidateScene(object.SceneOwner->GetInstanceID());
}
bool Runtime::SynchronizePhysics(std::string& error) {
    error.clear();
    if(IsExecuting()||IsConstructing()||_ShuttingDown) {error="Synchronize physics outside Runtime callbacks and construction";return false;}
    if(!PreparePhysics(error))return false;
    RefreshObservedScriptProperties();DispatchObjectPropertyChanges();return true;
}
bool Runtime::PreparePhysics(std::string &error) {
    if (!EnsurePhysicsSystem(error)) return false;
    RuntimeOperation operation(*this);
    return _PhysicsSystem->Prepare(error);
}
void Runtime::PresentPhysicsTransforms(float alpha,bool collapseHistory) {
    if(_PhysicsSystem)_PhysicsSystem->PublishPresentation(alpha,collapseHistory);
}
void Runtime::ResetPhysicsPresentation(std::uint64_t scene,const GameObjectState* subtree) {
    if(_PhysicsSystem)_PhysicsSystem->ResetPresentation(scene,subtree);
}
bool Runtime::StepPhysics(float delta) {
    if (!_ScriptExecutionEnabled)
        return false;
    std::string error;
    RuntimeOperation operation(*this);
    const bool success = EnsurePhysicsSystem(error) && _PhysicsSystem->Step(delta, error);
    if (!success && error != _LastPhysicsError) {
        _LastPhysicsError = error;
        for (Scene *scene : _Scenes) {
            SceneNodeEvent event;
            event.Type = SceneNodeEventType::OperationFailed;
            event.SceneID = scene->GetInstanceID();
            event.ObjectID = event.SceneID;
            event.ComponentType = "GRuntime.Physics";
            event.Error = error;
            _Events.push_back({++_EventSequence, std::move(event)});
        }
    } else if (error.empty())
        _LastPhysicsError.clear();
    // Repeated diagnostics are coalesced, but every step has its own result.
    return success;
}
void Runtime::DiscardPhysicsBackend() {
    // Detach before clearing published transforms so invalidation cannot touch
    // a retiring world. Contacts are delivered synchronously. Only diagnostics
    // from failed physics steps can still be in the scene notification queue.
    delete std::exchange(_PhysicsSystem, nullptr);
    _LastPhysicsError.clear();
    std::erase_if(_Events, [](const EventRecord &record) {
        return record.Event.Type == SceneNodeEventType::OperationFailed &&
               record.Event.ComponentType == "GRuntime.Physics";
    });
    ++_PhysicsBackendRevision;
}
void Runtime::ResetPhysics(bool releaseSystem) {
    if (_PhysicsSystem) _PhysicsSystem->Reset();
    if (releaseSystem) {
        delete _PhysicsSystem;
        _PhysicsSystem = nullptr;
    }
    _LastPhysicsError.clear();
}
void Runtime::DropPhysicsSubscriptions(uint64_t object, uint64_t component) {
    for (const auto &[id, node] : _Nodes)
        for (const auto &entry : node->Components)
            if (auto *collider = dynamic_cast<PhysicsColliderState *>(entry.Pointer))
                collider->DropSubscriptions(object, component);
}
bool Runtime::Raycast(IScene *scene, const WorldRay &ray, double distance, PhysicsRaycastHit &hit,
                      const PhysicsQuerySettings &settings, std::string &error) {
    hit = {};
    error.clear();
    if (!IsOwnerThread() || _ShuttingDown || _ConstructionDepth) {
        error = "Physics queries require the Runtime owner thread outside construction and shutdown";
        return false;
    }
    if (!EnsurePhysicsSystem(error)) return false;
    RuntimeOperation operation(*this);
    return _PhysicsSystem->Raycast(scene, ray, distance, hit, settings, error);
}
bool Runtime::CastShape(IScene *scene, const PhysicsQueryShape &shape, Vector3d displacement,
                        std::vector<PhysicsShapeHit> &hits, const PhysicsQuerySettings &settings, std::string &error) {
    hits.clear();
    error.clear();
    if (!IsOwnerThread() || _ShuttingDown || _ConstructionDepth) {
        error = "Shape queries require the Runtime owner thread outside construction and shutdown";
        return false;
    }
    if (!EnsurePhysicsSystem(error)) return false;
    RuntimeOperation operation(*this);
    return _PhysicsSystem->CastShape(scene, shape, displacement, hits, settings, error);
}
} // namespace GRuntime
