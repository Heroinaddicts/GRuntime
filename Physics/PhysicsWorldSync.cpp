#include "Api/RuntimeResourceApi.h"
#include "Components/TransformComponent.h"
#include "GameObject.h"
#include "PhysicsConversions.h"
#include "RuntimePhysicsSystem.h"
#include "Scene.h"
#include "Api/RuntimeColliderMath.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

namespace GRuntime {
void RuntimePhysicsSystem::SyncResources() {
    auto* provider=_Runtime.GetResourceProvider();
    const auto revision=provider?provider->GetRevision():0;
    if(provider!=_Provider) {
        _Provider=provider;_ProviderRevision=revision;
        _Materials.clear();_MeshSources.clear();_PreparedMeshSources.clear();_MeshShapes.clear();_ResourceRevisions.clear();
        ++_ResourceGeneration;
        return;
    }
    if(revision==_ProviderRevision)return;
    _ProviderRevision=revision;
    bool changed=false;
    for(auto found=_ResourceRevisions.begin();found!=_ResourceRevisions.end();) {
        const ResourceReference reference{found->first.first,found->first.second};
        if((provider?provider->GetResourceRevision(reference):0)==found->second) {++found;continue;}
        _Materials.erase(found->first);
        _MeshSources.erase(found->first);
        _PreparedMeshSources.erase(found->first);
        for(auto shape=_MeshShapes.begin();shape!=_MeshShapes.end();) {
            if(shape->second.Reference==reference)shape=_MeshShapes.erase(shape);else ++shape;
        }
        found=_ResourceRevisions.erase(found);changed=true;
    }
    if(changed)++_ResourceGeneration;
}
IComponent *RuntimePhysicsSystem::ResolveComponent(uint64_t objectID, uint64_t componentID, bool requireInitialized) const {
    auto *state = _Runtime.Find(objectID);
    if (!state || !state->IsActiveInHierarchy())
        return nullptr;
    for (const auto &entry : state->Components)
        if (!entry.PendingRemove && (!requireInitialized || entry.Initialized) && !entry.InitializationFailed &&
            entry.Serial == componentID)
            return entry.Pointer;
    return nullptr;
}
// One entry on the request builder's stack. Translation-only motion often
// produces identical body-relative inputs across otherwise unrelated objects.
struct RuntimePhysicsSystem::PrimitiveFrameCache {
    Mat4d Axes, ShapeMatrix;
    Quaternion BodyRotation, ShapeRotation;
    Vector3 Center;
    RuntimePhysicsMath::ColliderFrame Frame;
    GPhysics::Quaternion CapsuleRotation;
    PhysicsAxis Axis{};
    bool Valid = false, HasCapsule = false;

