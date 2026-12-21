#include "GRuntimeExport.h"
#include "RuntimePhysicsApi.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

namespace {
using namespace GRuntime;

void Check(bool ok, const std::string &message) {
    if (!ok)
        throw std::runtime_error(message);
}

void Near(double actual, double expected, const char *label) {
    Check(std::abs(actual - expected) < .0001, std::string(label) + " expected " +
          std::to_string(expected) + ", got " + std::to_string(actual));
}

void ExpectVelocity(const IRigidbodyComponent &body, Vector3 linear, Vector3 angular) {
    const auto v = body.GetLinearVelocity(), w = body.GetAngularVelocity();
    Near(v.X, linear.X, "Linear X");
    Near(v.Y, linear.Y, "Linear Y");
    Near(v.Z, linear.Z, "Linear Z");
    Near(w.X, angular.X, "Angular X");
    Near(w.Y, angular.Y, "Angular Y");
    Near(w.Z, angular.Z, "Angular Z");
}

void Run(IGRuntime &runtime) {
    auto *scene = runtime.CreateScene("Body rebuild");
    Check(scene, "Create velocity scene");
    auto *object = scene->CreateGameObject("Moving body");
    Check(object, "Create moving body");
    auto *sphere = object->AddComponent<ISphereColliderComponent>();
    auto *body = object->AddComponent<IRigidbodyComponent>();
    Check(sphere && body && body->SetGravityFactor(0) && body->SetLinearDamping(0) && body->SetAngularDamping(0),
          "Configure free body");
    std::string error;
    Check(runtime.BeginExecution(error), error);
    constexpr float dt = 1.f / 60.f;
    Check(body->SetLinearVelocity({3, 0, 0}) && body->SetAngularVelocity({0, 2, 0}), "Set initial motion");
    runtime.FixedUpdate(dt);
    ExpectVelocity(*body, {3, 0, 0}, {0, 2, 0});
    const auto start = object->GetTransform()->GetWorldMatrix().Translation();
    Check(body->SetAngularVelocity({0, 0, 1}) && sphere->SetShape({.75f}) &&
          body->SetLinearVelocity({4, 0, 0}) && body->SetLinearVelocity({0, 2, 0}), "Queue motion around resize");
    for (int i = 0; i < 6; ++i)
        runtime.FixedUpdate(dt);
    const auto travel = object->GetTransform()->GetWorldMatrix().Translation() - start;
    std::cout << "Six-step displacement " << travel.X << ", " << travel.Y << ", " << travel.Z << '\n';
    Near(travel.X, 0, "Horizontal drift");
    Near(travel.Y, .2, "Vertical travel");
    ExpectVelocity(*body, {0, 2, 0}, {0, 0, 1});

    Check(sphere->SetShape({.5f}) && runtime.SynchronizePhysics(error), "Resize without commands: " + error);
    ExpectVelocity(*body, {0, 2, 0}, {0, 0, 1});
    Check(sphere->SetShape({.6f}) && body->SetAngularVelocity({-2, 0, 0}), "Angular-only change");
    Check(runtime.SynchronizePhysics(error), error);
    ExpectVelocity(*body, {0, 2, 0}, {-2, 0, 0});
    Check(body->SetLinearVelocity({1, 0, 1}) && sphere->SetShape({.7f}), "Linear-only change");
    Check(runtime.SynchronizePhysics(error), error);
    ExpectVelocity(*body, {1, 0, 1}, {-2, 0, 0});

    // Raycast synchronizes the teleport without publishing its cleared
    // velocities. The untouched channel must come from the backend.
    auto clearBackend = [&] {
        PhysicsRaycastHit hit;
        Check(body->Teleport({}, {}, true), "Teleport to rest");
        Check(runtime.Raycast(scene, {{0, 5, 0}, {0, -1, 0}}, 10, hit, {}, error), "Raycast sync: " + error);
    };
    clearBackend();
    Check(sphere->SetShape({.8f}) && body->SetLinearVelocity({1, 0, 1}), "Explicit write of cached speed");
    Check(runtime.SynchronizePhysics(error), error);
    ExpectVelocity(*body, {1, 0, 1}, {});
    clearBackend();
    Check(body->SetAngularVelocity({0, 4, 0}) && sphere->SetShape({.65f}), "Fresh angular speed");
    Check(runtime.SynchronizePhysics(error), error);
    ExpectVelocity(*body, {}, {0, 4, 0});
    clearBackend();
    Check(sphere->SetShape({.7f}) && runtime.SynchronizePhysics(error), "Inherit backend motion");
    ExpectVelocity(*body, {}, {});

    // SetVelocity also writes both channels when the shape stays unchanged.
    Check(body->SetLinearVelocity({2, 0, 0}) && runtime.SynchronizePhysics(error), "Restore linear speed");
    clearBackend();
    Check(body->SetAngularVelocity({0, 4, 0}) && runtime.SynchronizePhysics(error), "Update angular speed");
    ExpectVelocity(*body, {}, {0, 4, 0});

    // Finite authoring data can overflow once the backend radius is scaled.
    object->GetTransform()->SetLocalScale({2, 2, 2});
    Check(sphere->SetShape({std::numeric_limits<float>::max()}) && body->SetLinearVelocity({0, 0, 3}),
          "Prepare failed rebuild");
    Check(!runtime.SynchronizePhysics(error) && !error.empty(), "Expected invalid backend radius");
    Check(sphere->SetShape({.4f}) && runtime.SynchronizePhysics(error), "Retry valid radius: " + error);
    ExpectVelocity(*body, {0, 0, 3}, {0, 4, 0});

    const auto old = body->GetComponentInstanceID();
    Check(object->RemoveComponentInstance(old), "Remove previous rigidbody");
    auto *next = object->AddComponent<IRigidbodyComponent>();
    Check(next && next->GetComponentInstanceID() != old && next->SetGravityFactor(0), "Replace rigidbody");
    runtime.FixedUpdate(dt);
    ExpectVelocity(*next, {}, {});
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), "Release velocity scene");
}
} // namespace

int main(int argc, char **argv) {
    try {
        Check(argc == 2, "Expected Runtime SDK directory");
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime), "Load Runtime SDK");
        Run(*runtime);
        std::cout << "PASS velocity commands, inheritance, retry and component identity\n";
        return 0;
    } catch (const std::exception &failure) {
        std::cerr << "FAIL " << failure.what() << '\n';
        return 1;
    }
}
