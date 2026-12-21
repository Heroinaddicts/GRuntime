#include "GRuntimeExport.h"
#include "RuntimePhysicsApi.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace {
using namespace GRuntime;
static_assert(std::is_aggregate_v<PhysicsQueryShape> && std::is_aggregate_v<PhysicsShapeHit>);
constexpr double Origin = 100000.0005;
constexpr Vector3d Forward{10, 0, 0};
const PhysicsQueryShape Sphere{{Origin, 0, 0}, {}, SphereColliderShape{.25f}};

void Check(bool ok, const std::string &message) {
    if (!ok)
        throw std::runtime_error(message);
}

void Near(double value, double expected, const char *message) {
    Check(std::isfinite(value) && std::abs(value - expected) < .0002,
          std::string(message) + " expected " + std::to_string(expected) + ", got " + std::to_string(value));
}

IBoxColliderComponent *Box(IScene &scene, IGameObject *parent, double x, const char *name) {
    auto *object = scene.CreateGameObject(name, parent);
    Check(object, "Create box");
    object->GetTransform()->SetLocalPosition({x, 0, 0});
    auto *box = object->AddComponent<IBoxColliderComponent>();
    Check(box && box->SetShape({{1, 2, 2}}), "Add box");
    return box;
}

void CoordinatesAndFilters(IGRuntime &runtime, IPhysicsShapeQueries &queries) {
    std::string error;
    const auto original = runtime.GetProjectSettings();
    auto settings = original;
    settings.CollisionMatrix.fill(0);
    settings.LayerNames[31] = "Query target";
    Check(runtime.SetProjectSettings(settings, error), error);
    auto *scene = runtime.CreateScene("Coordinates");
    Check(scene, "Create coordinates scene");
    auto *target = Box(*scene, nullptr, 0, "Target")->GetGameObject();
    Check(target->SetLayer(31), "Set highest layer");
    PhysicsShapeHit hit;
    PhysicsQuerySettings filter;
    filter.CollisionMask = 1u << 31;
    filter.IgnoredObjectIDs = {0, std::numeric_limits<std::uint64_t>::max()};
    for (const double base : {0., -10000., 10000., -100000., 100000.}) {
        const WorldPoint start{base + .0005, -base + .0003, base - .0007};
        target->GetTransform()->SetLocalPosition({start.X + 3.002, start.Y, start.Z});
        // Apply the capsule's local Z axis before the world quarter turn about Y.
        const PhysicsQueryShape capsule{start, {0, 1, 0, 1}, CapsuleColliderShape{.25f, 2, PhysicsAxis::Z}};
        Check(queries.CastShape(scene, capsule, {4, 0, 1}, hit, filter, error), error);
        Near(hit.Fraction, 1.502 / 4, "Diagonal fraction");
        Near(hit.Distance, 1.502 / 4 * std::sqrt(17.), "Diagonal distance");
        Near(hit.Position.X, start.X + 2.502, "World X");
        Near(hit.Position.Y, start.Y, "World Y");
        Near(hit.Position.Z, start.Z + 1.502 / 4, "World Z");
    }
    target->GetTransform()->SetLocalPosition({Origin + 3, 0, 0});
    Check(target->SetLayer(IgnoreRaycastLayer), "Set ignored layer");
    Check(!queries.CastShape(scene, Sphere, Forward, hit, {}, error) && error.empty(), "Default ignored layer");
    filter.CollisionMask = 1u << IgnoreRaycastLayer;
    Check(queries.CastShape(scene, Sphere, Forward, hit, filter, error), "Explicit mask consulted collision matrix");
    Check(runtime.DestroyScene(scene) && runtime.SetProjectSettings(original, error), "Restore project settings");
}

