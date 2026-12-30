#pragma once
#include "GPhysics.h"
#include "GRuntime.h"
#include "PhysicsBodyIndex.h"
#include "PhysicsComponents.h"
#include <array>
#include <map>
#include <memory_resource>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace GRuntime {
class TransformComponent;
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
    void UpdateSubscriptionPhases(const IColliderComponent &, uint8_t phases) const;
    bool Sweep(const IScene &, const RigidbodyComponent &, Vector3d displacement, double &safeFraction,
               std::string &error) const;
    bool Raycast(IScene *, const WorldRay &, double, PhysicsRaycastHit &, const PhysicsQuerySettings &,
                 std::string &);
    bool CastShape(IScene *, const PhysicsQueryShape &, Vector3d, std::vector<PhysicsShapeHit> &,
                   const PhysicsQuerySettings &, std::string &);

  private:
    friend struct PhysicsStorageInspection;
    struct BodyPresentation;
    struct BodyRecord {
        GPhysics::BodySettings Description;
        uint64_t ComponentID = 0, ConfigurationRevision = 0, TransformRevision = 0;
        Vector3 WorldScale{1, 1, 1};
        Mat4d LastWorld;
        bool KinematicMoved = false;
        bool RootPoseValid = false;
        bool MovingMesh = false;
        // Valid only from a successful publication until the next input.
        // A geometry query can change backend velocity without publishing.
        bool VelocityPublished = false;
        BodyPresentation *Samples = nullptr;
        // Empty between builds. Reuse capacity when a change of basis
        // requires validating the same primitive shapes again.
        std::vector<GPhysics::Shape> ShapeScratch;
        // True only while LastWorld's linear part is the one used to
        // validate all shapes, and each shape is an owner-local primitive.
        bool LocalPrimitives = false;
        bool MatchesLocalPrimitives(const RigidbodyComponent &rigid) const {
            return LocalPrimitives && ComponentID == rigid.GetComponentInstanceID() &&
                   ConfigurationRevision == rigid.Revision;
        }
    };
    struct BodyPresentation {
        GPhysics::WorldPose Previous, Current;
        uint64_t ConfigurationRevision=0, TransformRevision=0;
        bool Initialized=false;
    };
    // Only pointers into SceneWorld::Bodies. Its map keeps record addresses
    // stable on insertion and assignment. Both indexes retire before erase.
    struct DynamicBody {
        std::size_t Depth;
        uint64_t ID;
        BodyRecord *Record;
        GPhysics::WorldPose LastRootPose{};
        bool operator<(const DynamicBody &other) const {
            return std::tie(Depth, ID) < std::tie(other.Depth, other.ID);
        }
    };
    struct TransformDependents {
        std::vector<uint64_t> Statics;
        BodyRecord *RootBody = nullptr;
    };
    struct SceneWorld {
        GPhysics::World Backend;
        PhysicsBodyIndex<BodyRecord> Bodies;
        // Includes inactive and disabled participants. No borrowed node or component pointers.
        std::vector<uint64_t> PhysicsObjects;
        std::unordered_set<uint64_t> PhysicsBranches;
        bool PhysicsIndexValid = false;
        // Affected hierarchy paths and their old static dependencies. IDs
        // remain valid as removal keys even after an entire branch is gone.
        std::map<uint64_t, std::vector<uint64_t>> ChangedBranches;
        bool PhysicsOrderDirty = false;
        bool BuildingRequests = false;
        std::vector<uint64_t> DynamicObjects;
        // World poses are published in (hierarchy depth, object ID) order.
        std::vector<DynamicBody> DynamicBodies;
        std::map<uint64_t,BodyPresentation> Presentation;
        std::unordered_map<uint64_t, TransformDependents> ByTransform;
        std::set<uint64_t> DirtyStaticTransforms;
        std::unordered_map<uint64_t, std::vector<uint64_t>> CollidersByObject;
        // Owner-thread scratch. No outstanding query during synchronization
        // callbacks, and no callback during the backend or hit conversion.
        std::vector<uint64_t> IgnoredKeys;
        std::vector<GPhysics::ShapeHit> ShapeHits;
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
        bool LocalPrimitives = true;
        bool HasMesh = false;
        bool ReuseShapes = false;
    };
    // Borrowed only between validation and commit in one Synchronize call.
    // No geometry or settings need to be reconstructed for these commands.
    struct MotionRequest {
        BodyRecord *Record;
        RigidbodyComponent *Rigidbody;
        TransformComponent *Transform;
        uint64_t Key() const { return Record->Description.Key; }
        bool Pending() const;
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
    struct ColliderBinding {
        ColliderIdentity Identity;
        // A contact can outlive the collider. Cache only its subscription bits.
        mutable uint8_t Phases = 0;
    };
    std::unordered_map<uint64_t, ColliderBinding> _Identities;
    struct CapsuleOrientation {
        Quaternion Input;
        GPhysics::Quaternion Output;
        PhysicsAxis Axis{};
        bool Valid = false;
    } _QueryOrientation;
    uint64_t _NextColliderKey = 0;
    IRuntimeResourceProvider *_Provider = nullptr;
    uint64_t _ProviderRevision = 0;
    uint64_t _ResourceGeneration = 1;
    std::map<std::pair<std::string,uint64_t>,uint64_t> _ResourceRevisions;
    std::map<std::pair<std::string, uint64_t>, PhysicsMaterialData> _Materials;
    void SyncResources();
    static bool HasPhysicsComponents(const GameObjectState &);
    static bool TrackBranchChange(SceneWorld &, const GameObjectState &, SceneNodeEventType);
    void RebuildPhysicsIndex(IScene *, SceneWorld &);
    SceneWorld *EnsureWorld(IScene *scene, std::string &error);
    IComponent *ResolveComponent(uint64_t object, uint64_t component, bool requireInitialized = true) const;
    PhysicsColliderState *ResolveCollider(const ColliderIdentity &) const;
    bool CollectRootMotion(IScene *, SceneWorld &, std::vector<MotionRequest> &);
    bool BuildRequests(IScene *, SceneWorld &, bool reuseStatic, const std::set<uint64_t> &affectedBodies,
                       std::pmr::map<uint64_t, BodyRequest> &, std::vector<MotionRequest> &,
                       std::vector<uint64_t> &changedDynamicObjects, std::string &);
    static bool ApplyMotion(SceneWorld &, MotionRequest, const BodyRequest *, bool rebuilt, float, std::string &);
    bool Synchronize(IScene *, SceneWorld &, float, std::string &);
    SceneWorld *QueryWorld(IScene *, bool snapshotOnly, std::string &);
    static const std::vector<uint64_t> &IgnoredColliders(SceneWorld &, const PhysicsQuerySettings &);
    struct PrimitiveFrameCache;
    bool AppendCollider(BodyRequest &, PhysicsColliderState &, PrimitiveFrameCache &, std::string &);
    bool PublishTransforms(SceneWorld &, bool completedStep,std::string &);
    void Dispatch(const std::vector<GPhysics::Contact> &);
};
} // namespace GRuntime
