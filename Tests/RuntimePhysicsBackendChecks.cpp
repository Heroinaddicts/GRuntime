#include "GRuntimeExport.h"
#include "RuntimePhysicsApi.h"
#include "RuntimeResourceApi.h"
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace GRuntime;
using Instance = std::unique_ptr<IGRuntime>;

void Check(bool ok, const std::string &message) {
    if (!ok)
        throw std::runtime_error(message);
}
Instance Open(const char *sdk) {
    Instance runtime(Export(sdk));
    Check(bool(runtime), "Cannot load Runtime");
    return runtime;
}
void Select(IGRuntime &runtime, PhysicsBackend backend) {
    auto settings = runtime.GetProjectSettings();
    settings.PhysicsBackend = backend;
    std::string error;
    Check(runtime.CanApplyProjectSettings(settings, error), error);
    Check(runtime.SetProjectSettings(settings, error), error);
    Check(runtime.GetProjectSettings() == settings && error.empty(), "Wrong backend selected");
}
void Reject(IGRuntime &runtime, PhysicsBackend backend) {
    const auto before = runtime.GetProjectSettings();
    auto next = before;
    next.PhysicsBackend = backend;
    next.LayerNames[12] = "Cannot publish";
    next.AntiAliasing = AntiAliasingMode::SSAA2x;
    std::string error;
    Check(!runtime.CanApplyProjectSettings(next, error) && !error.empty(), "Accepted invalid backend preflight");
    error.clear();
    Check(!runtime.SetProjectSettings(next, error) && !error.empty() && runtime.GetProjectSettings() == before,
          "Failed switch changed settings or lost the error");
    std::cout << "Rejected: " << error << '\n';
}
PhysicsBackend Other(PhysicsBackend backend) {
    return backend == PhysicsBackend::Jolt ? PhysicsBackend::PhysX : PhysicsBackend::Jolt;
}
void Probe(const IGRuntime &runtime, PhysicsBackend backend, bool expected) {
    const auto *probe = dynamic_cast<const IPhysicsBackendProbe *>(&runtime);
    Check(probe, "Missing physics backend probe");
    const auto original = runtime.GetProjectSettings();
    std::string error = "stale diagnostic";
    const bool available = probe->IsPhysicsBackendAvailable(backend, error);
    Check(available == expected && error.empty() == expected && error != "stale diagnostic",
          "Unexpected backend probe result: " + error);
    Check(runtime.GetProjectSettings() == original, "Probe published candidate backend");
}

// Flat top at y=0. The same source serves triangle, convex, and native
// artifact fallback paths. Per-kind counters distinguish restore from recook.
struct Source final : IRuntimeResourceProvider {
    MeshRenderData Mesh;
    CookedMeshCollisionData Artifacts;
    unsigned Reads = 0, TriangleReads = 0, ConvexReads = 0;
    std::function<void()> OnArtifact;
    Source() {
        const float points[] = {-1,0,-1, 1,0,-1, 1,0,1, -1,0,1, 0,-1,0};
        const std::uint32_t indices[] = {0,2,1, 0,3,2, 0,1,4, 1,2,4, 2,3,4, 3,0,4};
        Mesh.VertexCount = 5;
        Mesh.VertexStride = 12;
        Mesh.IndexCount = 18;
        Mesh.IndexOffset = sizeof(points);
        Mesh.Bytes.resize(sizeof(points) + sizeof(indices));
        std::memcpy(Mesh.Bytes.data(), points, sizeof(points));
        std::memcpy(Mesh.Bytes.data() + sizeof(points), indices, sizeof(indices));
    }
    std::uint64_t GetRevision() const override { return 1; }
    bool LoadMesh(const ResourceReference &, MeshRenderData &mesh, std::string &) override {
        ++Reads;
        mesh = Mesh;
        return true;
    }
    bool LoadMeshCollision(const ResourceReference &, bool convex, std::vector<std::uint8_t> &bytes,
                           std::string &) override {
        ++(convex ? ConvexReads : TriangleReads);
        if (OnArtifact) OnArtifact();
        bytes = convex ? Artifacts.Convex : Artifacts.Triangle;
        return true;
    }
    bool LoadMaterial(const ResourceReference &, MaterialRenderData &, std::string &) override { return false; }
    bool LoadTexture(const ResourceReference &, TextureRenderData &, std::string &) override { return false; }
};