void SphereContacts(IGRuntime &runtime, IPhysicsShapeQueries &queries) {
    auto *scene = runtime.CreateScene("Sphere contacts");
    Check(scene, "Create sphere contacts scene");
    auto *target = scene->CreateGameObject("Sphere");
    Check(target, "Create sphere");
    auto *sphere = target->AddComponent<ISphereColliderComponent>();
    Check(sphere && sphere->SetShape({.5f}), "Configure sphere");
    target->GetTransform()->SetLocalPosition({Origin, 0, 0});
    PhysicsShapeHit hit;
    std::string error;
    Check(queries.OverlapShape(scene, Sphere, hit, {}, error) && hit.InitialOverlap, "Concentric spheres");
    Near(hit.PenetrationDepth, .75, "Concentric depth");
    Near(hit.Position.X - Origin, .5 * hit.Normal.X, "Target surface X");
    Near(hit.Position.Y, .5 * hit.Normal.Y, "Target surface Y");
    Near(hit.Position.Z, .5 * hit.Normal.Z, "Target surface Z");
    target->GetTransform()->SetLocalPosition({Origin + 3, .75, 0});
    Check(!queries.CastShape(scene, Sphere, Forward, hit, {}, error) && error.empty(), "Grazing sphere blocked");
    target->GetTransform()->SetLocalPosition({Origin + .75, 0, 0});
    Check(!queries.CastShape(scene, Sphere, {-1, 0, 0}, hit, {}, error) && error.empty(), "Separating contact");
    Check(queries.CastShape(scene, Sphere, Forward, hit, {}, error) && hit.Fraction == 0 && !hit.InitialOverlap,
          "Inward motion should hit at initial contact");
    Check(runtime.DestroyScene(scene), "Destroy sphere contacts scene");
}

void InitialOrder(IGRuntime &runtime, IPhysicsShapeQueries &queries) {
    auto *scene = runtime.CreateScene("Overlap order");
    Check(scene, "Create overlap scene");
    auto *shallow = Box(*scene, nullptr, Origin + .7, "Shallow");
    auto *deep = Box(*scene, nullptr, Origin + .6, "Deep");
    auto *second = Box(*scene, nullptr, Origin + .6, "Equal depth");
    std::string error;
    PhysicsShapeHit hit;
    std::vector<PhysicsShapeHit> hits;
    Check(queries.OverlapShape(scene, Sphere, hits, {}, error) && hits.size() == 3 &&
          hits[0].Collider.ComponentID == deep->GetComponentInstanceID() &&
          hits[1].Collider.ComponentID == second->GetComponentInstanceID() &&
          hits[2].Collider.ComponentID == shallow->GetComponentInstanceID(), "Depth and identity order");
    Check(queries.OverlapShape(scene, Sphere, hit, {}, error) && hit.Collider == hits.front().Collider,
          "Deepest initial penetration should win");
    Near(hit.PenetrationDepth, .15, "Deepest initial penetration");
    Check(queries.CastShape(scene, Sphere, Forward, hits, {}, error) && hits.size() == 3 &&
          hits.front().Collider == hit.Collider && hits.front().InitialOverlap, "Cast overlap deduplication");
    Check(runtime.DestroyScene(scene), "Destroy overlap scene");
}

