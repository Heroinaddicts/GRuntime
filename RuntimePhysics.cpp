#include "GameObject.h"
#include "GRuntime.h"
#include "Physics/MeshColliderGeometry.h"
#include "Physics/RuntimePhysicsSystem.h"
#include "Scene.h"
#include <string_view>

namespace GRuntime {
namespace {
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
    GPhysics::CookMeshArtifact(geometry,false,output.Triangle,unsupported);
    GPhysics::CookMeshArtifact(geometry,true,output.Convex,unsupported);
    return true;
}
}
MeshCollisionCooker Runtime::GetMeshCollisionCooker() const {
    return {&CookMeshCollision,GPhysics::MeshArtifactFormat()};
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
    if (!_PhysicsSystem)
        _PhysicsSystem = new RuntimePhysicsSystem(*this);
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
    if (!_PhysicsSystem)
        _PhysicsSystem = new RuntimePhysicsSystem(*this);
    std::string error;
    RuntimeOperation operation(*this);
    const bool success = _PhysicsSystem->Step(delta, error);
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
void Runtime::ResetPhysics(bool releaseSystem) {
    if (releaseSystem) {
        delete _PhysicsSystem;
        _PhysicsSystem = nullptr;
    } else if (_PhysicsSystem) {
        _PhysicsSystem->Reset();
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
    if (_ShuttingDown || _ConstructionDepth) {
        error = "Physics queries are unavailable during construction or shutdown";
        return false;
    }
    if (!_PhysicsSystem)
        _PhysicsSystem = new RuntimePhysicsSystem(*this);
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
    RuntimeOperation operation(*this);
    if (!_PhysicsSystem)
        _PhysicsSystem = new RuntimePhysicsSystem(*this);
    return _PhysicsSystem->CastShape(scene, shape, displacement, hits, settings, error);
}
} // namespace GRuntime