MeshCollisionCooker DetachedCooker(const char *sdk, PhysicsBackend backend, bool both) {
    auto runtime = Open(sdk);
    Select(*runtime, backend);
    const auto cooker = runtime->GetMeshCollisionCooker();
    Check(cooker.Cook && cooker.Format, "Cooker not available");
    if (both) {
        Select(*runtime, Other(backend));
        Check(runtime->GetMeshCollisionCooker().Format != cooker.Format, "Stale format after cooker switch");
    } else {
        Reject(*runtime, Other(backend));
    }
    return cooker;
}
CookedMeshCollisionData Cook(MeshCollisionCooker cooker) {
    Source source;
    const auto &mesh = source.Mesh;
    std::string error;
    bool ok = false;
    std::thread worker([&] {
        ok = cooker.Cook({mesh.Bytes, mesh.VertexCount, mesh.VertexStride, mesh.IndexCount,
                          mesh.PositionOffset, mesh.IndexOffset}, source.Artifacts, error);
    });
    worker.join();
    Check(ok && error.empty() && !source.Artifacts.Triangle.empty() && !source.Artifacts.Convex.empty(),
          "Offline cooker did not produce both native artifacts: " + error);
    return source.Artifacts;
}

void Exercise(IGRuntime &runtime, Source &source, bool foreign) {
    const auto backend = runtime.GetProjectSettings().PhysicsBackend;
    runtime.SetResourceProvider(&source);
    auto *scene = runtime.CreateScene("Backend exercise");
    Check(scene, "Create scene");
    std::string error;
    std::uint64_t colliderIDs[2]{};
    for (int i = 0; i < 2; ++i) {
        auto *object = scene->CreateGameObject(i ? "Convex" : "Triangles");
        object->GetTransform()->SetLocalPosition({4. * i, 0, 0});
        auto *collider = object->AddComponent<IMeshColliderComponent>();
        const ResourceReference ref{"1133557799aabbccddeeff0011223344", std::uint64_t(i + 1)};
        Check(collider && collider->SetShape({ref, i != 0}), "Set collider");
        colliderIDs[i] = collider->GetComponentInstanceID();
    }
    for (int i = 0; i < 2; ++i) {
        PhysicsRaycastHit hit;
        Check(runtime.Raycast(scene, {{4. * i + .2, 4, 0}, {0,-1,0}}, 8, hit, {}, error), error);
        Check(hit.Collider.ComponentID == colliderIDs[i] && std::abs(hit.Position.Y) < .002 && hit.Normal.Y > .99f,
              "Wrong cooked surface");
    }
    Reject(runtime, static_cast<PhysicsBackend>(255));
    auto *shapeQueries = dynamic_cast<IPhysicsShapeQueries *>(&runtime);
    PhysicsShapeHit shape;
    Check(shapeQueries && shapeQueries->CastShape(scene, {{.2, 4, 0}, {}, SphereColliderShape{.25f}},
          {0,-6,0}, shape, {}, error) && std::abs(shape.Distance - 3.75) < .005, "Wrong shape query: " + error);
    auto *ball = scene->CreateGameObject("Falling sphere");
    ball->GetTransform()->SetLocalPosition({.2, 1.5, 0});
    auto *sphere = ball->AddComponent<ISphereColliderComponent>();
    Check(sphere && sphere->SetShape({.25f}) && ball->AddComponent<IRigidbodyComponent>(), "Create falling sphere");
    unsigned contacts = 0;
    sphere->RegisterCollisionEnter([&](const auto &event) {
        if (event.Other.ComponentID == colliderIDs[0])
            ++contacts;
    });
    Check(runtime.BeginExecution(error), error);
    for (int i = 0; i < 120; ++i)
        runtime.FixedUpdate(1.f / 60.f);
    const auto y = ball->GetTransform()->GetWorldMatrix().Translation().Y;
    std::cout << (backend == PhysicsBackend::Jolt ? "Jolt" : "PhysX") << (foreign ? " foreign" : " native")
              << " y=" << y << " restored candidates=" << source.TriangleReads << "/" << source.ConvexReads
              << " raw=" << source.Reads << " floor contacts=" << contacts << '\n';
    Check(contacts && std::abs(y - .25) < .04, "Sphere did not contact and settle on the cooked triangle floor");
    Check(source.TriangleReads == 1 && source.ConvexReads == 1 && source.Reads == (foreign ? 2u : 0u),
          "Expected one restore per shape and raw reads only for foreign artifacts");
    Check(runtime.EndExecution(error), error);
    Check(runtime.DestroyScene(scene), "Destroy scene");
    runtime.SetResourceProvider(nullptr);
    auto updated = runtime.GetProjectSettings();
    updated.LayerNames[12] = "Editable";
    Check(runtime.SetProjectSettings(updated, error), error);
}

