#include "Api/RuntimeResourceApi.h"
#include "Components/TransformComponent.h"
#include "GameObject.h"
#include "PhysicsConversions.h"
#include "RuntimePhysicsSystem.h"
#include "Api/RuntimeColliderMath.h"
#include <algorithm>
#include <cstring>
#include <set>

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
            entry.Pointer->GetComponentInstanceID() == componentID)
            return entry.Pointer;
    return nullptr;
}
// One entry on the request builder's stack. Translation-only motion often
// produces identical body-relative inputs across otherwise unrelated objects.
struct RuntimePhysicsSystem::PrimitiveFrameCache {
    Mat4d Axes;
    Quaternion BodyRotation, ShapeRotation;
    Vector3 Center;
    RuntimePhysicsMath::ColliderFrame Frame;
    GPhysics::Quaternion CapsuleRotation;
    PhysicsAxis Axis{};
    bool Valid = false, HasCapsule = false;

    bool Matches(const Mat4d &axes, Quaternion body, Quaternion shape, Vector3 center) const {
        // Never approximate a transform or accept an unvalidated near match.
        return Valid && std::memcmp(Axes.Data, axes.Data, sizeof(Axes.Data)) == 0 &&
               std::memcmp(&BodyRotation, &body, sizeof(body)) == 0 &&
               std::memcmp(&ShapeRotation, &shape, sizeof(shape)) == 0 &&
               std::memcmp(&Center, &center, sizeof(center)) == 0;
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
    _Identities[found->second] = identity;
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
    const Quaternion shapeRotation = dynamic_cast<SphereColliderComponent*>(&state) ?
        Quaternion{} : state.Settings.Rotation;
    auto *mesh = dynamic_cast<MeshColliderComponent *>(&state);
    if (mesh || !cache.Matches(colliderInBodyAxes, bodyRotation, shapeRotation, state.Settings.Center)) {
        const Mat4d rigidBasis = RuntimeMath::ComposeTRSd({}, bodyRotation, {1, 1, 1});
        Mat4d inverse;
        if (!RuntimeMath::TryInverseAffine(rigidBasis, inverse)) {
            error = "Cannot invert physics body transform";
            return false;
        }
        const Mat4d bodyLocal = inverse * colliderInBodyAxes *
            RuntimeMath::ComposeTRSd(state.Settings.Center,shapeRotation,{1,1,1});
        Mat4 relative;
        if (!RuntimeMath::TryNarrow(bodyLocal,relative) ||
            std::abs(bodyLocal(0,3)-relative(0,3)) > 0.0001 ||
            std::abs(bodyLocal(1,3)-relative(1,3)) > 0.0001 ||
            std::abs(bodyLocal(2,3)-relative(2,3)) > 0.0001) {
            error = "Collider offset exceeds local shape precision (0.1 mm); place its body closer to the collider";
            return false;
        }
        if (mesh) {
            if(!AppendMeshCollider(request,*mesh,shape,relative,error))return false;
            if(shape.Mesh||shape.PreparedMesh)request.Description.Shapes.push_back(shape);
            return true;
        }
        if(!RuntimePhysicsMath::TryGetColliderFrame(relative,cache.Frame)) {
            error="Primitive collider transform requires a non-zero orthogonal TRS (no shear)";return false;
        }
        cache.Axes = colliderInBodyAxes;
        cache.BodyRotation = bodyRotation;
        cache.ShapeRotation = shapeRotation;
        cache.Center = state.Settings.Center;
        cache.Valid = true;
        cache.HasCapsule = false;
    }
    const auto &frame = cache.Frame;
    const Vector3 scale=RuntimePhysicsMath::AbsoluteScale(frame.Scale);
    shape.LocalPose={PhysicsVector(frame.Position),PhysicsRotation(frame.Rotation)};
    if (auto *box = dynamic_cast<BoxColliderComponent *>(&state)) {
        shape.Type = GPhysics::ShapeType::Box;
        shape.HalfExtents = {box->Shape.Size.X * scale.X * 0.5f, box->Shape.Size.Y * scale.Y * 0.5f,
                             box->Shape.Size.Z * scale.Z * 0.5f};
    } else if (auto *sphere = dynamic_cast<SphereColliderComponent *>(&state)) {
        shape.Type = GPhysics::ShapeType::Sphere;
        shape.Radius = sphere->Shape.Radius * RuntimePhysicsMath::SphereScale(scale);
    } else if (auto *capsule = dynamic_cast<CapsuleColliderComponent *>(&state)) {
        shape.Type = GPhysics::ShapeType::Capsule;
        shape.Radius = capsule->Shape.Radius * RuntimePhysicsMath::CapsuleRadiusScale(scale,capsule->Shape.Axis);
        const float height=std::max(capsule->Shape.Height*RuntimePhysicsMath::CapsuleHeightScale(scale,capsule->Shape.Axis),shape.Radius*2);
        shape.HalfHeight = height*.5f-shape.Radius;
        if (!cache.HasCapsule || cache.Axis != capsule->Shape.Axis) {
            if (!PhysicsCapsuleRotation(frame.Rotation, capsule->Shape.Axis, cache.CapsuleRotation)) {
                error="Capsule collider axis transform is invalid";return false;
            }
            cache.Axis = capsule->Shape.Axis;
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
}
bool RuntimePhysicsSystem::BuildRequests(IScene *scene, SceneWorld &world, bool reuseStatic,
                                         const std::set<uint64_t> &affectedStaticBodies,
                                         std::map<uint64_t, BodyRequest> &requests, std::string &error) {
    if (!reuseStatic) {
        world.DynamicObjects.clear();
        if (!world.PhysicsIndexValid)
            RebuildPhysicsIndex(scene, world);
    }
    const auto &candidates = reuseStatic ? world.DynamicObjects : world.PhysicsObjects;
    std::vector<GameObjectState *> objects;
    objects.reserve(candidates.size() + affectedStaticBodies.size());
    const auto append = [&](uint64_t id) {
        if (auto *node = _Runtime.Find(id); node && node->IsActiveInHierarchy())
            objects.push_back(node);
    };
    for (const auto id : candidates)
        append(id);
    for (const auto id : affectedStaticBodies)
        append(id);
    const auto createRequest = [&](IGameObject *object, RigidbodyComponent *rigid) -> BodyRequest * {
        const auto key = object->GetInstanceID();
        auto found = requests.find(key);
        if (found != requests.end())
            return &found->second;
        BodyRequest request;
        request.Object = object;
        request.Rigidbody = rigid;
        request.World = object->GetTransform()->GetWorldMatrix();
        request.Description.Key = key;
        if (!PhysicsBodyPose(request.World, request.Description.Transform, request.WorldScale, !rigid, error))
            return nullptr;
        if (rigid) {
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
        auto [entry, inserted] = requests.emplace(key, std::move(request));
        return &entry->second;
    };
    for (auto *node : objects) {
        for (const auto &entry : node->Components) {
            if (entry.PendingRemove || entry.InitializationFailed ||
                (entry.BuiltinType && *entry.BuiltinType != typeid(IRigidbodyComponent)))
                continue;
            if (auto *rigid = dynamic_cast<RigidbodyComponent *>(entry.Pointer);
                rigid && rigid->Settings.Enabled)
                if (!createRequest(node->Object, rigid))
                    return false;
        }
    }
    PrimitiveFrameCache cache;
    const auto revision = world.Revision;
    for (auto *node : objects) {
        if (!node->IsActiveInHierarchy())
            continue;
        // An enabled Rigidbody contributes a body even without any shapes.
        const auto existing = requests.find(node->ID);
        auto *own = existing != requests.end() ? &existing->second : nullptr;
        bool dynamic = own && own->Rigidbody;
        for (const auto &entry : node->Components) {
            if (entry.PendingRemove || entry.InitializationFailed)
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
                if (reuseStatic && !affectedStaticBodies.contains(node->ID))
                    continue;
            } else {
                dynamic = true;
            }
            BodyRequest *request = direct ? direct :
                createRequest(attached ? attached->GetGameObject() : node->Object, attached);
            if (!request || !AppendCollider(*request, *collider, cache, error))
                return false;
        }
        if (!reuseStatic && dynamic)
            world.DynamicObjects.push_back(node->ID);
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
    if (reuseStatic && world.DynamicBodies.empty() && world.DirtyStaticTransforms.empty())
        return true;
    std::set<uint64_t> dirtyTransforms;
    dirtyTransforms.swap(world.DirtyStaticTransforms);
    std::set<uint64_t> affectedStaticBodies;
    if (reuseStatic)
        for (const auto transform : dirtyTransforms) {
            const auto found = world.StaticBodiesByTransform.find(transform);
            if (found != world.StaticBodiesByTransform.end())
                affectedStaticBodies.insert(found->second.begin(), found->second.end());
        }
    std::map<uint64_t, BodyRequest> requests;
    if (!BuildRequests(scene, world, reuseStatic, affectedStaticBodies, requests, error)) {
        // A rejected preview has not touched the backend. Retry these
        // transforms after the caller restores the previous values.
        if (reuseStatic)
            world.DirtyStaticTransforms.merge(dirtyTransforms);
        else
            world.SnapshotKnown = false;
        return false;
    }
    world.SnapshotKnown = false;
    if (!reuseStatic) {
        for (auto it = world.Bodies.begin(); it != world.Bodies.end();)
            if (!requests.count(it->first)) {
                world.Backend.RemoveBody(it->first);
                if (auto *object = _Runtime.QueryGameObject(it->first))
                    if (auto *transform = dynamic_cast<TransformComponent *>(object->GetTransform()))
                        transform->ClearPhysicsPose();
                world.Presentation.erase(it->first);
                it = world.Bodies.erase(it);
            } else
                ++it;
        world.DynamicBodies.clear();
        world.StaticBodiesByTransform.clear();
        world.CollidersByObject.clear();
        world.BackendNeedsStep = true;
    }
    for (auto &[key, request] : requests) {
        if (!reuseStatic) {
            if (request.Rigidbody) {
                std::size_t depth = 0;
                for (auto *parent = request.Object->Parent(); parent; parent = parent->Parent())
                    ++depth;
                world.DynamicBodies.emplace_back(depth, key);
            } else
                // A static body's world pose depends on all ancestors, including
                // a Rigidbody above a disabled Rigidbody boundary.
                for (auto *ancestor = _Runtime.Find(request.Object); ancestor; ancestor = ancestor->Parent)
                    world.StaticBodiesByTransform[ancestor->ID].push_back(key);
            for (const auto &shape : request.Description.Shapes) {
                world.CollidersByObject[key].push_back(shape.Collider);
                const auto owner = _Identities.at(shape.Collider).ObjectID;
                if (owner != key)
                    world.CollidersByObject[owner].push_back(shape.Collider);
            }
        }
        auto found = world.Bodies.find(key);
        auto *transform = dynamic_cast<TransformComponent *>(request.Object->GetTransform());
        const auto *source = request.Rigidbody;
        const auto componentID = source ? source->GetComponentInstanceID() : 0;
        const bool sameBody = found != world.Bodies.end() && found->second.ComponentID == componentID;
        const bool rebuild = !sameBody || !PhysicsBodyEqual(found->second.Description, request.Description);
        const bool velocityPending = source && (source->LinearVelocityPending || source->AngularVelocityPending);
        if (source && (rebuild || velocityPending)) {
            // A geometry-only sync can change backend motion without publishing
            // the result. Inherit only the channels not explicitly requested,
            // and never inherit from another component on the same object.
            request.Description.LinearVelocity = PhysicsVector(source->LinearVelocity);
            request.Description.AngularVelocity = PhysicsVector(source->AngularVelocity);
            if (sameBody && (!source->LinearVelocityPending || !source->AngularVelocityPending)) {
                GPhysics::BodyState old;
                if (!world.Backend.GetBodyState(key, old)) {
                    error = "Cannot read current physics body velocity";
                    return false;
                }
                if (!source->LinearVelocityPending)
                    request.Description.LinearVelocity = old.LinearVelocity;
                if (!source->AngularVelocityPending)
                    request.Description.AngularVelocity = old.AngularVelocity;
            }
        }
        if (rebuild) {
            if (!world.Backend.PutBody(request.Description, error))
                return false;
            if (reuseStatic && !request.Rigidbody) {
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
            record.Description = request.Description;
            for(auto &shape:record.Description.Shapes) {
                shape.Mesh=nullptr;
                shape.PreparedMesh=nullptr;
            }
            record.ComponentID = componentID;
            record.WorldScale = request.WorldScale;
            record.LastWorld = request.World;
            record.TransformRevision = transform->GetAuthoringRevision();
            if (request.Rigidbody)
                record.ConfigurationRevision = request.Rigidbody->Revision;
            world.Bodies[key] = record;
            found = world.Bodies.find(key);
        }
        BodyRecord &record = found->second;
        if (request.Description.Motion == GPhysics::MotionType::Static) {
            if(world.Presentation.erase(key))transform->SetPresentationPhysicsPose(nullptr);
            if (!PhysicsWorldNear(record.LastWorld, request.World)) {
                if (!world.Backend.SetPose(key, request.Description.Transform, false, delta)) {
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
        BodyPresentation* presentation=nullptr;
        if(rigid.Settings.Interpolate) {
            auto& samples=world.Presentation[key];
            if(rebuild||samples.ConfigurationRevision!=rigid.Revision) {
                samples={};
                samples.ConfigurationRevision=rigid.Revision;
                transform->SetPresentationPhysicsPose(nullptr);
            }
            presentation=&samples;
        }else if(world.Presentation.erase(key))transform->SetPresentationPhysicsPose(nullptr);
        if (velocityPending) {
            // PutBody already installed both channels on successful rebuild.
            if (!rebuild && !world.Backend.SetVelocity(key, request.Description.LinearVelocity,
                                                        request.Description.AngularVelocity)) {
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
        } else if (!PhysicsWorldNear(record.LastWorld, request.World) ||
                   record.TransformRevision != transform->GetAuthoringRevision()) {
            if (!world.Backend.SetPose(key, request.Description.Transform,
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
        record.TransformRevision = transform->GetAuthoringRevision();
        if (delta > 0) {
            world.Backend.AddForce(key, PhysicsVector(rigid.Force), false);
            world.Backend.AddForce(key, PhysicsVector(rigid.Impulse), true);
            rigid.Force = {};
            rigid.Impulse = {};
        }
    }
    // A reparent of any branch containing a body already invalidates the
    // snapshot. Reuse this parent-before-child order between those rebuilds.
    if (!reuseStatic)
        std::sort(world.DynamicBodies.begin(), world.DynamicBodies.end());
    world.SnapshotRevision = revision;
    world.Provider = _Provider;
    world.ResourceGeneration = _ResourceGeneration;
    world.CollisionMatrix = matrix;
    world.SnapshotKnown = true;
    return true;
}
} // namespace GRuntime
