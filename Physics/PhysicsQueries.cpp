#include "GameObject.h"
#include "PhysicsConversions.h"
#include "RuntimePhysicsSystem.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

namespace GRuntime {
bool RigidbodyComponent::Sweep(Vector3d displacement, double &safeFraction, std::string &error) const {
    safeFraction = 0;
    error.clear();
    if (!_OwnerState) {
        error = "Sweep requires an attached Rigidbody";
        return false;
    }
    const auto &node = *_OwnerState;
    const auto &runtime = node.Owner;
    if (!runtime.IsOwnerThread() || runtime.IsShuttingDown() || runtime.IsConstructing()) {
        error = "Sweep requires the Runtime owner thread outside construction and shutdown";
        return false;
    }
    if (!RuntimeMath::IsFinite(displacement)) {
        error = "Sweep requires a finite world displacement";
        return false;
    }
    // Explicit physics synchronization can precede the frame's initialization
    // callbacks. Match BuildRequests' attachment rules, not callback eligibility.
    const auto *scene = node.GetScene();
    if (!scene || !scene->IsSimulationEnabled() || !IsEnabled() || !node.IsActiveInHierarchy() ||
        std::none_of(node.Components.begin(), node.Components.end(), [this](const auto &entry) {
            return entry.Pointer == this && !entry.PendingRemove && !entry.InitializationFailed;
        })) {
        error = "Sweep requires an active Rigidbody in a simulated scene";
        return false;
    }
    const auto *physics = runtime.GetPreparedPhysics();
    if (!physics) {
        error = "Sweep requires a prepared physics world";
        return false;
    }
    return physics->Sweep(*scene, *this, displacement, safeFraction, error);
}

bool RuntimePhysicsSystem::Sweep(const IScene &scene, const RigidbodyComponent &body, Vector3d displacement,
                                 double &safeFraction, std::string &error) const {
    if (!SessionReady(error)) return false;
    // Never synchronize here. The script is still choosing this step's targets;
    // consuming a pending command would make results depend on script order.
    const auto found = _Worlds.find(scene.GetInstanceID());
    if (found == _Worlds.end() || !found->second || !found->second->SnapshotKnown) {
        error = "Sweep requires a synchronized physics world";
        return false;
    }
    const auto &world = *found->second;
    const auto key = body.GetGameObject()->GetInstanceID();
    const auto dependency = world.ByTransform.find(key);
    const auto *record = dependency == world.ByTransform.end() ? nullptr : dependency->second.RootBody;
    if (!record) {
        const auto nested = world.Bodies.find(key);
        if (nested != world.Bodies.end()) record = &nested->second;
    }
    // The same object key can refer to a static body or a previous component.
    if (!record || record->ComponentID != body.GetComponentInstanceID()) {
        error = "Rigidbody has not been synchronized for Sweep";
        return false;
    }
    return world.Backend.Sweep(key, {displacement.X, displacement.Y, displacement.Z}, safeFraction, error);
}

bool RuntimePhysicsSystem::Raycast(IScene *scene, const WorldRay &ray, double maximum, PhysicsRaycastHit &output,
                                   const PhysicsQuerySettings &settings, std::string &error) {
    error.clear();
    output = {};
    auto *state = _Runtime.Find(scene);
    if (!_Runtime.IsInScene(state) || !state->IsSceneRoot() || !RuntimeMath::IsFinite(ray.Origin) ||
        !RuntimeMath::IsFinite(ray.Direction) || !std::isfinite(maximum) || maximum <= 0) {
        error = "Raycast requires a live scene, finite ray and positive maximum distance";
        return false;
    }
    Vector3d direction;
    if (!ray.Direction.TryNormalize(direction)) {
        error = "Raycast direction must be nonzero";
        return false;
    }
    const Vector3d displacement = direction * maximum;
    if (!RuntimeMath::IsFinite(displacement) || !RuntimeMath::IsFinite(ray.Origin + displacement)) {
        error = "Raycast displacement is too large";
        return false;
    }
    auto *world = QueryWorld(scene, false, error);
    if (!world)
        return false;
    GPhysics::RayHit hit;
    if (!world->Backend.Raycast(PhysicsPoint(ray.Origin), {displacement.X, displacement.Y, displacement.Z},
                                settings.CollisionMask, settings.IncludeTriggers, hit, IgnoredColliders(*world, settings)))
        return false;
    const auto identity = _Identities.find(hit.Collider);
    if (identity == _Identities.end())
        return false;
    output.Collider = identity->second.Identity;
    output.Position = RuntimePoint(hit.Position);
    output.Normal = RuntimeVector(hit.Normal);
    output.Distance = hit.Distance;
    return true;
}

RuntimePhysicsSystem::SceneWorld *RuntimePhysicsSystem::QueryWorld(IScene *scene, bool snapshotOnly, std::string &error) {
    if (!SessionReady(error)) return nullptr;
    if (snapshotOnly) {
        const auto found = _Worlds.find(scene->GetInstanceID());
        if (!scene->IsSimulationEnabled() || found == _Worlds.end() || !found->second || !found->second->SnapshotKnown) {
            error = "Shape queries during execution require a synchronized, simulated scene";
            return nullptr;
        }
        return found->second;
    }
    auto *world = EnsureWorld(scene, error);
    if (!world) return nullptr;
    // Queries in edit mode synchronize geometry, but neither integrate time nor
    // publish simulated poses or collision notifications.
    return Synchronize(scene, *world, 0, error) ? world : nullptr;
}

const std::vector<uint64_t> &RuntimePhysicsSystem::IgnoredColliders(SceneWorld &world, const PhysicsQuerySettings &settings) {
    auto &ignoredColliders = world.IgnoredKeys;
    ignoredColliders.clear();
    // Borrow the synchronized object's complete set, including compound
    // leaves. Multiple objects still concatenate in caller order.
    if (settings.IgnoredObjectIDs.size() == 1) {
        const auto found = world.CollidersByObject.find(settings.IgnoredObjectIDs.front());
        return found == world.CollidersByObject.end() ? ignoredColliders : found->second;
    }
    for (const auto object : settings.IgnoredObjectIDs) {
        const auto found = world.CollidersByObject.find(object);
        if (found != world.CollidersByObject.end())
            ignoredColliders.insert(ignoredColliders.end(), found->second.begin(), found->second.end());
    }
    return ignoredColliders;
}

bool RuntimePhysicsSystem::CastShape(IScene *scene, const PhysicsQueryShape &input, Vector3d displacement,
                                     std::vector<PhysicsShapeHit> &output, const PhysicsQuerySettings &settings,
                                     std::string &error) {
    auto *state = _Runtime.Find(scene);
    Quaternion rotation;
    if (!_Runtime.IsInScene(state) || !state->IsSceneRoot() || !RuntimeMath::IsFinite(input.Position) ||
        !input.Rotation.TryNormalize(rotation) || !RuntimeMath::IsFinite(displacement)) {
        error = "CastShape requires a live scene, finite pose with nonzero rotation, and finite displacement";
        return false;
    }
    GPhysics::QueryShape query;
    query.Transform = {PhysicsPoint(input.Position), PhysicsRotation(rotation)};
    if (const auto *box = std::get_if<BoxColliderShape>(&input.Geometry)) {
        query.Type = GPhysics::ShapeType::Box;
        query.HalfExtents = PhysicsVector(box->Size * 0.5f);
    } else if (const auto *sphere = std::get_if<SphereColliderShape>(&input.Geometry)) {
        query.Type = GPhysics::ShapeType::Sphere;
        query.Radius = sphere->Radius;
    } else {
        const auto &capsule = std::get<CapsuleColliderShape>(input.Geometry);
        query.Type = GPhysics::ShapeType::Capsule;
        query.Radius = capsule.Radius;
        query.HalfHeight = capsule.Height * 0.5f - capsule.Radius;
        // Only reuse the conversion, never any part of the query result.
        auto &orientation = _QueryOrientation;
        if (orientation.Valid && orientation.Axis == capsule.Axis &&
            std::memcmp(&orientation.Input, &rotation, sizeof(rotation)) == 0) {
            query.Transform.Rotation = orientation.Output;
        } else {
            if (!PhysicsCapsuleRotation(rotation, capsule.Axis, query.Transform.Rotation)) {
                error = "CastShape requires a valid capsule axis";
                return false;
            }
            orientation = {rotation, query.Transform.Rotation, capsule.Axis, true};
        }
    }
    const bool snapshotOnly = _Runtime.IsScriptExecutionEnabled();
    auto *world = QueryWorld(scene, snapshotOnly, error);
    if (!world)
        return false;
    auto &hits = world->ShapeHits;
    hits.clear();
    if (!world->Backend.CastShape(query, {displacement.X, displacement.Y, displacement.Z}, settings.CollisionMask,
                                  settings.IncludeTriggers, hits, error, IgnoredColliders(*world, settings)))
        return false;
    output.reserve(hits.size());
    const auto sceneID = scene->GetInstanceID();
    for (const auto &hit : hits) {
        const auto identity = _Identities.find(hit.Collider);
        if (identity == _Identities.end() || identity->second.Identity.SceneID != sceneID) {
            output.clear();
            error = "CastShape could not map a synchronized collider";
            return false;
        }
        // A running snapshot can outlive an attachment. Keep its pose and filter
        // data, but never expose a dead component or retarget it to a replacement.
        // Explicit synchronization can precede initialization callbacks.
        if (snapshotOnly) {
            const auto &id = identity->second.Identity;
            // Only AppendCollider registers identities. Object and component
            // serials are never reused, even when replacing a component.
            auto *collider = static_cast<IColliderComponent *>(ResolveComponent(id.ObjectID, id.ComponentID, false));
            if (!collider || !collider->GetColliderSettings().Enabled || collider->GetGameObject()->GetScene() != scene)
                continue;
        }
        output.push_back({identity->second.Identity, RuntimePoint(hit.Position), RuntimeVector(hit.Normal), hit.Fraction,
                          hit.Distance, hit.PenetrationDepth, hit.InitialOverlap});
    }
    // Tie-break on public identities, independent of backend key assignment.
    const auto earlier = [](const PhysicsShapeHit &a, const PhysicsShapeHit &b) {
        if (a.Fraction != b.Fraction)
            return a.Fraction < b.Fraction;
        if (a.PenetrationDepth != b.PenetrationDepth)
            return a.PenetrationDepth > b.PenetrationDepth;
        return std::tie(a.Collider.ObjectID, a.Collider.ComponentID) < std::tie(b.Collider.ObjectID, b.Collider.ComponentID);
    };
    if (!std::is_sorted(output.begin(), output.end(), earlier))
        std::sort(output.begin(), output.end(), earlier);
    return !output.empty();
}
} // namespace GRuntime