bool Denied(IGRuntime &runtime, const RuntimeProjectSettings &next) {
    std::string error;
    if (runtime.CanApplyProjectSettings(next, error) || error.empty()) return false;
    error.clear();
    return !runtime.SetProjectSettings(next, error) && !error.empty();
}

struct DuringLog final : IRuntimeLogListener {
    std::function<void()> Invoke;
    void OnRuntimeLog(const RuntimeLogRecord &) override { Invoke(); }
};

void SwitchInPlace(const char *sdk, PhysicsBackend primary, bool both, MeshCollisionCooker original) {
    Source source;
    source.Artifacts = Cook(original);
    auto owner = Open(sdk);
    auto &runtime = *owner;
    Select(runtime, primary);
    runtime.SetResourceProvider(&source);
    auto *scene = runtime.CreateScene("Unsaved scene");
    auto *floor = scene->CreateGameObject("Unsaved floor");
    auto *collider = floor->AddComponent<IMeshColliderComponent>();
    Check(collider && collider->SetShape({{"1133557799aabbccddeeff0011223344", 1}, false}), "Floor shape");
    auto *ball = scene->CreateGameObject("Unsaved ball");
    ball->GetTransform()->SetLocalPosition({.2, 1.5, 0});
    auto *sphere = ball->AddComponent<ISphereColliderComponent>();
    auto *body = ball->AddComponent<IRigidbodyComponent>();
    Check(body && sphere && sphere->SetShape({.25f}) && body->SetMass(2.f), "Ball settings");
    const auto *sweep = dynamic_cast<const IRigidbodySweep *>(body);
    Check(sweep, "Missing rigidbody sweep");
    const auto ballID = ball->GetInstanceID();
    const auto groundID = collider->GetComponentInstanceID();
    auto next = runtime.GetProjectSettings();
    next.PhysicsBackend = Other(primary);
    std::string error;
    bool callbackDenied = false, enterDenied = false;
    unsigned entries = 0, exits = 0;
    source.OnArtifact = [&] { callbackDenied = Denied(runtime, next); };
    const auto enter = sphere->RegisterCollisionEnter([&](const auto &event) {
        if (event.Other.ComponentID == groundID) {
            ++entries;
            enterDenied = Denied(runtime, next);
        }
    });
    const auto exit = sphere->RegisterCollisionExit([&](const auto &) { ++exits; });
    const auto query = [&] {
        PhysicsRaycastHit hit;
        Check(runtime.Raycast(scene, {{-.5, 4, 0}, {0,-1,0}}, 8, hit, {}, error) &&
              hit.Collider.ComponentID == groundID, "Missing original floor after switch");
    };
    query();
    Check(callbackDenied && source.TriangleReads == 1 && !source.Reads, "Provider reentered backend switch");
    Reject(runtime, both ? static_cast<PhysicsBackend>(255) : Other(primary));
    auto same = runtime.GetProjectSettings();
    same.LayerNames[13] = "Kept";
    Check(runtime.SetProjectSettings(same, error), error);
    next = same;
    next.PhysicsBackend = Other(primary);
    bool wrongThreadDenied = false;
    std::thread worker([&] { wrongThreadDenied = Denied(runtime, next); });
    worker.join();
    Check(wrongThreadDenied, "Backend changed from worker");
    Check(runtime.BeginConstruction(error), error);
    Check(Denied(runtime, next), "Construction accepted a backend switch");
    Check(runtime.EndConstruction(error), error);
    DuringLog listener;
    bool logDenied = false;
    listener.Invoke = [&] { logDenied = Denied(runtime, next); };
    Check(runtime.RegisterLogListener(&listener), "Log listener");
    runtime.Log(RuntimeLogLevel::Debug, "Switch from a log callback");
    runtime.UnregisterLogListener(&listener);
    Check(logDenied, "Log callback accepted a backend switch");
    Check(runtime.CanApplyProjectSettings(next, error) == both, "Unexpected result of backend preflight");
    double fraction = 0;
    Check(sweep->Sweep({.1, 0, 0}, fraction, error) && fraction == 1,
          "Rejected change or preflight discarded the prepared world");
    query();
    Check(runtime.GetProjectSettings() == same && source.TriangleReads == 1 && !source.Reads,
          "Rejected or same-backend change disturbed the live world");

    const auto play = [&] {
        const unsigned previous = entries;
        enterDenied = false;
        Check(runtime.BeginExecution(error), error);
        Check(Denied(runtime, next), "Playing Runtime accepted backend change between frames");
        for (unsigned step = 0; step < 120; ++step) runtime.FixedUpdate(1.f / 60.f);
        Check(entries == previous + 1 && !exits && enterDenied &&
              std::abs(ball->GetTransform()->GetWorldMatrix().Translation().Y - .25) < .04,
              "Old contact leaked or subscription, callback guard or floor collision lost");
        Check(runtime.EndExecution(error), error);
    };
    if (both) {
        for (unsigned pass = 0; pass < 2; ++pass) {
            const auto reads = source.TriangleReads;
            const auto old = runtime.GetMeshCollisionCooker();
            Check(runtime.SetProjectSettings(next, error), error);
            Check(source.TriangleReads == reads && runtime.GetProjectSettings() == next,
                  "Switch synchronized the scene eagerly");
            Check(!sweep->Sweep({.1, 0, 0}, fraction, error) && !error.empty(),
                  "A sweep used the retired world before first synchronization");
            const auto current = runtime.GetMeshCollisionCooker();
            Check(current.Format && current.Format != old.Format && current.Cook && current.Cook != old.Cook,
                  "Wrong cooker after switch");
            Check(runtime.QueryGameObject(ballID) == ball && ball->GetScene() == scene &&
                  ball->GetComponent<IRigidbodyComponent>() == body && body->GetMass() == 2.f &&
                  floor->GetComponent<IMeshColliderComponent>() == collider &&
                  std::abs(ball->GetTransform()->GetWorldMatrix().Translation().Y - 1.5) < 1.e-8,
                  "Unsaved object, component or authored transform lost");
            next.PhysicsBackend = Other(next.PhysicsBackend);
            callbackDenied = false;
            query();
            Check(source.TriangleReads == reads + 1 && source.Reads == 1 && callbackDenied,
                  "Expected native restore on return, source recook on foreign backend");
            Check(sweep->Sweep({.1, 0, 0}, fraction, error) && fraction == 1,
                  "Query did not prepare the new world for sweeps");
            play();
        }
        Check(runtime.GetMeshCollisionCooker().Format == original.Format, "Did not return to original format");

        // The lower-level script toggle does not call EndExecution's scene
        // reset. Retiring that live world must clear the published simulation.
        Check(runtime.SetScriptExecutionEnabled(true, error), error);
        Check(body->SetLinearVelocity({3, 0, 0}), "Velocity setup");
        runtime.FixedUpdate(1.f / 60.f);
        Check(ball->GetTransform()->GetWorldMatrix().Translation().X > .23,
              "Fixture did not publish a simulated pose");
        Check(runtime.SetScriptExecutionEnabled(false, error), error);
        Select(runtime, Other(primary));
        Check(std::abs(ball->GetTransform()->GetWorldMatrix().Translation().X - .2) < 1.e-8 &&
              body->GetLinearVelocity().Length() == 0 && !exits, "Retired motion or contact survived switch");
        Select(runtime, primary);
    } else {
        play();
        Reject(runtime, Other(primary));
    }
    Check(sphere->UnregisterCollisionEnter(enter) && sphere->UnregisterCollisionExit(exit),
          "Collider lost its original subscription tokens");
    Check(runtime.DestroyScene(scene), "Destroy unsaved scene");
    runtime.SetResourceProvider(nullptr);
}

