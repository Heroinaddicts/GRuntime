#include "GRuntimeExport.h"
#include "RuntimePhysicsApi.h"
#include "Internal/RuntimeScriptBindings.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace GRuntime;
constexpr float Dt = 1.f / 60.f;
constexpr double Origin = 100000.0005;
constexpr Vector3d Forward{4, 0, 0};

void Check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

const IRigidbodySweep& Extension(const IRigidbodyComponent* body) {
    auto* sweep = dynamic_cast<const IRigidbodySweep*>(body);
    Check(sweep, "Missing optional IRigidbodySweep on an attached Rigidbody");
    return *sweep;
}

bool Rejected(const IRigidbodySweep& sweep, Vector3d displacement = Forward) {
    double fraction = 1;
    std::string error;
    return !sweep.Sweep(displacement, fraction, error) && fraction == 0 && !error.empty();
}

double Query(const IRigidbodySweep& sweep, Vector3d displacement = Forward) {
    double fraction = -1;
    std::string error = "stale";
    const bool success = sweep.Sweep(displacement, fraction, error);
    Check(success && error.empty() && fraction >= 0 && fraction <= 1, "Sweep: " + error);
    return fraction;
}

void Near(double actual, double expected, const char* label) {
    Check(std::isfinite(actual) && std::abs(actual - expected) < .0001,
          std::string(label) + " expected " + std::to_string(expected) + ", got " + std::to_string(actual));
}

// Sample on both sides of the command, while still inside a real script callback.
struct Sample { double X, Before, Queued; };
class Probe final : public ScriptBehaviour {
public:
    explicit Probe(IGRuntime*) {}
    static inline bool Unprepared = false;
    static inline std::vector<Sample> Samples;

    void OnInitialized(IGRuntime*) override {
        Unprepared = Rejected(Extension(GetGameObject()->GetComponent<IRigidbodyComponent>()));
    }
    void FixedUpdate(IGRuntime*, float) override {
        auto* body = GetGameObject()->GetComponent<IRigidbodyComponent>();
        const auto& sweep = Extension(body);
        const auto position = GetGameObject()->GetTransform()->GetWorldMatrix().Translation();
        const double before = Query(sweep);
        Check(body->MoveKinematic({position.X + .5, position.Y, position.Z}, {}), "MoveKinematic rejected");
        Samples.push_back({position.X - Origin, before, Query(sweep)});
    }
};

IBoxColliderComponent* Box(IScene& scene, const char* name, Vector3d offset, Vector3 size) {
    auto* object = scene.CreateGameObject(name);
    Check(object, name);
    object->GetTransform()->SetLocalPosition({Origin + offset.X, offset.Y, offset.Z});
    auto* box = object->AddComponent<IBoxColliderComponent>();
    Check(box && box->SetShape({size}), name);
    return box;
}

void CheckMotion(IGRuntime& runtime) {
    std::string error;
    Internal::RegisterScriptClass<Probe>("rigidbody-sweep", "Probe", __FILE__, {"sweep-source", 1});
    const auto registration = Internal::ScriptModuleTypes().back();
    Check(runtime.ReplaceGameLogicTypes({}, {registration}, {}, error), error);
    const auto original = runtime.GetProjectSettings();
    auto settings = original;
    settings.CollisionMatrix[3] &= ~(1u << 4);
    settings.CollisionMatrix[4] &= ~(1u << 3);
    Check(runtime.SetProjectSettings(settings, error), error);

    auto* scene = runtime.CreateScene("Compound sweep");
    Check(scene, "Create scene");
    Box(*scene, "Floor", {0, -.5, 0}, {20, 1, 20});
    Box(*scene, "Wall", {3.25, 1, 0}, {1, 3, 2});
    auto* masked = Box(*scene, "Masked", {2.25, 1, 0}, {.25f, 2, 2});
    Check(masked->GetGameObject()->SetLayer(4), "Set masked layer");
    auto* sensor = Box(*scene, "Sensor", {1.25, 1, 0}, {.25f, 2, 2});
    auto trigger = sensor->GetColliderSettings();
    trigger.IsTrigger = true;
    Check(sensor->SetColliderSettings(trigger), "Configure sensor");

    auto* parent = scene->CreateGameObject("Body");
    parent->GetTransform()->SetLocalPosition({Origin, 1, 0});
    auto* body = parent->AddComponent<IRigidbodyComponent>();
    Check(body && body->SetMotionType(PhysicsMotionType::Kinematic) && body->SetInterpolate(true), "Configure body");
    auto* child = scene->CreateGameObject("Offset capsule", parent);
    child->GetTransform()->SetLocalPosition({.25, 0, 0});
    Check(child->SetLayer(3) && child->AddComponent<ICapsuleColliderComponent>(), "Attach capsule");
    auto* rear = scene->CreateGameObject("Rear leaf", parent);
    rear->GetTransform()->SetLocalPosition({-.5, 0, 0});
    auto* sphere = rear->AddComponent<ISphereColliderComponent>();
    Check(rear->SetLayer(3) && sphere && sphere->SetShape({.125f}), "Attach second leaf");
    const auto& sweep = Extension(body);
    Check(Rejected(sweep), "A query created a missing physics world");
    Check(runtime.AddScriptComponent(parent, registration.Info.TypeID, registration.Source, 0, error), error);
    Check(runtime.BeginExecution(error), error);
    Check(Probe::Unprepared, "Startup query ran before initial physics preparation");
    // The capsule reaches x=.75; the wall starts at x=2.75. The floor is tangent.
    Near(Query(sweep), .5, "Compound solid travel");
    Near(Query(sweep, {-4, 0, 0}), 1, "Self or tangent floor blocked reverse travel");
    Check(Rejected(sweep, {0, std::numeric_limits<double>::infinity(), 0}), "Nonfinite sweep accepted");
    bool rejected = false;
    std::thread worker([&] { rejected = Rejected(sweep); });
    worker.join();
    Check(rejected, "Non-owner thread entered the physics world");
    Check(runtime.BeginConstruction(error), error);
    Check(Rejected(sweep), "Construction allowed a query");
    Check(runtime.EndConstruction(error), error);
    runtime.AdvanceFrame(Dt, 0, Dt);
    Check(Probe::Samples.empty(), "Frame without a step moved a body");
    runtime.AdvanceFrame(2 * Dt, 2, Dt, 0.f);
    Check(Probe::Samples.size() == 2, "Fixed script did not run both sweeps");
    for (unsigned i = 0; i < 2; ++i) {
        const auto& sample = Probe::Samples[i];
        Near(sample.X, .5 * i, "Fixed-step position");
        Near(sample.Before, .5 - .125 * i, "Pre-move distance");
        Near(sample.Queued, sample.Before, "Sweep consumed a queued target");
    }
    Near(parent->GetTransform()->GetWorldMatrix().Translation().X - Origin, 1, "Kinematic movement");
    Near(parent->GetTransform()->GetPresentationWorldMatrix().Translation().X - Origin, .5, "Interpolation reference");
    Near(Query(sweep), .25, "Post-step physical pose");
    Check(runtime.SetProjectSettings(original, error) && runtime.SynchronizePhysics(error), error);
    Near(Query(sweep), .09375, "Restored layer matrix");
    Check(runtime.EndExecution(error), error);
    Check(Rejected(sweep), "EndExecution retained a queryable backend body");
    Check(runtime.DestroyScene(scene), "Destroy scene");
    std::cout << "PASS compound shape, masks, trigger, ground tangent and fixed-step sweeps at 100 km\n";
}