void LiveTargets(IGRuntime &runtime, IPhysicsShapeQueries &queries) {
    auto *scene = runtime.CreateScene("Live targets");
    Check(scene, "Create live target scene");
    auto *old = Box(*scene, nullptr, Origin + 3, "Replaceable");
    auto *object = old->GetGameObject();
    auto *far = Box(*scene, nullptr, Origin + 5, "Survivor");
    std::string error;
    PhysicsShapeHit hit;
    std::vector<PhysicsShapeHit> hits;
    Check(runtime.BeginExecution(error), error);
    Check(queries.CastShape(scene, Sphere, Forward, hit, {}, error), error);
    const auto original = hit.Collider;
    Check(original.ComponentID == old->GetComponentInstanceID(), "Original component");
    Check(object->RemoveComponentInstance(original.ComponentID), "Remove collider between steps");
    auto *replacement = object->AddComponent<IBoxColliderComponent>();
    Check(replacement && replacement->GetComponentInstanceID() != original.ComponentID, "Replacement identity");
    Check(queries.CastShape(scene, Sphere, Forward, hits, {}, error) && hits.size() == 1 &&
          hits.front().Collider.ComponentID == far->GetComponentInstanceID(),
          "Stale shape mapped to removed or unsynchronized component");
    Check(!queries.CastShape(scene, Sphere, {4, 0, 0}, hit, {}, error) && error.empty() &&
          hit.Collider == ColliderIdentity{} && hit.Distance == 0, "Stale-only single hit");
    Check(runtime.SynchronizePhysics(error), error);
    Check(queries.CastShape(scene, Sphere, Forward, hit, {}, error) &&
          hit.Collider.ObjectID == original.ObjectID && hit.Collider.ComponentID == replacement->GetComponentInstanceID(),
          "Replacement not visible after synchronization");
    auto settings = replacement->GetColliderSettings();
    settings.Enabled = false;
    Check(replacement->SetColliderSettings(settings), "Disable replacement");
    far->GetGameObject()->SetActive(false);
    Check(!queries.CastShape(scene, Sphere, Forward, hits, {}, error) && error.empty() && hits.empty(),
          "Disabled targets leaked from snapshot");
    far->GetGameObject()->SetActive(true);
    Check(runtime.SynchronizePhysics(error) && queries.CastShape(scene, Sphere, Forward, hit, {}, error),
          "Reactivated target unavailable");
    Check(scene->DestroyGameObject(far->GetGameObject()), "Destroy target between steps");
    Check(!queries.CastShape(scene, Sphere, Forward, hit, {}, error) && error.empty() &&
          hit.Collider == ColliderIdentity{}, "Destroyed target leaked from snapshot");
    auto *late = runtime.CreateScene("Not synchronized");
    Check(late && !queries.CastShape(late, Sphere, Forward, hit, {}, error) && !error.empty() &&
          hit.Collider == ColliderIdentity{}, "Missing world must not synchronize implicitly");
    Check(runtime.EndExecution(error), error);
    Check(runtime.DestroyScene(late) && runtime.DestroyScene(scene), "Destroy live target scenes");
}

struct SnapshotProbe final : IFixedStepListener {
    IPhysicsShapeQueries &Queries;
    IScene *Scene;
    double Before = -1, After = -1;
    SnapshotProbe(IPhysicsShapeQueries &queries, IScene *scene) : Queries(queries), Scene(scene) {}
    double Read() const {
        PhysicsShapeHit hit;
        std::string error;
        return Queries.CastShape(Scene, Sphere, Forward, hit, {}, error) ? hit.Distance : -1;
    }
    void OnBeforeFixedStep(const FixedStepEvent &) override { Before = Read(); }
    void OnAfterFixedStep(const FixedStepEvent &step) override {
        if (step.Success)
            After = Read();
    }
};