void RetireRemovedBody(const char *sdk, bool replace) {
    auto runtime = Open(sdk);
    Select(*runtime, PhysicsBackend::Jolt);
    auto *scene = runtime->CreateScene("Unpublished rigidbody change");
    auto *node = scene->CreateGameObject("Original transform");
    node->GetTransform()->SetLocalPosition({0, 2, 0});
    Check(node->AddComponent<ISphereColliderComponent>(), "Missing sphere");
    auto *old = node->AddComponent<IRigidbodyComponent>();
    Check(old, "Missing original body");
    const auto oldID = old->GetComponentInstanceID();
    std::string error;
    Check(runtime->BeginExecution(error) && runtime->EndExecution(error), error);
    Check(old->Teleport({8, 2, 0}, {}) && runtime->SynchronizePhysics(error), error);
    Check(node->GetTransform()->GetLocalPosition().X == 8, "Teleport did not publish a pose");
    Check(node->RemoveComponent<IRigidbodyComponent>(), "Remove original body");
    IRigidbodyComponent *replacement = nullptr;
    if (replace) {
        replacement = node->AddComponent<IRigidbodyComponent>();
        Check(replacement && replacement->GetComponentInstanceID() != oldID &&
              replacement->SetMass(4.f) && replacement->SetLinearVelocity({2, 0, 0}) &&
              replacement->Teleport({3, 2, 0}, {}, false), "Replacement body configuration");
    }
    Select(*runtime, PhysicsBackend::PhysX);
    Check(node->GetTransform()->GetLocalPosition().X == 0 &&
          node->GetTransform()->GetWorldMatrix().Translation().X == 0,
          "Removed body's published teleport survived backend retirement");
    Check(node->GetComponent<IRigidbodyComponent>() == replacement, "Replacement identity changed");
    if (replace) {
        Check(replacement->GetMass() == 4.f && replacement->GetLinearVelocity().X == 2.f,
              "Retirement modified the replacement body");
        Check(runtime->BeginExecution(error), error);
        Check(node->GetTransform()->GetLocalPosition().X == 3, "Replacement body's pending teleport lost");
        Check(runtime->EndExecution(error), error);
    }
}