    bool MatchesShape(Quaternion shape, Vector3 center) const {
        return Valid && std::memcmp(&ShapeRotation, &shape, sizeof(shape)) == 0 &&
               std::memcmp(&Center, &center, sizeof(center)) == 0;
    }
    bool MatchesAxes(const Mat4d &axes, Quaternion body) const {
        // Never approximate a transform or accept an unvalidated near match.
        return Valid && std::memcmp(Axes.Data, axes.Data, sizeof(Axes.Data)) == 0 &&
               std::memcmp(&BodyRotation, &body, sizeof(body)) == 0;
    }
};

bool RuntimePhysicsSystem::AppendCollider(BodyRequest &request, PhysicsColliderState &state,
                                          PrimitiveFrameCache &cache, std::string &error) {
    IColliderComponent *collider = state.ColliderInterface();
    const auto identity =
        ColliderIdentity{collider->GetGameObject()->GetScene()->GetInstanceID(),
                         collider->GetGameObject()->GetInstanceID(), collider->GetComponentInstanceID()};
    const auto key = std::make_tuple(identity.SceneID, identity.ObjectID, identity.ComponentID);
    auto found = _ColliderKeys.find(key);
    if (found == _ColliderKeys.end())
        found = _ColliderKeys.emplace(key, ++_NextColliderKey).first;
    _Identities.try_emplace(found->second, identity).first->second.Phases = state.SubscriptionPhases();
    GPhysics::Shape shape;
    shape.Collider = found->second;
    shape.Trigger = state.Settings.IsTrigger;
    shape.Layer = collider->GetGameObject()->GetLayer();
    shape.Mask = _Runtime.GetProjectSettings().CollisionMatrix[shape.Layer];
    if (!state.Settings.Material.Guid.empty()) {
        if (!_Provider) {
            error = "Collider physics material requires a prepared resource provider";
            return false;
        }
        const auto materialKey =
            std::make_pair(state.Settings.Material.Guid, state.Settings.Material.LocalID);
        auto material = _Materials.find(materialKey);
        if (material == _Materials.end()) {
            PhysicsMaterialData data;
            if (!_Provider->LoadPhysicsMaterial(state.Settings.Material, data, error))
                return false;
            if (!std::isfinite(data.Friction) || data.Friction < 0 || !std::isfinite(data.Restitution) ||
                data.Restitution < 0 || data.Restitution > 1 ||
                data.FrictionCombine > PhysicsMaterialCombine::Maximum ||
                data.RestitutionCombine > PhysicsMaterialCombine::Maximum) {
                error = "Invalid prepared physics material";
                return false;
            }
            material = _Materials.emplace(materialKey, data).first;
            _ResourceRevisions[materialKey]=_Provider->GetResourceRevision(state.Settings.Material);
        }
        shape.Surface = {material->second.Friction, material->second.Restitution,
                         static_cast<GPhysics::CombineMode>(material->second.FrictionCombine),
                         static_cast<GPhysics::CombineMode>(material->second.RestitutionCombine)};
    }
    const auto bodyPosition = request.Description.Transform.Position;
    const auto bodyRotation = RuntimeRotation(request.Description.Transform.Rotation);
    // Subtract the body origin first, preserving small compound offsets without
    // multiplying a large absolute translation by two nearly inverse bases.
    Mat4d colliderInBodyAxes = collider->GetGameObject()->GetTransform()->GetWorldMatrix();
    colliderInBodyAxes(0,3) -= bodyPosition.X;
    colliderInBodyAxes(1,3) -= bodyPosition.Y;
    colliderInBodyAxes(2,3) -= bodyPosition.Z;
    // The built-in collider classes are final. Inspect the concrete type
    // once instead of walking the multiple-inheritance hierarchy per shape.
    const auto &type = typeid(state);
    const bool sphere = type == typeid(SphereColliderComponent);
    const Quaternion shapeRotation = sphere ? Quaternion{} : state.Settings.Rotation;
    const bool mesh = type == typeid(MeshColliderComponent);
    request.HasMesh |= mesh;
    if (mesh || identity.ObjectID != request.Description.Key)
        request.LocalPrimitives = false;
    const bool sameShape = cache.MatchesShape(shapeRotation, state.Settings.Center);
    if (mesh || !sameShape || !cache.MatchesAxes(colliderInBodyAxes, bodyRotation)) {
        const Mat4d rigidBasis = RuntimeMath::ComposeTRSd({}, bodyRotation, {1, 1, 1});
        Mat4d inverse;
        if (!RuntimeMath::TryInverseAffine(rigidBasis, inverse)) {
            error = "Cannot invert physics body transform";
            return false;
        }
        const auto shapeMatrix = sameShape ? cache.ShapeMatrix :
            RuntimeMath::ComposeTRSd(state.Settings.Center,shapeRotation,{1,1,1});
        const Mat4d bodyLocal = inverse * colliderInBodyAxes * shapeMatrix;
        Mat4 relative;
        if (!RuntimeMath::TryNarrow(bodyLocal,relative) ||
            std::abs(bodyLocal(0,3)-relative(0,3)) > 0.0001 ||
            std::abs(bodyLocal(1,3)-relative(1,3)) > 0.0001 ||
            std::abs(bodyLocal(2,3)-relative(2,3)) > 0.0001) {
            error = "Collider offset exceeds local shape precision (0.1 mm); place its body closer to the collider";
            return false;
        }
        if (mesh) {
            if (!AppendMeshCollider(request, static_cast<MeshColliderComponent &>(state), shape, relative, error))
                return false;
            if(shape.Mesh||shape.PreparedMesh)request.Description.Shapes.push_back(shape);
            return true;
        }
        // Distinct world rotations often cancel exactly in the collider's
        // local frame. Only the bit-exact identity avoids decomposition.
        const Mat4 identity;
        if (std::memcmp(relative.Data, identity.Data, sizeof(relative.Data)) == 0) {
            cache.Frame = {};
        } else if(!RuntimePhysicsMath::TryGetColliderFrame(relative,cache.Frame)) {
            error="Primitive collider transform requires a non-zero orthogonal TRS (no shear)";return false;
        }
        cache.Axes = colliderInBodyAxes;
        cache.BodyRotation = bodyRotation;
        cache.ShapeRotation = shapeRotation;
        cache.ShapeMatrix = shapeMatrix;
        cache.Center = state.Settings.Center;
        cache.Valid = true;
        cache.HasCapsule = false;
    }
    const auto &frame = cache.Frame;
    const Vector3 scale=RuntimePhysicsMath::AbsoluteScale(frame.Scale);
    shape.LocalPose={PhysicsVector(frame.Position),PhysicsRotation(frame.Rotation)};
    if (type == typeid(BoxColliderComponent)) {
        const auto size = static_cast<BoxColliderComponent &>(state).Shape.Size;
        shape.Type = GPhysics::ShapeType::Box;
        shape.HalfExtents = {size.X * scale.X * 0.5f, size.Y * scale.Y * 0.5f, size.Z * scale.Z * 0.5f};
    } else if (sphere) {
        shape.Type = GPhysics::ShapeType::Sphere;
        shape.Radius = static_cast<SphereColliderComponent &>(state).Shape.Radius * RuntimePhysicsMath::SphereScale(scale);
    } else if (type == typeid(CapsuleColliderComponent)) {
        const auto &capsule = static_cast<CapsuleColliderComponent &>(state).Shape;
        shape.Type = GPhysics::ShapeType::Capsule;
        shape.Radius = capsule.Radius * RuntimePhysicsMath::CapsuleRadiusScale(scale, capsule.Axis);
        const float height = std::max(capsule.Height * RuntimePhysicsMath::CapsuleHeightScale(scale, capsule.Axis),
                                      shape.Radius * 2);
        shape.HalfHeight = height*.5f-shape.Radius;
        if (!cache.HasCapsule || cache.Axis != capsule.Axis) {
            if (!PhysicsCapsuleRotation(frame.Rotation, capsule.Axis, cache.CapsuleRotation)) {
                error="Capsule collider axis transform is invalid";return false;
            }
            cache.Axis = capsule.Axis;
            cache.HasCapsule = true;
        }
        shape.LocalPose.Rotation = cache.CapsuleRotation;
    } else {
        error = "Unknown collider implementation";
        return false;
    }
    request.Description.Shapes.push_back(shape);
    return true;
}
void RuntimePhysicsSystem::RebuildPhysicsIndex(IScene *scene, SceneWorld &world) {
    world.PhysicsObjects.clear();
    world.PhysicsBranches.clear();
    // Preserve breadth-first shape order. Disabled bodies still form compound
    // boundaries, and an inactive subtree may become active without a structural edit.
    std::vector<GameObjectState *> nodes = _Runtime.Find(scene)->Children;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        auto *node = nodes[i];
        nodes.insert(nodes.end(), node->Children.begin(), node->Children.end());
        if (!HasPhysicsComponents(*node))
            continue;
        world.PhysicsObjects.push_back(node->ID);
        for (auto *ancestor = node; ancestor; ancestor = ancestor->Parent)
            if (!world.PhysicsBranches.insert(ancestor->ID).second)
                break;
    }
    world.PhysicsIndexValid = true;
    world.PhysicsOrderDirty = false;
}
bool RuntimePhysicsSystem::MotionRequest::Pending() const {
    return Rigidbody->LinearVelocityPending || Rigidbody->AngularVelocityPending ||
           Rigidbody->HasTeleport || Rigidbody->HasKinematicTarget || Rigidbody->WakeRequested ||
           Record->KinematicMoved || PhysicsVector(Rigidbody->Force) != GPhysics::Vector3{} ||
           PhysicsVector(Rigidbody->Impulse) != GPhysics::Vector3{};
}

