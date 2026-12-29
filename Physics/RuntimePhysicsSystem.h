#pragma once
#include "GPhysics.h"
#include "GRuntime.h"
#include "PhysicsComponents.h"
#include <array>
#include <map>
#include <set>
#include <tuple>
#include <unordered_set>

namespace GRuntime {
class RuntimePhysicsSystem {
  public:
    RuntimePhysicsSystem(Runtime &runtime, GPhysics::PhysicsBackend backend) : _Runtime(runtime), _Backend(backend) {}
    ~RuntimePhysicsSystem();
    bool Prepare(std::string &error);
    struct StepFailure {
        uint64_t SceneID = 0;
        std::string Detail;
    };
    bool Step(float deltaSeconds, StepFailure &failure);
    void PublishPresentation(float alpha,bool collapseHistory);
    void ResetPresentation(uint64_t scene,const GameObjectState* subtree);
    void Reset();
    void ForgetScene(uint64_t scene);
    void InvalidateScene(uint64_t scene, const GameObjectState &object, SceneNodeEventType type);
    void InvalidateTransform(uint64_t scene, uint64_t object);
    bool Sweep(const IScene &, const RigidbodyComponent &, Vector3d displacement, double &safeFraction,
               std::string &error) const;
    bool Raycast(IScene *, const WorldRay &, double, PhysicsRaycastHit &, const PhysicsQuerySettings &,
                 std::string &);
    bool CastShape(IScene *, const PhysicsQueryShape &, Vector3d, std::vector<PhysicsShapeHit> &,
                   const PhysicsQuerySettings &, std::string &);

  private:
    friend struct PhysicsStorageInspection;
    struct BodyRecord {
        GPhysics::BodySettings Description;
        uint64_t ComponentID = 0, ConfigurationRevision = 0, TransformRevision = 0;
        Vector3 WorldScale{1, 1, 1};
        Mat4d LastWorld;
        bool KinematicMoved = false;
    };
    struct BodyPresentation {
        GPhysics::WorldPose Previous, Current;
        uint64_t ConfigurationRevision=0, TransformRevision=0;
        bool Initialized=false;
    };
    struct SceneWorld {
        GPhysics::World Backend;
        std::map<uint64_t, BodyRecord> Bodies;
        // Includes inactive and disabled participants. No borrowed node or component pointers.
        std::vector<uint64_t> PhysicsObjects;
        std::unordered_set<uint64_t> PhysicsBranches;
        bool PhysicsIndexValid = false;
        std::vector<uint64_t> DynamicObjects;
        // World poses are published in (hierarchy depth, object ID) order.
        std::vector<std::pair<std::size_t, uint64_t>> DynamicBodies;
        std::map<uint64_t,BodyPresentation> Presentation;
        std::map<uint64_t, std::vector<uint64_t>> StaticBodiesByTransform;
        std::set<uint64_t> DirtyStaticTransforms;
        std::map<uint64_t, std::vector<uint64_t>> CollidersByObject;
        bool SnapshotKnown = false;
        bool BackendNeedsStep = false;
        uint64_t Revision = 0, SnapshotRevision = 0, ResourceGeneration = 0;
        IRuntimeResourceProvider* Provider=nullptr;
        std::array<std::uint32_t,32> CollisionMatrix{};
    };
    struct BodyRequest {
        IGameObject *Object = nullptr;
        RigidbodyComponent *Rigidbody = nullptr;
        GPhysics::BodySettings Description;
        Vector3 WorldScale{1, 1, 1};
        Mat4d World;
    };
    struct MeshShapeCache {
        ResourceReference Reference;
        Mat4 Relative;
        GPhysics::MeshGeometry Geometry;
        uint64_t Revision=0;
    };
    struct PreparedMeshSource {
        GPhysics::CookedMesh Mesh;
        uint64_t Revision=0;
        bool Attempted=false;
    };
    std::map<std::pair<std::string,uint64_t>,GPhysics::MeshGeometry> _MeshSources;
    std::map<std::pair<std::string,uint64_t>,std::array<PreparedMeshSource,2>> _PreparedMeshSources;
    std::map<uint64_t,MeshShapeCache> _MeshShapes;
    uint64_t _NextMeshRevision=0;
    bool AppendMeshCollider(BodyRequest &,MeshColliderComponent &,GPhysics::Shape &,const Mat4 &,std::string &);
    Runtime &_Runtime;
    const GPhysics::PhysicsBackend _Backend;
    StepFailure _Stopped;
    bool SessionReady(std::string &error) const;
    GPhysics::MeshCookCache _CookedMeshes;
    std::map<uint64_t, SceneWorld *> _Worlds;
    std::map<std::tuple<uint64_t, uint64_t, uint64_t>, uint64_t> _ColliderKeys;
    std::map<uint64_t, ColliderIdentity> _Identities;
    uint64_t _NextColliderKey = 0;
    IRuntimeResourceProvider *_Provider = nullptr;
    uint64_t _ProviderRevision = 0;
    uint64_t _ResourceGeneration = 1;
    std::map<std::pair<std::string,uint64_t>,uint64_t> _ResourceRevisions;
    std::map<std::pair<std::string, uint64_t>, PhysicsMaterialData> _Materials;
    void SyncResources();
    static bool HasPhysicsComponents(const GameObjectState &);
    void RebuildPhysicsIndex(IScene *, SceneWorld &);
    SceneWorld *EnsureWorld(IScene *scene, std::string &error);
    IComponent *ResolveComponent(uint64_t object, uint64_t component, bool requireInitialized = true) const;
    PhysicsColliderState *ResolveCollider(const ColliderIdentity &) const;
    bool BuildRequests(IScene *, SceneWorld &, bool reuseStatic, const std::set<uint64_t> &affectedStaticBodies,
                       std::map<uint64_t, BodyRequest> &, std::string &);
    bool Synchronize(IScene *, SceneWorld &, float, std::string &);
    SceneWorld *QueryWorld(IScene *, bool snapshotOnly, std::string &);
    static std::vector<uint64_t> IgnoredColliders(const SceneWorld &, const PhysicsQuerySettings &);
    struct PrimitiveFrameCache;
    bool AppendCollider(BodyRequest &, PhysicsColliderState &, PrimitiveFrameCache &, std::string &);
    bool PublishTransforms(SceneWorld &, bool completedStep,std::string &);
    void Dispatch(const std::vector<GPhysics::Contact> &);
};
} // namespace GRuntime