void Run(const char *sdk, std::string_view mode) {
    const bool jolt = mode != "PhysX", physx = mode != "Jolt";
    Check(mode == "Both" || mode == "Jolt" || mode == "PhysX", "Expected Both, Jolt or PhysX");
    auto check = Open(sdk);
#if defined(GRUNTIME_TEST_MACOS)
    static_assert(DefaultPhysicsBackend == PhysicsBackend::Jolt);
#else
    static_assert(DefaultPhysicsBackend == PhysicsBackend::PhysX);
#endif
    Check(RuntimeProjectSettings{}.PhysicsBackend == DefaultPhysicsBackend &&
          check->GetProjectSettings().PhysicsBackend == DefaultPhysicsBackend, "Wrong target default");
    Probe(*check, PhysicsBackend::Jolt, jolt);
    Probe(*check, PhysicsBackend::PhysX, physx);
    Reject(*check, static_cast<PhysicsBackend>(255));
    if (!physx) Reject(*check, PhysicsBackend::PhysX);
    if (!jolt) Reject(*check, PhysicsBackend::Jolt);
    const bool defaultAvailable = DefaultPhysicsBackend == PhysicsBackend::Jolt ? jolt : physx;
    if (!defaultAvailable) {
        std::string error;
        Check(!check->SetProjectSettings(check->GetProjectSettings(), error) && !error.empty(),
              "Unchanged unavailable default passed validation");
        auto *scene = check->CreateScene("Unavailable backend");
        PhysicsRaycastHit hit;
        Check(scene && !check->Raycast(scene, {{0, 3, 0}, {0,-1,0}}, 4, hit, {}, error) && !error.empty(),
              "Missing backend returned an ordinary ray miss");
        Check(!check->SynchronizePhysics(error) && !error.empty(), "Unavailable backend synchronized");
        const auto invalid = check->GetMeshCollisionCooker();
        Check(!invalid.Cook && !invalid.Format && !check->BeginExecution(error) && !error.empty(),
              "Missing default silently switched to another backend");
        Check(check->DestroyScene(scene), "Destroy unavailable scene");
    } else {
        std::string error;
        Check(check->SetProjectSettings(check->GetProjectSettings(), error), error);
        Check(check->BeginExecution(error) && check->EndExecution(error), error);
        Check(check->GetProjectSettings().PhysicsBackend == DefaultPhysicsBackend,
              "Executing the default selection changed it");
    }
    const auto primary = jolt ? PhysicsBackend::Jolt : PhysicsBackend::PhysX;
    MeshCollisionCooker wrongThread;
    std::thread worker([&] { wrongThread = check->GetMeshCollisionCooker(); });
    worker.join();
    Check(!wrongThread.Cook && !wrongThread.Format, "Worker acquired the Runtime-owned cooker");
    if (jolt && physx) Select(*check, PhysicsBackend::PhysX);
    Select(*check, primary);
    std::string error;
    Check(check->BeginExecution(error), error);
    Reject(*check, Other(primary));
    Check(check->EndExecution(error), error);

    const auto first = DetachedCooker(sdk, primary, jolt && physx);
    SwitchInPlace(sdk, primary, jolt && physx, first);
    if (jolt && physx) {
        RetireRemovedBody(sdk, false);
        RetireRemovedBody(sdk, true);
    }
    const auto second = jolt && physx ? DetachedCooker(sdk, Other(primary), true) : MeshCollisionCooker{};
    Source a, b, wrongA, wrongB;
    auto left = Open(sdk);
    auto right = Open(sdk);
    Select(*left, primary);
    Select(*right, jolt && physx ? Other(primary) : primary);
    if (jolt && physx) {
        Check(first.Cook != second.Cook && first.Format != second.Format, "Backends share a cooker or format");
        b.Artifacts = Cook(second);
    }
    a.Artifacts = Cook(first);
    // Start the second world through a shape query, keep it live throughout
    // the first world's setup, simulation and teardown, then query it again.
    auto *scene = right->CreateScene("Independent world");
    Check(scene, "Create second scene");
    auto *object = scene->CreateGameObject("Ball");
    auto *ball = object->AddComponent<ISphereColliderComponent>();
    Check(ball && ball->SetShape({.5f}), "Create independent sphere");
    auto *queries = dynamic_cast<IPhysicsShapeQueries *>(right.get());
    PhysicsShapeHit shape;
    Check(queries && queries->CastShape(scene, {{0, 3, 0}, {}, SphereColliderShape{.25f}},
          {0,-5,0}, shape, {}, error) && std::abs(shape.Distance - 2.25) < .005,
          "First shape query did not create an independent world");
    const auto cooker = right->GetMeshCollisionCooker();
    // Availability probes never switch the active backend.
    Probe(*right, PhysicsBackend::Jolt, jolt);
    Probe(*right, PhysicsBackend::PhysX, physx);
    Probe(*right, static_cast<PhysicsBackend>(255), false);
    const auto after = right->GetMeshCollisionCooker();
    Check(cooker.Cook && cooker.Cook == after.Cook && cooker.Format == after.Format,
          "Probing changed the current mesh cooker");
    Reject(*right, static_cast<PhysicsBackend>(255));
    Exercise(*left, a, false);
    PhysicsRaycastHit hit;
    Check(right->Raycast(scene, {{0, 3, 0}, {0,-1,0}}, 5, hit, {}, error) &&
          std::abs(hit.Distance - 2.5) < .005, "First Runtime disturbed the second world");
    Check(right->DestroyScene(scene), "Destroy second scene");
    if (jolt && physx) {
        Exercise(*right, b, false);
        Check(left->GetMeshCollisionCooker().Format == first.Format &&
              right->GetMeshCollisionCooker().Format == second.Format, "Backend changed across Runtime instances");
        wrongA.Artifacts = b.Artifacts;
        wrongB.Artifacts = a.Artifacts;
        Exercise(*left, wrongA, true);
        Exercise(*right, wrongB, true);
    }
}
} // namespace

int main(int argc, char **argv) {
    try {
        Check(argc == 3, "Pass SDK directory and expected backends");
        Run(argv[1], argv[2]);
        std::cout << "PASS backend selection, collision, artifact isolation and cooker lifetime\n";
        return 0;
    } catch (const std::exception &failure) {
        std::cerr << "FAIL " << failure.what() << '\n';
        return 1;
    }
}