bool RuntimePhysicsSystem::CollectRootMotion(IScene *scene, SceneWorld &world, std::vector<MotionRequest> &motion) {
    // With no compound leaves and all owners directly under the scene,
    // publication order is already commit order. Validate without making
    // a second list of candidates or looking up each body in a map.
    const auto &bodies = world.DynamicBodies;
    if (bodies.empty() || bodies.back().Depth != 1 || bodies.size() != world.DynamicObjects.size())
        return false;
    for (const auto &entry : bodies) {
        auto &record = *entry.Record;
        if (!record.LocalPrimitives || !record.RootPoseValid)
            return false;
        auto *node = _Runtime.Find(entry.ID);
        if (!node || node->SceneOwner != scene || !node->IsActiveInHierarchy() || !node->BuiltinTransform ||
            record.TransformRevision != node->BuiltinTransform->GetAuthoringRevision())
            return false;
        RigidbodyComponent *rigid = nullptr;
        for (const auto &component : node->Components) {
            if (component.PendingRemove || component.InitializationFailed)
                return false;
            if (component.Serial == record.ComponentID)
                rigid = static_cast<RigidbodyComponent *>(component.Pointer);
        }
        if (!rigid || !rigid->Settings.Enabled || record.ConfigurationRevision != rigid->Revision)
            return false;
        const MotionRequest input{&record, rigid, node->BuiltinTransform};
        if (input.Pending()) {
            if (motion.empty()) motion.reserve(bodies.size());
            motion.push_back(input);
        }
    }
    return true;
}