void CheckSynchronization(IGRuntime& runtime) {
    std::string error;
    Check(runtime.BeginExecution(error), error);
    auto* scene = runtime.CreateScene("Late world");
    Check(scene, "Create late scene");
    auto* object = Box(*scene, "Box", {0, 1, 0}, {1, 1, 1})->GetGameObject();
    auto* body = object->AddComponent<IRigidbodyComponent>();
    Check(body && body->SetGravityFactor(0), "Configure late body");
    Box(*scene, "Wall", {2, 1, 0}, {1, 2, 2});
    auto* empty = scene->CreateGameObject("No solid shape")->AddComponent<IRigidbodyComponent>();
    Check(empty, "Create empty body");
    const auto& sweep = Extension(body);
    Check(Rejected(sweep), "Late scene had a body before synchronization");
    // A host can explicitly prepare an authored body without running scripts
    // or advancing the frame that initializes newly attached components.
    Check(runtime.SynchronizePhysics(error), error);
    Near(Query(sweep), .25, "Explicit synchronization");
    runtime.Update(Dt);
    Near(Query(sweep), .25, "Zero-step update");
    Check(Rejected(Extension(empty)), "Body without a solid shape reported clear travel");
    Check(body->Teleport({Origin - 1, 1, 0}, {}), "Queue teleport");
    Near(Query(sweep), .25, "Query consumed a pending teleport");
    Check(runtime.SynchronizePhysics(error), error);
    Near(Query(sweep), .5, "Synchronized teleport");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), "Close late world");
    std::cout << "PASS late scene, explicit synchronization and queued teleport\n";
}

void CheckLifetime(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Body lifetime");
    auto* object = Box(*scene, "Moving box", {0, 1, 0}, {1, 1, 1})->GetGameObject();
    auto* body = object->AddComponent<IRigidbodyComponent>();
    Check(body && body->SetGravityFactor(0) && runtime.BeginExecution(error), error);
    const auto& sweep = Extension(body);
    Near(Query(sweep), 1, "Clear world");
    object->SetActive(false);
    Check(Rejected(sweep), "Inactive owner accepted");
    object->SetActive(true);
    scene->SetSimulationEnabled(false);
    Check(Rejected(sweep), "Non-simulated scene accepted");
    scene->SetSimulationEnabled(true);
    Check(body->SetEnabled(false) && Rejected(sweep) && body->SetEnabled(true), "Disabled body accepted");
    runtime.FixedUpdate(Dt);
    Near(Query(sweep), 1, "Reactivated body");
    const auto old = body->GetComponentInstanceID();
    bool pendingRejected = false;
    object->ForeachComponent([&](IComponent* component) {
        if (component == body)
            pendingRejected = object->RemoveComponentInstance(old) && Rejected(sweep);
    });
    Check(pendingRejected, "Pending removal still identified as a live body");
    body = object->AddComponent<IRigidbodyComponent>();
    Check(body && body->GetComponentInstanceID() != old && body->SetGravityFactor(0), "Recreate body");
    const auto& replacement = Extension(body);
    Check(Rejected(replacement), "New component reused an old backend body");
    runtime.FixedUpdate(Dt);
    Near(Query(replacement), 1, "New body after independent fixed step");
    Check(runtime.EndExecution(error) && runtime.BeginExecution(error), error);
    Near(Query(replacement), 1, "Restarted body");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), "Close lifetime scene");
    std::cout << "PASS unavailable, disabled, removed, replaced and restarted bodies\n";
}
}

int main(int argc, char** argv) {
    try {
        Check(argc == 2, "Expected Runtime SDK directory");
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime), "Load Runtime");
        CheckMotion(*runtime);
        CheckSynchronization(*runtime);
        CheckLifetime(*runtime);
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << "FAIL " << failure.what() << '\n';
        return 1;
    }
}
