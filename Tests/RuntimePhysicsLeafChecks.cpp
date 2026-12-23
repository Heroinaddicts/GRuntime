#include "GRuntimeExport.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace GRuntime;
void Check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void CheckTopology(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Physics topology");
    Check(scene && runtime.BeginExecution(error), error);
    const auto hit = [&](double x, IGameObject* expected) {
        PhysicsRaycastHit result;
        const bool found = runtime.Raycast(scene, {{x, 5, 0}, {0, -1, 0}}, 10, result, {}, error);
        Check(error.empty(), error);
        Check(expected ? found && result.Collider.ObjectID == expected->GetInstanceID() : !found,
              "Unexpected collider at x=" + std::to_string(x));
    };
    auto* leaf = scene->CreateGameObject("Initially empty");
    Check(leaf && runtime.SynchronizePhysics(error), error);
    hit(0, nullptr);
    Check(leaf->AddComponent<IBoxColliderComponent>(), "Cannot add a collider to an existing leaf");
    hit(0, leaf);
    Check(scene->DestroyGameObject(leaf), "Cannot destroy collider leaf");
    hit(0, nullptr);

    auto* parent = scene->CreateGameObject("Transform parent");
    auto* shape = scene->CreateGameObject("Shape", parent);
    Check(parent && shape && shape->AddComponent<IBoxColliderComponent>(), "Cannot create child collider");
    hit(0, shape);
    Check(parent->SetParent(nullptr, false), "Cannot detach subtree");
    hit(0, nullptr);
    parent->GetTransform()->SetLocalPosition({3, 0, 0});
    Check(parent->SetParent(scene, false), "Cannot reattach subtree");
    hit(3, shape);
    shape->GetTransform()->SetLocalScale({0, 1, 1});
    Check(!runtime.SynchronizePhysics(error) && !error.empty(), "Invalid shape was accepted");
    auto* unrelated = scene->CreateGameObject("Unrelated");
    Check(unrelated && scene->DestroyGameObject(unrelated), "Cannot replace unrelated leaf");
    Check(!runtime.SynchronizePhysics(error), "Leaf removal concealed a failed synchronization");
    shape->GetTransform()->SetLocalScale({1, 1, 1});
    hit(3, shape);
    auto* body = parent->AddComponent<IRigidbodyComponent>();
    Check(body && body->SetGravityFactor(0) && body->SetLinearVelocity({6, 0, 0}), "Cannot add Rigidbody");
    runtime.FixedUpdate(1.f / 60);
    Check(parent->GetTransform()->GetLocalPosition().X > 3.05, "New Rigidbody did not move");
    Check(parent->RemoveComponent<IRigidbodyComponent>(), "Cannot remove Rigidbody");
    parent->GetTransform()->SetLocalPosition({6, 0, 0});
    hit(3, nullptr);
    hit(6, shape);
    Check(scene->DestroyGameObject(parent), "Cannot destroy physical subtree");
    hit(6, nullptr);
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

using Clock = std::chrono::steady_clock;
using Samples = std::array<double, 5>;
double Median(Samples values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}
double TimeMs(auto&& run) {
    const auto start = Clock::now();
    run();
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void CheckLeafCost(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Transform tree");
    Check(scene && runtime.BeginExecution(error) && runtime.BeginConstruction(error), error);
    constexpr std::size_t count = 100000;
    std::vector<IGameObject*> nodes;
    nodes.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto* node = scene->CreateGameObject("Node", i ? nodes[(i - 1) / 64] : scene);
        Check(node, "Cannot create Transform tree");
        nodes.push_back(node);
    }
    Check(runtime.EndConstruction(error), error);
    const auto sync = [&] { Check(runtime.SynchronizePhysics(error), error); };
    const auto frame = [&] {
        constexpr float dt = 1.f / 60;
        runtime.AdvanceFrame(dt, 1, dt);
        runtime.CompleteInputFrame();
        Check(runtime.EndFrame(error), error);
    };
    auto* parent = nodes.back()->Parent();
    const auto replace = [&] {
        Check(scene->DestroyGameObject(nodes.back()), "Cannot destroy Transform leaf");
        nodes.back() = scene->CreateGameObject("Replacement", parent);
        Check(nodes.back(), "Cannot replace Transform leaf");
        nodes.back()->GetTransform()->SetLocalPosition({1, 2, 3});
    };
    frame();
    Samples create{}, destroy{}, replacement{}, step{}, topology{};
    for (std::size_t i = 0; i < step.size(); ++i) {
        auto* extra = scene->CreateGameObject("Extra", parent);
        Check(extra, "Cannot add Transform leaf");
        create[i] = TimeMs(sync);
        Check(scene->DestroyGameObject(extra), "Cannot remove Transform leaf");
        destroy[i] = TimeMs(sync);
        replace();
        replacement[i] = TimeMs(sync);
        replace();
        step[i] = TimeMs(frame);
        auto* collider = scene->CreateGameObject("Physical", parent);
        Check(collider && collider->AddComponent<IBoxColliderComponent>(), "Cannot add control collider");
        topology[i] = TimeMs(sync);
        Check(scene->DestroyGameObject(collider), "Cannot destroy control collider");
        frame();
    }
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
    std::cout << "nodes=" << count << " median_ms create_sync=" << Median(create)
              << " destroy_sync=" << Median(destroy) << " replace_sync=" << Median(replacement)
              << " replace_frame=" << Median(step) << " add_collider_sync=" << Median(topology) << '\n';
    // Compare against a real topology change on the same tree and backend.
    // No absolute frame budget or assumption about processor speed.
    Check(4 * std::max({Median(create), Median(destroy), Median(replacement)}) < Median(topology),
          "Transform leaf edit costs as much as a physical topology change");
}
}

int main(int argc, char** argv) {
    try {
        Check(argc == 3, "Pass Runtime directory and physics backend");
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime), "Cannot load Runtime");
        const std::string_view backend = argv[2];
        Check(backend == "Jolt" || backend == "PhysX", "Unexpected backend");
        auto settings = runtime->GetProjectSettings();
        settings.PhysicsBackend = backend == "Jolt" ? PhysicsBackend::Jolt : PhysicsBackend::PhysX;
        std::string error;
        Check(runtime->SetProjectSettings(settings, error), error);
        CheckTopology(*runtime);
        CheckLeafCost(*runtime);
        std::cout << "PASS " << backend << " physics leaf edits and topology changes\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