bool RuntimePhysicsSystem::BuildRequests(IScene *scene, SceneWorld &world, bool reuseStatic,
                                         const std::set<uint64_t> &affectedBodies,
                                         std::pmr::map<uint64_t, BodyRequest> &requests, std::vector<MotionRequest> &motion,
                                         std::vector<uint64_t> &changedDynamicObjects, std::string &error) {
    GAMESPROUT_CSV_FRAME_SCOPE(Runtime, "physics/build_requests");
    GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/full_sync", !reuseStatic);
    GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/changed_leaves", world.ChangedBranches.size());
    if (reuseStatic && affectedBodies.empty() && !world.Bodies.HasMovingMesh()) {
        if (CollectRootMotion(scene, world, motion)) {
            GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/moving_requests", motion.size());
            GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/motion_only", motion.size());
            return true;
        }
        // An unvalidated candidate requires the ordinary ordered passes.
        // No command has been consumed or sent to the backend.
        motion.clear();
    }
    // Provider callbacks may edit the scene. Do not fold those edits into
    // the set of branches already being processed.
    struct BuildScope {
        bool &Flag;
        bool Previous;
        ~BuildScope() { Flag = Previous; }
    } scope{world.BuildingRequests, std::exchange(world.BuildingRequests, true)};
    if (!reuseStatic) {
        world.DynamicObjects.clear();
        if (!world.PhysicsIndexValid || world.PhysicsOrderDirty)
            RebuildPhysicsIndex(scene, world);
    }
    const auto &candidates = reuseStatic ? world.DynamicObjects : world.PhysicsObjects;
    // Requests are inserted into a map and never erased during these passes.
    // Keep the first pass's result only for the duration of this build.
    struct Candidate {
        GameObjectState *Node;
        BodyRequest *Own = nullptr;
        bool Unchanged = false;
    };
    std::vector<Candidate> objects;
    objects.reserve(candidates.size() + affectedBodies.size());
    const auto append = [&](uint64_t id) {
        if (auto *node = _Runtime.Find(id); node && node->SceneOwner == scene && node->IsActiveInHierarchy())
            objects.push_back({node});
    };
    for (const auto id : candidates)
        if (!reuseStatic || !world.ChangedBranches.contains(id))
            append(id);
    const auto unchangedCandidates = objects.size();
    for (const auto id : affectedBodies)
        if (!world.ChangedBranches.contains(id))
            append(id);
    if (reuseStatic && !world.ChangedBranches.empty()) {
        // Rebuild a whole compound in breadth-first order, including newly
        // activated leaves. Old IDs also cover deleted or detached nodes.
        const auto begin = objects.size();
        for (const auto &[id, ancestors] : world.ChangedBranches) {
            const auto *node = _Runtime.Find(id);
            if (node && (!node->Parent || !world.ChangedBranches.contains(node->Parent->ID)))
                append(id);
        }
        for (auto i = begin; i < objects.size(); ++i)
            for (const auto *child : objects[i].Node->Children)
                if (world.ChangedBranches.contains(child->ID))
                    append(child->ID);
    }
    const BodyRequest *previousRigid = nullptr;
    const auto createRequest = [&](IGameObject *object, RigidbodyComponent *rigid) -> BodyRequest * {
        const auto key = object->GetInstanceID();
        auto [entry, inserted] = requests.try_emplace(key);
        auto &request = entry->second;
        if (!inserted)
            return &request;
        request.Object = object;
        request.Rigidbody = rigid;
        request.World = object->GetTransform()->GetWorldMatrix();
        request.Description.Key = key;
        // Rigid TRS decomposition depends on the first three columns.
        // Never reuse a static body's shear-tolerant fallback.
        if (rigid && previousRigid && PhysicsSameBasis(request.World, previousRigid->World) &&
            request.World(3, 3) == 1 && RuntimeMath::IsFinite(request.World.Translation())) {
            request.Description.Transform = {PhysicsPoint(request.World.Translation()),
                                             previousRigid->Description.Transform.Rotation};
            request.WorldScale = previousRigid->WorldScale;
        } else if (!PhysicsBodyPose(request.World, request.Description.Transform, request.WorldScale, !rigid, error))
            return nullptr;
        if (rigid) {
            previousRigid = &request;
            const auto &settings = rigid->Settings;
            request.Description.Motion = settings.MotionType == PhysicsMotionType::Dynamic
                                             ? GPhysics::MotionType::Dynamic
                                             : GPhysics::MotionType::Kinematic;
            request.Description.Mass = settings.Mass;
            request.Description.GravityFactor = settings.GravityFactor;
            request.Description.LinearDamping = settings.LinearDamping;
            request.Description.AngularDamping = settings.AngularDamping;
            request.Description.AllowedDOFs = static_cast<uint8_t>((~settings.Constraints) & 63u);
            request.Description.Continuous = settings.Continuous;
        }
        return &request;
    };
    // A queued removal can change a compound boundary before its structural
    // notification. In that case resolve every attachment from the live tree.
    bool reusePrimitives = reuseStatic;
    // Primitive edits elsewhere do not invalidate the unedited candidates.
    // Keep the full pass when a provider callback could change the live tree.
    bool checkUnchanged = reuseStatic && !world.Bodies.HasMovingMesh();
    for (auto i = unchangedCandidates; checkUnchanged && i < objects.size(); ++i) {
        for (const auto &entry : objects[i].Node->Components) {
            const auto *shape = dynamic_cast<PhysicsColliderState *>(entry.Pointer);
            if (shape && (typeid(*shape) == typeid(MeshColliderComponent) || !shape->Settings.Material.Guid.empty())) {
                checkUnchanged = false;
                break;
            }
        }
    }
    for (std::size_t i = 0; i < objects.size(); ++i) {
        auto &[node, own, unchanged] = objects[i];
        RigidbodyComponent *rigid = nullptr;
        for (const auto &entry : node->Components) {
            if (entry.PendingRemove || entry.InitializationFailed) {
                reusePrimitives = false;
                continue;
            }
            if (entry.BuiltinType && *entry.BuiltinType != typeid(IRigidbodyComponent))
                continue;
            auto *body = entry.BuiltinType ? static_cast<RigidbodyComponent *>(entry.Pointer) :
                                             dynamic_cast<RigidbodyComponent *>(entry.Pointer);
            if (body && body->Settings.Enabled)
                rigid = body;
        }
        if (!rigid) continue;
        if (checkUnchanged && i < unchangedCandidates && reusePrimitives && node->BuiltinTransform) {
            const auto dependency = world.ByTransform.find(node->ID);
            auto *previous = dependency != world.ByTransform.end() ? dependency->second.RootBody : nullptr;
            if (!previous) {
                const auto nested = world.Bodies.find(node->ID);
                if (nested != world.Bodies.end()) previous = &nested->second;
            }
            if (previous) {
                auto &record = *previous;
                if (record.MatchesLocalPrimitives(*rigid) &&
                    record.TransformRevision == node->BuiltinTransform->GetAuthoringRevision()) {
                    unchanged = record.RootPoseValid;
                    if (!unchanged) {
                        const auto matrix = node->BuiltinTransform->GetWorldMatrix();
                        unchanged = matrix(3, 3) == 1 && RuntimeMath::IsFinite(matrix.Translation()) &&
                                    std::memcmp(record.LastWorld.Data, matrix.Data, sizeof(matrix.Data)) == 0;
                    }
                    if (unchanged) {
                        const MotionRequest input{&record, rigid, node->BuiltinTransform};
                        if (input.Pending()) {
                            if (motion.empty()) motion.reserve(objects.size());
                            motion.push_back(input);
                        }
                        continue;
                    }
                }
            }
        }
        own = createRequest(node->Object, rigid);
        if (!own)
            return false;
    }
    GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/moving_requests", requests.size() + motion.size());
    GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/motion_only", motion.size());
    PrimitiveFrameCache cache;
    const auto revision = world.Revision;
    for (const auto &[node, own, unchanged] : objects) {
        if (unchanged || !node->IsActiveInHierarchy())
            continue;
        // An enabled Rigidbody contributes a body even without any shapes.
        bool dynamic = own != nullptr;
        if (reusePrimitives && dynamic && world.Revision == revision && !world.ChangedBranches.contains(node->ID)) {
            const auto previous = world.Bodies.find(node->ID);
            if (previous != world.Bodies.end()) {
                auto &record = previous->second;
                // Owner translation cancels exactly in AppendCollider. Body
                // pose validation above still runs, including finite checks.
                if (record.MatchesLocalPrimitives(*own->Rigidbody) &&
                    PhysicsSameBasis(record.LastWorld, own->World)) {
                    own->ReuseShapes = true;
                    continue;
                }
                // A compound child may have appended a shape before its
                // owner is visited. Never exchange an assembled prefix.
                if (own->Description.Shapes.empty())
                    own->Description.Shapes.swap(record.ShapeScratch);
            }
        }
        for (const auto &entry : node->Components) {
            if (entry.PendingRemove || entry.InitializationFailed || entry.Pointer == node->BuiltinTransform ||
                (own && entry.Pointer == own->Rigidbody))
                continue;
            auto *collider = dynamic_cast<PhysicsColliderState *>(entry.Pointer);
            if (!collider || !collider->Settings.Enabled)
                continue;
            // A resource provider may have edited a component since the
            // body pass. Fall back to walking the live hierarchy in that case.
            auto *direct = world.Revision == revision ? own : nullptr;
            RigidbodyComponent *attached = direct ? direct->Rigidbody : nullptr;
            bool boundary = attached != nullptr;
            for (auto *parentState = node; parentState && !boundary; parentState = parentState->Parent) {
                for (const auto &candidate : parentState->Components)
                    if (!candidate.PendingRemove && !candidate.InitializationFailed)
                        if (auto *rigid = dynamic_cast<RigidbodyComponent *>(candidate.Pointer)) {
                            boundary = true;
                            if (rigid->Settings.Enabled)
                                attached = rigid;
                            break;
                        }
            }
            if (!attached) {
                if (reuseStatic && !affectedBodies.contains(node->ID))
                    continue;
            } else {
                dynamic = true;
            }
            BodyRequest *request = direct ? direct :
                createRequest(attached ? attached->GetGameObject() : node->Object, attached);
            if (!request || !AppendCollider(*request, *collider, cache, error))
                return false;
        }
        if (dynamic) {
            if (!reuseStatic) world.DynamicObjects.push_back(node->ID);
            else if (world.ChangedBranches.contains(node->ID)) changedDynamicObjects.push_back(node->ID);
        }
    }
    return true;
}
namespace {
bool ResolveVelocity(GPhysics::World &backend, uint64_t key, const RigidbodyComponent &source, bool inheritBackend,
                     GPhysics::Vector3 &linear, GPhysics::Vector3 &angular, std::string &error) {
    // A geometry-only sync can change backend motion without publishing
    // the result. Inherit only the channels not explicitly requested,
    // and never inherit from another component on the same object.
    linear = PhysicsVector(source.LinearVelocity);
    angular = PhysicsVector(source.AngularVelocity);
    if (inheritBackend && (!source.LinearVelocityPending || !source.AngularVelocityPending)) {
        GPhysics::BodyState old;
        if (!backend.GetBodyState(key, old)) {
            error = "Cannot read current physics body velocity";
            return false;
        }
        if (!source.LinearVelocityPending)
            linear = old.LinearVelocity;
        if (!source.AngularVelocityPending)
            angular = old.AngularVelocity;
    }
    return true;
}
} // namespace
bool RuntimePhysicsSystem::ApplyMotion(SceneWorld &world, MotionRequest motion, const BodyRequest *request,
                                       bool rebuilt, float delta, std::string &error) {
    auto &record = *motion.Record;
    auto &rigid = *motion.Rigidbody;
    auto *transform = motion.Transform;
    const auto key = motion.Key();
    const bool velocityPending = rigid.LinearVelocityPending || rigid.AngularVelocityPending;
    const bool motionOnly = !request && !rebuilt;
    const bool published = std::exchange(record.VelocityPublished, false);
    GPhysics::Vector3 linear, angular;
    // For a motion-only edit the untouched component channel is precisely
    // the value just read at publication. All intervening input (including
    // zero-time synchronization) invalidates this shortcut before mutation.
    if (velocityPending && !rebuilt &&
        !ResolveVelocity(world.Backend, key, rigid, !(motionOnly && published), linear, angular, error))
        return false;
    BodyPresentation* presentation=record.Samples;
    if (!motionOnly && rigid.Settings.Interpolate) {
        auto& samples=world.Presentation[key];
        if(rebuilt||samples.ConfigurationRevision!=rigid.Revision) {
            samples={};
            samples.ConfigurationRevision=rigid.Revision;
            transform->SetPresentationPhysicsPose(nullptr);
        }
        presentation=record.Samples=&samples;
    } else if (!motionOnly) {
        presentation=record.Samples=nullptr;
        if(world.Presentation.erase(key))transform->SetPresentationPhysicsPose(nullptr);
    }
    if (velocityPending) {
        // PutBody already installed both channels on successful rebuild.
        if (!rebuilt && !world.Backend.SetVelocity(key, linear, angular)) {
            error = "Cannot update physics body velocity";
            return false;
        }
        rigid.LinearVelocityPending = rigid.AngularVelocityPending = false;
    }
    if (rigid.WakeRequested) {
        GPhysics::BodyState body;
        if (world.Backend.GetBodyState(key, body))
            world.Backend.SetVelocity(key, body.LinearVelocity, body.AngularVelocity);
        rigid.WakeRequested = false;
    }
    if (rigid.HasTeleport) {
        if (!world.Backend.SetPose(
            key, {PhysicsPoint(rigid.TargetPosition), PhysicsRotation(rigid.TargetRotation)}, false,
            delta)) {
            error = "Cannot teleport physics body";
            return false;
        }
        if (rigid.ClearTeleportVelocity)
            world.Backend.SetVelocity(key, {}, {});
        rigid.HasTeleport = false;
        if(presentation)presentation->Initialized=false;
        transform->SetPresentationPhysicsPose(nullptr);
    } else if (rigid.HasKinematicTarget) {
        // A read-only raycast may synchronize geometry between a script's
        // MoveKinematic and the next fixed step. Leave the target queued.
        if (delta > 0) {
            if (!world.Backend.SetPose(key, {PhysicsPoint(rigid.TargetPosition), PhysicsRotation(rigid.TargetRotation)}, true, delta)) {
                error = "Cannot apply kinematic target";
                return false;
            }
            rigid.HasKinematicTarget = false;
            record.KinematicMoved = true;
        }
    } else if (request && (!PhysicsWorldNear(record.LastWorld, request->World) ||
               record.TransformRevision != transform->GetAuthoringRevision())) {
        if (!world.Backend.SetPose(key, request->Description.Transform,
                                   rigid.Settings.MotionType == PhysicsMotionType::Kinematic, delta)) {
            error = "Cannot update physics body pose";
            return false;
        }
        record.KinematicMoved = rigid.Settings.MotionType == PhysicsMotionType::Kinematic;
        if(presentation)presentation->Initialized=false;
        transform->SetPresentationPhysicsPose(nullptr);
    } else if (record.KinematicMoved) {
        world.Backend.SetVelocity(key, {}, {});
        record.KinematicMoved = false;
    }
    if (!motionOnly) record.TransformRevision = transform->GetAuthoringRevision();
    if (delta > 0) {
        const auto force = PhysicsVector(rigid.Force), impulse = PhysicsVector(rigid.Impulse);
        if (force != GPhysics::Vector3{})
            world.Backend.AddForce(key, force, false);
        if (impulse != GPhysics::Vector3{})
            world.Backend.AddForce(key, impulse, true);
        rigid.Force = {};
        rigid.Impulse = {};
    }
    return true;
}
bool RuntimePhysicsSystem::Synchronize(IScene *scene, SceneWorld &world, float delta, std::string &error) {
    SyncResources();
    const auto revision = world.Revision;
    const auto &matrix = _Runtime.GetProjectSettings().CollisionMatrix;
    const bool reuseStatic = world.SnapshotKnown && world.SnapshotRevision == revision &&
        world.Provider == _Provider && world.ResourceGeneration == _ResourceGeneration &&
        world.CollisionMatrix == matrix;
    if (reuseStatic && world.DynamicBodies.empty() && world.DirtyStaticTransforms.empty() && world.ChangedBranches.empty())
        return true;
    std::set<uint64_t> dirtyTransforms;
    dirtyTransforms.swap(world.DirtyStaticTransforms);
    std::set<uint64_t> affectedBodies;
    if (reuseStatic) {
        for (const auto &[id, ancestors] : world.ChangedBranches)
            affectedBodies.insert(id);
        for (const auto transform : dirtyTransforms) {
            const auto found = world.ByTransform.find(transform);
            if (found != world.ByTransform.end())
                affectedBodies.insert(found->second.Statics.begin(), found->second.Statics.end());
        }
    }
    // All request nodes die together. Backend descriptions (including
    // their shape storage) retain their own, independent allocators.
    std::pmr::monotonic_buffer_resource pool;
    std::pmr::map<uint64_t, BodyRequest> requests{&pool};
    std::vector<MotionRequest> motion;
    std::vector<uint64_t> changedDynamicObjects;
    if (!BuildRequests(scene, world, reuseStatic, affectedBodies, requests, motion, changedDynamicObjects, error)) {
        // A rejected preview has not touched the backend. Retry these
        // transforms after the caller restores the previous values.
        if (reuseStatic)
            world.DirtyStaticTransforms.merge(dirtyTransforms);
        else
            world.SnapshotKnown = false;
        return false;
    }
    world.SnapshotKnown = false;
    const auto remove = [&](auto it) {
        const auto id = it->first;
        world.Backend.RemoveBody(id);
        if (auto *object = _Runtime.QueryGameObject(id))
            if (auto *transform = dynamic_cast<TransformComponent *>(object->GetTransform()))
                transform->ClearPhysicsPose();
        world.Presentation.erase(id);
        return world.Bodies.erase(it);
    };
    if (!reuseStatic) {
        world.DynamicBodies.clear();
        world.ByTransform.clear();
        for (auto it = world.Bodies.begin(); it != world.Bodies.end();)
            if (!requests.count(it->first))
                it = remove(it);
            else
                ++it;
        world.CollidersByObject.clear();
        world.BackendNeedsStep = true;
    } else if (!world.ChangedBranches.empty()) {
        // Replace only the affected branches after validation. This includes
        // child shape owners, which have no backend body of their own.
        std::erase_if(world.DynamicObjects, [&](auto id) { return world.ChangedBranches.contains(id); });
        world.DynamicObjects.insert(world.DynamicObjects.end(), changedDynamicObjects.begin(), changedDynamicObjects.end());
        std::erase_if(world.DynamicBodies, [&](const auto &body) { return world.ChangedBranches.contains(body.ID); });
        std::set<uint64_t> oldAncestors;
        for (const auto &[id, ancestors] : world.ChangedBranches) {
            oldAncestors.insert(ancestors.begin(), ancestors.end());
            world.CollidersByObject.erase(id);
            if (auto index = world.ByTransform.find(id); index != world.ByTransform.end()) {
                index->second.RootBody = nullptr;
                if (index->second.Statics.empty()) world.ByTransform.erase(index);
            }
            if (!requests.contains(id)) {
                const auto old = world.Bodies.find(id);
                if (old != world.Bodies.end()) remove(old);
                const auto *node = _Runtime.Find(id);
                if (!node || node->GetScene() != scene)
                    world.PhysicsBranches.erase(id);
            }
        }
        // Each shared dependency (notably the scene root) is visited once
        // even when a whole batch of static participants is retired.
        for (const auto ancestor : oldAncestors) {
            auto index = world.ByTransform.find(ancestor);
            if (index == world.ByTransform.end()) continue;
            std::erase_if(index->second.Statics, [&](auto id) { return world.ChangedBranches.contains(id); });
            if (index->second.Statics.empty() && !index->second.RootBody) world.ByTransform.erase(index);
        }
        world.BackendNeedsStep = true;
    }
    // Commit in the original object-ID order, including the prefix that
    // can succeed before a backend failure. A newly attached child may
    // promote an initially simple owner to a full request in pass two.
    const auto byKey = [](const MotionRequest &a, const MotionRequest &b) { return a.Key() < b.Key(); };
    if (!std::is_sorted(motion.begin(), motion.end(), byKey))
        std::sort(motion.begin(), motion.end(), byKey);
    auto nextMotion = motion.begin();
    auto nextBody = requests.begin();
    [[maybe_unused]] std::size_t rebuiltBodies = 0;
    while (nextMotion != motion.end() || nextBody != requests.end()) {
        if (nextBody == requests.end() || (nextMotion != motion.end() && nextMotion->Key() < nextBody->first)) {
            if (!ApplyMotion(world, *nextMotion++, nullptr, false, delta, error)) return false;
            continue;
        }
        auto &[key, request] = *nextBody++;
        if (nextMotion != motion.end() && nextMotion->Key() == key) ++nextMotion;
        const bool updateIndex = !reuseStatic || world.ChangedBranches.contains(key);
        if (updateIndex) {
            if (!request.Rigidbody)
                // A static body's world pose depends on all ancestors, including
                // a Rigidbody above a disabled Rigidbody boundary.
                for (auto *ancestor = _Runtime.Find(request.Object); ancestor; ancestor = ancestor->Parent)
                    world.ByTransform[ancestor->ID].Statics.push_back(key);
            for (const auto &shape : request.Description.Shapes) {
                world.CollidersByObject[key].push_back(shape.Collider);
                const auto owner = _Identities.at(shape.Collider).Identity.ObjectID;
                if (owner != key)
                    world.CollidersByObject[owner].push_back(shape.Collider);
            }
        }
        auto found = world.Bodies.find(key);
        auto *transform = static_cast<TransformComponent *>(request.Object->GetTransform());
        const auto *source = request.Rigidbody;
        const auto componentID = source ? source->GetComponentInstanceID() : 0;
        const bool sameBody = found != world.Bodies.end() && found->second.ComponentID == componentID;
        const bool rebuild = !sameBody ||
            (!request.ReuseShapes && !PhysicsBodyEqual(found->second.Description, request.Description));
        if (source && rebuild && !ResolveVelocity(world.Backend, key, *source, sameBody,
                                                   request.Description.LinearVelocity,
                                                   request.Description.AngularVelocity, error))
            return false;
        if (rebuild) {
            if (!world.Backend.PutBody(request.Description, error))
                return false;
            ++rebuiltBodies;
            if (!updateIndex && !request.Rigidbody) {
                // A moved mesh can switch between a prepared shape and an
                // empty fallback. Keep raycast exclusions in sync.
                if (request.Description.Shapes.empty()) {
                    world.CollidersByObject.erase(key);
                } else {
                    auto &colliders = world.CollidersByObject[key];
                    colliders.clear();
                    for (const auto &shape : request.Description.Shapes)
                        colliders.push_back(shape.Collider);
                }
            }
            BodyRecord record;
            record.Description = std::move(request.Description);
            for(auto &shape:record.Description.Shapes) {
                shape.Mesh=nullptr;
                shape.PreparedMesh=nullptr;
            }
            record.ComponentID = componentID;
            record.WorldScale = request.WorldScale;
            record.LastWorld = request.World;
            record.TransformRevision = transform->GetAuthoringRevision();
            found = world.Bodies.Install(key, std::move(record), request.HasMesh);
        } else {
            world.Bodies.SetMesh(found, request.HasMesh);
        }
        BodyRecord &record = found->second;
        const auto &description = rebuild ? record.Description : request.Description;
        if (description.Motion == GPhysics::MotionType::Static) {
            if(world.Presentation.erase(key))transform->SetPresentationPhysicsPose(nullptr);
            if (!PhysicsWorldNear(record.LastWorld, request.World)) {
                if (!world.Backend.SetPose(key, description.Transform, false, delta)) {
                    error = "Cannot update static physics body pose";
                    return false;
                }
                record.LastWorld = request.World;
                world.BackendNeedsStep = true;
            }
            world.BackendNeedsStep |= rebuild;
            continue;
        }
        auto &rigid = *request.Rigidbody;
        if (updateIndex) {
            std::size_t depth = 0;
            for (auto *parent = request.Object->Parent(); parent; parent = parent->Parent())
                ++depth;
            world.DynamicBodies.push_back({depth, key, &record});
            record.RootPoseValid = false;
            if (depth == 1)
                world.ByTransform[key].RootBody = &record;
        }
        if (!request.ReuseShapes) {
            record.LocalPrimitives = request.LocalPrimitives && PhysicsSameBasis(record.LastWorld, request.World);
            record.ConfigurationRevision = rigid.Revision;
            if (!rebuild && request.LocalPrimitives && !request.Description.Shapes.empty()) {
                request.Description.Shapes.clear();
                record.ShapeScratch = std::move(request.Description.Shapes);
            }
        }
        if (!ApplyMotion(world, {&record, &rigid, transform}, rebuild ? nullptr : &request, rebuild, delta, error))
            return false;
    }
    GAMESPROUT_CSV_FRAME_COUNT(Runtime, "physics/body_rebuilds", rebuiltBodies);
    // A reparent of any branch containing a body already invalidates the
    // snapshot. Reuse this parent-before-child order between those rebuilds.
    if (!reuseStatic || !world.ChangedBranches.empty())
        std::sort(world.DynamicBodies.begin(), world.DynamicBodies.end());
    world.ChangedBranches.clear();
    world.SnapshotRevision = revision;
    world.Provider = _Provider;
    world.ResourceGeneration = _ResourceGeneration;
    world.CollisionMatrix = matrix;
    world.SnapshotKnown = true;
    return true;
}
} // namespace GRuntime