void Run(IGRuntime &runtime, IScene *foreign) {
    auto *queries = dynamic_cast<IPhysicsShapeQueries *>(&runtime);
    Check(queries, "Runtime does not expose IPhysicsShapeQueries");
    auto *scene = runtime.CreateScene("Shape queries");
    Check(scene, "Create scene");
    auto *root = scene->CreateGameObject("Frame");
    root->GetTransform()->SetLocalPosition({Origin, 0, 0});
    auto *body = root->AddComponent<IRigidbodyComponent>();
    Check(body && body->SetMotionType(PhysicsMotionType::Kinematic), "Configure compound");
    auto *first = Box(*scene, root, 3, "Near");
    auto *second = Box(*scene, root, 5, "Far");
    auto *separate = Box(*scene, root, 7, "Independent");
    auto *otherBody = separate->GetGameObject()->AddComponent<IRigidbodyComponent>();
    Check(otherBody && otherBody->SetMotionType(PhysicsMotionType::Kinematic), "Configure separate body");
    Check(first->GetGameObject()->SetLayer(4), "Layer");
    auto *trigger = Box(*scene, nullptr, Origin + 1, "Sensor");
    auto flags = trigger->GetColliderSettings();
    flags.IsTrigger = true;
    Check(trigger->SetColliderSettings(flags), "Configure trigger");

    std::string error = "stale";
    PhysicsShapeHit hit;
    std::vector<PhysicsShapeHit> hits;
    PhysicsQuerySettings settings;
    Check(queries->CastShape(scene, Sphere, Forward, hits, settings, error), error);
    const ColliderIdentity identity{scene->GetInstanceID(), first->GetGameObject()->GetInstanceID(),
                                    first->GetComponentInstanceID()};
    Check(error.empty() && hits.size() == 3 && hits.front().Collider == identity &&
          hits[1].Collider.ComponentID == second->GetComponentInstanceID(), "Compound identities/order");
    Check(queries->CastShape(scene, Sphere, Forward, hit, settings, error) && hit.Collider == identity &&
          !hit.InitialOverlap && hit.PenetrationDepth == 0, "Nearest hit");
    Near(hit.Fraction, .225, "Fraction");
    Near(hit.Distance, 2.25, "Travel");
    Near(hit.Normal.X, -1, "Target outward normal");
    Near(hit.Position.X, Origin + 2.5, "Target contact");
    settings.IncludeTriggers = true;
    Check(queries->CastShape(scene, Sphere, Forward, hits, settings, error) && hits.size() == 4 &&
          hits.front().Collider.ComponentID == trigger->GetComponentInstanceID(), "Include trigger");
    settings.CollisionMask = 1u << 4;
    Check(queries->CastShape(scene, Sphere, Forward, hits, settings, error) && hits.size() == 1 &&
          hits.front().Collider == identity, "Layer filter");
    settings.CollisionMask = 0;
    Check(!queries->CastShape(scene, Sphere, Forward, hits, settings, error) && hits.empty() && error.empty(),
          "Zero mask must miss");
    settings = {};
    settings.IgnoredObjectIDs = {identity.ObjectID, identity.ObjectID};
    Check(queries->CastShape(scene, Sphere, Forward, hits, settings, error) && hits.size() == 2 &&
          hits.front().Collider.ComponentID == second->GetComponentInstanceID(), "Ignoring leaf removed sibling");
    settings.IgnoredObjectIDs = {root->GetInstanceID()};
    Check(queries->CastShape(scene, Sphere, Forward, hits, settings, error) && hits.size() == 1 &&
          hits.front().Collider.ComponentID == separate->GetComponentInstanceID(), "Ignore compound, keep independent");

    const PhysicsQueryShape box{Sphere.Position, {0, 0, 1, 1}, BoxColliderShape{{.5f, 2, .5f}}};
    Check(queries->CastShape(scene, box, Forward, hit, {}, error), error);
    Near(hit.Distance, 1.5, "Rotated box full dimensions");
    PhysicsQueryShape capsule{Sphere.Position, {}, CapsuleColliderShape{.25f, 2, PhysicsAxis::X}};
    Check(queries->CastShape(scene, capsule, Forward, hit, {}, error), error);
    Near(hit.Distance, 1.5, "Capsule full height along local X");
    capsule.Rotation = {0, 0, 1, 1};
    Check(queries->CastShape(scene, capsule, Forward, hit, {}, error), error);
    Near(hit.Distance, 2.25, "Rotate local axis by world pose");
    capsule.Position.X += 2.25;
    Check(!queries->OverlapShape(scene, capsule, hit, {}, error) && error.empty() && !hit.Collider.ComponentID,
          "Tangency is not penetration");
    capsule.Position.X += .1;
    Check(queries->OverlapShape(scene, capsule, hit, {}, error) && hit.InitialOverlap && hit.Distance == 0 &&
          hit.Fraction == 0 && hit.Collider == identity, "Initial overlap");
    Near(hit.PenetrationDepth, .1, "Penetration depth");
    Check(queries->OverlapShape(scene, capsule, hits, {}, error) && hits.size() == 1, "Overlap all");

    auto invalid = [&](IScene *target, PhysicsQueryShape shape, Vector3d delta = Forward) {
        std::string why;
        PhysicsShapeHit stale;
        stale.Collider = identity;
        stale.Distance = 5;
        return !queries->CastShape(target, shape, delta, stale, {}, why) && !why.empty() &&
               !stale.Collider.ComponentID && stale.Distance == 0;
    };
    Check(invalid(nullptr, Sphere) && invalid(foreign, Sphere) &&
          invalid(scene, {{std::numeric_limits<double>::quiet_NaN(), 0, 0}, {}, SphereColliderShape{1}}) &&
          invalid(scene, {{}, {0, 0, 0, 0}, SphereColliderShape{1}}) &&
          invalid(scene, {{}, {}, BoxColliderShape{{1, 0, 1}}}) && invalid(scene, {{}, {}, SphereColliderShape{-1}}) &&
          invalid(scene, {{}, {}, CapsuleColliderShape{.5f, .99f}}) &&
          invalid(scene, {{}, {}, CapsuleColliderShape{.5f, 2, static_cast<PhysicsAxis>(99)}}) &&
          invalid(scene, Sphere, {std::numeric_limits<double>::infinity(), 0, 0}), "Invalid inputs accepted");
    Check(!queries->OverlapShape(nullptr, Sphere, hits, {}, error) && hits.empty() && !error.empty(),
          "Failed query retained hits");
    bool rejected = false;
    std::thread worker([&] { rejected = invalid(scene, Sphere); });
    worker.join();
    Check(rejected, "Worker thread entered the physics world");
    Check(runtime.BeginConstruction(error), error);
    Check(invalid(scene, Sphere), "Construction allowed a query");
    Check(runtime.EndConstruction(error), error);

    first->GetGameObject()->GetTransform()->SetLocalPosition({3.25, 0, 0});
    Check(queries->CastShape(scene, Sphere, Forward, hit, {}, error), error);
    Near(hit.Distance, 2.5, "Edited collider");
    Check(runtime.BeginExecution(error), error);
    Check(body->MoveKinematic({Origin + .5, 0, 0}, {}), "Queue target");
    Check(queries->CastShape(scene, Sphere, Forward, hit, {}, error), error);
    Near(hit.Distance, 2.5, "Query applied pending movement");
    SnapshotProbe probe(*queries, scene);
    auto *steps = dynamic_cast<IFixedStepRuntime *>(&runtime);
    Check(steps && steps->RegisterFixedStepListener(&probe), "Register step probe");
    constexpr float dt = 1.f / 60.f;
    runtime.AdvanceFrame(dt, 1, dt);
    steps->UnregisterFixedStepListener(&probe);
    Near(probe.Before, 2.5, "Pre-step query consumed movement");
    Near(probe.After, 3, "Post-step query still sees stale pose");
    Check(queries->CastShape(scene, Sphere, Forward, hit, {}, error), error);
    Near(hit.Distance, 3, "Read updated snapshot");
    scene->SetSimulationEnabled(false);
    Check(invalid(scene, Sphere), "Paused scene exposed stale snapshot");
    scene->SetSimulationEnabled(true);
    Check(runtime.EndExecution(error), error);
    Check(runtime.DestroyScene(scene), "Destroy scene");
    Check(hit.Collider == identity, "Borrowed hit identity");
    LiveTargets(runtime, *queries);
    CoordinatesAndFilters(runtime, *queries);
    InitialOrder(runtime, *queries);
    SphereContacts(runtime, *queries);
    std::cout << "PASS shape queries, filters, units, identities, invalidation and snapshot timing\n";
}
}

int main(int argc, char **argv) {
    try {
        Check(argc == 2, "Expected Runtime SDK directory");
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime), "Load Runtime");
        std::unique_ptr<GRuntime::IGRuntime> other(Export(argv[1]));
        Check(bool(other), "Load second Runtime");
        auto *foreign = other->CreateScene("Foreign");
        Check(foreign, "Create foreign scene");
        Run(*runtime, foreign);
        return 0;
    } catch (const std::exception &failure) {
        std::cerr << "FAIL " << failure.what() << '\n';
        return 1;
    }
}
