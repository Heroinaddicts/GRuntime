#include "GRuntimeExport.h"
#include "RuntimePropertyObserver.h"
#include "RuntimeResourceApi.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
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
    const auto hit = [&](double x, IGameObject* expected, std::uint32_t mask = DefaultRaycastLayers) {
        PhysicsRaycastHit result;
        PhysicsQuerySettings query;
        query.CollisionMask = mask;
        const bool found = runtime.Raycast(scene, {{x, 5, 0}, {0, -1, 0}}, 10, result, query, error);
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
    Check(parent, "Cannot create parent");
    parent->SetActive(false);
    auto* shape = scene->CreateGameObject("Shape", parent);
    Check(shape && shape->AddComponent<IBoxColliderComponent>(), "Cannot create child collider");
    hit(0, nullptr);
    parent->SetActive(true);
    hit(0, shape);
    auto* box = shape->GetComponent<IBoxColliderComponent>();
    Check(box, "Missing box");
    auto settings = box->GetColliderSettings();
    settings.Enabled = false;
    Check(box->SetColliderSettings(settings), "Cannot disable box");
    hit(0, nullptr);
    settings.Enabled = true;
    Check(box->SetColliderSettings(settings), "Cannot enable box");
    hit(0, shape);
    Check(shape->SetLayer(3), "Cannot change shape layer");
    hit(0, nullptr, 1);
    hit(0, shape, 1u << 3);
    Check(shape->SetLayer(0), "Cannot restore shape layer");
    hit(0, shape, 1);
    auto* other = scene->CreateGameObject("Other parent");
    Check(other, "Cannot create other parent");
    other->GetTransform()->SetLocalPosition({2, 0, 0});
    other->SetActive(false);
    Check(parent->SetParent(other, false), "Cannot move physical subtree");
    hit(0, nullptr);
    hit(2, nullptr);
    other->SetActive(true);
    hit(2, shape);
    Check(parent->SetParent(scene, false), "Cannot restore physical subtree");
    hit(2, nullptr);
    hit(0, shape);
    Check(shape->RemoveComponent<IBoxColliderComponent>(), "Cannot remove last collider");
    hit(0, nullptr);
    parent->SetActive(false);
    Check(shape->AddComponent<ISphereColliderComponent>(), "Cannot add collider below inactive node");
    hit(0, nullptr);
    parent->SetActive(true);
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
    auto* group = scene->CreateGameObject("Compound");
    Check(group && group->AddComponent<IRigidbodyComponent>(), "Cannot create compound body");
    const auto addCapsule = [&](double x, PhysicsAxis axis) {
        auto* child = scene->CreateGameObject("Capsule", group);
        Check(child, "Cannot create capsule child");
        child->GetTransform()->SetLocalPosition({x, 0, 0});
        auto* capsule = child->AddComponent<ICapsuleColliderComponent>();
        Check(capsule && capsule->SetShape({.25f, 3.f, axis}), "Cannot configure capsule axis");
        return child;
    };
    auto* vertical = addCapsule(0, PhysicsAxis::Y);
    auto* horizontal = addCapsule(0, PhysicsAxis::X);
    auto* offset = addCapsule(4, PhysicsAxis::Y);
    auto* third = offset->GetComponent<ICapsuleColliderComponent>();
    auto shifted = third->GetColliderSettings();
    shifted.Center = {1, 0, 0};
    Check(third->SetColliderSettings(shifted), "Cannot offset capsule");
    hit(1, horizontal);
    hit(4, nullptr);
    hit(5, offset);
    Check(horizontal->SetLayer(3), "Cannot filter horizontal capsule");
    hit(0, vertical, 1);
    hit(1, nullptr, 1);
    offset->GetTransform()->SetLocalScale({0, 1, 1});
    Check(!runtime.SynchronizePhysics(error) && !error.empty(), "Degenerate compound child was accepted");
    offset->GetTransform()->SetLocalScale({2, 1, 1});
    hit(6, offset);
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

// Create children before the moving parent so ID order differs from the
// order required to convert backend world poses to local transforms.
void CheckPublicationOrder(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Pose publication");
    Check(scene, "Cannot create pose scene");
    const auto create = [&](double x) {
        auto* object = scene->CreateGameObject("Body");
        Check(object, "Cannot create independent body");
        object->GetTransform()->SetLocalPosition({x, 0, 0});
        auto* body = object->AddComponent<IRigidbodyComponent>();
        Check(body && body->SetGravityFactor(0) && body->SetLinearDamping(0), "Cannot configure body");
        return object;
    };
    auto* first = create(4);
    auto* second = create(9);
    auto* parent = create(12);
    Check(parent->GetComponent<IRigidbodyComponent>()->SetLinearVelocity({6, 0, 0}), "Cannot move parent");
    Check(runtime.BeginExecution(error), error);
    runtime.FixedUpdate(1.f / 60);
    Check(first->SetParent(parent, true) && second->SetParent(parent, true), "Cannot parent bodies");
    for (unsigned i = 0; i < 5; ++i) {
        runtime.FixedUpdate(1.f / 60);
        Check(std::abs(first->GetTransform()->GetWorldMatrix()(0, 3) - 4) < .001 &&
              std::abs(second->GetTransform()->GetWorldMatrix()(0, 3) - 9) < .001,
              "Child received its parent's motion during pose publication");
    }
    Check(parent->GetTransform()->GetLocalPosition().X > 12.5, "Parent did not move");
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

IGameObject* AttachDisplay(IGRuntime& runtime, IGameObject* parent) {
    auto* display = runtime.CreateGameObject("Display");
    Check(display && display->AddComponent<IMeshComponent>() && display->AddComponent<IMeshRendererComponent>(),
          "Cannot create display");
    auto* image = runtime.CreateGameObject("Image", display);
    Check(image && image->AddComponent<IImageComponent>(), "Cannot create image");
    Check(display->SetParent(parent, false), "Cannot attach display");
    return display;
}

// Time the fixed steps themselves. Tree edits, event delivery and frame tail
// work are deliberately outside these samples.
struct StepTimes final : IFixedStepListener {
    Clock::time_point Start;
    std::array<double, 6> Milliseconds{};
    std::size_t Count = 0;
    bool Success = true;
    void OnBeforeFixedStep(const FixedStepEvent&) override { Start = Clock::now(); }
    void OnAfterFixedStep(const FixedStepEvent& step) override {
        Success &= step.Success;
        if (Count < Milliseconds.size())
            Milliseconds[Count] = std::chrono::duration<double, std::milli>(Clock::now() - Start).count();
        ++Count;
    }
};

void CheckMixedTree(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Mixed hierarchy");
    Check(scene && runtime.BeginConstruction(error), error);
    std::vector<IGameObject*> bodies, displays;
    constexpr unsigned count = 500;
    for (unsigned i = 0; i < count; ++i) {
        auto* body = scene->CreateGameObject("Body");
        Check(body, "Cannot create body");
        body->GetTransform()->SetLocalPosition({double(i * 4), 0, 0});
        auto* rigid = body->AddComponent<IRigidbodyComponent>();
        Check(rigid && rigid->SetGravityFactor(0) && rigid->SetLinearDamping(0) &&
              rigid->SetLinearVelocity({0, 0, 1}) && body->AddComponent<ICapsuleColliderComponent>(),
              "Cannot configure moving body");
        bodies.push_back(body);
        displays.push_back(AttachDisplay(runtime, body));
        for (unsigned child = 2; child < 128; ++child)
            Check(scene->CreateGameObject("Child", body), "Cannot create passive child");
    }
    Check(runtime.EndConstruction(error) && runtime.BeginExecution(error), error);
    auto& steps = dynamic_cast<IFixedStepRuntime&>(runtime);
    StepTimes timer;
    Check(steps.RegisterFixedStepListener(&timer), "Cannot observe fixed steps");
    struct Unregister {
        IFixedStepRuntime& Steps;
        StepTimes& Timer;
        ~Unregister() { Steps.UnregisterFixedStepListener(&Timer); }
    } unregister{steps, timer};
    constexpr float dt = 1.f / 60;
    std::size_t completedSteps = 0;
    const auto frame = [&] {
        timer.Count = 0;
        runtime.AdvanceFrame(6 * dt, 6, dt);
        Check(timer.Success && timer.Count == 6 && runtime.EndFrame(error), "Invalid fixed step: " + error);
        completedSteps += timer.Count;
    };
    frame();
    const auto measure = [&](const char* label, auto edit) {
        Samples first{}, later{};
        for (std::size_t i = 0; i < first.size(); ++i) {
            edit(i);
            frame();
            first[i] = timer.Milliseconds[0];
            for (unsigned step = 1; step < 6; ++step) later[i] += timer.Milliseconds[step] / 5;
        }
        std::cout << "bodies=" << count << " initial_passive=" << count * 128 << " edit=" << label
                  << " first_ms=" << Median(first) << " following_ms=" << Median(later) << '\n';
    };
    measure("none", [](std::size_t) {});
    measure("attach_display", [&](std::size_t i) {
        for (unsigned j = 0; j < 56; ++j)
            AttachDisplay(runtime, bodies[i + j]);
    });
    measure("visual", [&](std::size_t i) {
        for (auto* display : displays) {
            display->SetActive(i % 2 != 0);
            Check(display->GetChild(0)->SetLayer(i % 2 ? 0 : 1), "Cannot change image layer");
        }
        Check(displays.back()->SetParent(bodies[i], false), "Cannot move display");
    });
    measure("collider_layer", [&](std::size_t i) {
        Check(bodies.front()->SetLayer(i % 2 ? 0 : 1), "Cannot change physical layer");
    });
    for (auto* body : bodies)
        Check(std::abs(body->GetTransform()->GetLocalPosition().Z - double(completedSteps) * dt) < .001,
              "Body motion changed");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

// One 10 m tile, 0.25 m cells. All instances share local geometry.
struct ContactTile final : IRuntimeResourceProvider {
    ResourceReference Id{"46813579aabbccddeeff001122334455", 1};
    std::uint64_t GetRevision() const override { return 1; }
    bool LoadMesh(const ResourceReference& id, MeshRenderData& out, std::string& error) override {
        if (id != Id) { error = "Unknown contact tile"; return false; }
        std::vector<float> vertices;
        std::vector<std::uint32_t> indices;
        for (unsigned z = 0; z <= 40; ++z)
            for (unsigned x = 0; x <= 40; ++x) {
                vertices.insert(vertices.end(), {x * .25f, 0, z * .25f});
                if (x < 40 && z < 40) {
                    const auto i = z * 41 + x;
                    indices.insert(indices.end(), {i, i+41, i+1, i+1, i+41, i+42});
                }
            }
        out = {};
        out.VertexCount = static_cast<std::uint32_t>(vertices.size() / 3);
        out.VertexStride = 3 * sizeof(float);
        out.IndexCount = static_cast<std::uint32_t>(indices.size());
        out.IndexOffset = vertices.size() * sizeof(float);
        const auto bytes = indices.size() * sizeof(std::uint32_t);
        out.Bytes.resize(out.IndexOffset + bytes);
        std::memcpy(out.Bytes.data(), vertices.data(), out.IndexOffset);
        std::memcpy(out.Bytes.data() + out.IndexOffset, indices.data(), bytes);
        return true;
    }
    bool LoadTexture(const ResourceReference&, TextureRenderData&, std::string&) override { return false; }
    bool LoadMaterial(const ResourceReference&, MaterialRenderData&, std::string&) override { return false; }
};

void CheckMovingContacts(IGRuntime& runtime) {
    constexpr unsigned count = 500;
    struct Observer final : IRuntimeDetailedPropertyObserver {
        unsigned Poses = 0;
        void OnRuntimeObjectPropertiesChanged(std::uint64_t, std::uint64_t, RuntimePropertyChange change) override {
            if (HasRuntimePropertyChange(change, RuntimePropertyChange::TransformPose)) ++Poses;
        }
    } observer;
    const auto saved = runtime.GetProjectSettings();
    auto settings = saved;
    settings.CollisionMatrix[3] &= ~(1u << 3);
    std::string error;
    Check(runtime.SetProjectSettings(settings, error) && runtime.BeginConstruction(error), error);
    auto* scene = runtime.CreateScene("Moving contacts");
    Check(scene, "Cannot create contact scene");
    auto* floor = scene->CreateGameObject("Floor");
    Check(floor, "Cannot create floor");
    floor->GetTransform()->SetLocalPosition({320, -0.5, 400});
    auto* ground = floor->AddComponent<IBoxColliderComponent>();
    Check(ground && ground->SetShape({{160, 1, 160}}), "Cannot create floor shape");
    std::vector<IRigidbodyComponent*> movers;
    for (unsigned i = 0; i < count; ++i) {
        auto* node = scene->CreateGameObject("Moving capsule");
        Check(node && node->SetLayer(3), "Cannot set motion layer");
        node->GetTransform()->SetLocalPosition({300. + 2 * (i % 20), 1, 370. + 2 * (i / 20)});
        auto* body = node->AddComponent<IRigidbodyComponent>();
        Check(body && body->SetConstraints(PhysicsConstraint::FreezeRotation) &&
              node->AddComponent<ICapsuleColliderComponent>(), "Cannot create upright capsule");
        movers.push_back(body);
        AttachDisplay(runtime, node);
        for (unsigned child = 2; child < 58; ++child)
            Check(scene->CreateGameObject("Descendant", node), "Cannot create descendant");
    }
    Check(runtime.EndConstruction(error) && runtime.BeginExecution(error), error);
    for (auto* body : movers)
        Check(runtime.RegisterObjectPropertyObserver(body->GetGameObject()->GetInstanceID(), &observer),
              "Cannot observe moving body");
    constexpr float dt = 1.f / 60;
    const auto step = [&] {
        for (auto* body : movers)
            Check(body->SetLinearVelocity({0, body->GetLinearVelocity().Y, 3}), "Cannot move capsule");
        return TimeMs([&] { runtime.FixedUpdate(dt); });
    };
    const auto measure = [&](const char* surface) {
        for (unsigned i = 0; i < 12; ++i) step();
        observer.Poses = 0;
        Samples samples{};
        for (auto& sample : samples)
            for (unsigned i = 0; i < 12; ++i) sample += step() / 12;
        Check(observer.Poses == count * samples.size() * 12, "Lost or duplicated transform notifications");
        std::cout << "moving_contacts=" << count << " surface=" << surface << " fixed_ms=" << Median(samples)
                  << " z=" << movers.front()->GetGameObject()->GetTransform()->GetLocalPosition().Z
                  << " poses=" << observer.Poses << '\n';
    };
    measure("box");
    // Both sides must observe Stay on an existing pair without another Enter.
    auto* first = movers.front()->GetGameObject();
    auto* capsule = first->GetComponent<ICapsuleColliderComponent>();
    unsigned groundCalls = 0, bodyCalls = 0, lateCalls = 0;
    std::uint64_t late = 0;
    bool wrong = false;
    const auto onGround = ground->RegisterCollisionStay([&](const CollisionEvent& hit) {
        ++groundCalls;
        if (groundCalls == 1)
            late = ground->RegisterCollisionStay([&](const CollisionEvent&) { ++lateCalls; });
        wrong |= hit.Self.ObjectID != floor->GetInstanceID() || hit.RelativeVelocity.Z >= 0;
    });
    const auto onBody = capsule->RegisterCollisionStay([&](const CollisionEvent& hit) {
        ++bodyCalls;
        wrong |= hit.Other.ObjectID != floor->GetInstanceID() || hit.RelativeVelocity.Z <= 0;
    });
    step();
    Check(!wrong && groundCalls == count && lateCalls == count - 1 && bodyCalls == 1,
          "Missing or invalid ongoing contacts");
    Check(ground->UnregisterCollisionStay(onGround) && ground->UnregisterCollisionStay(late) &&
          capsule->UnregisterCollisionStay(onBody),
          "Cannot unsubscribe ongoing contacts");
    step();
    Check(groundCalls == count && lateCalls == count - 1 && bodyCalls == 1,
          "Removed listener received another contact");
    ContactTile tile;
    Check(scene->DestroyGameObject(floor), "Cannot remove floor");
    runtime.SetResourceProvider(&tile);
    for (unsigned z = 0; z < 7; ++z)
        for (unsigned x = 0; x < 7; ++x) {
            auto* node = scene->CreateGameObject("Tile");
            Check(node, "Cannot create floor tile");
            node->GetTransform()->SetLocalPosition({291. + 10*x, 0, 361. + 10*z});
            auto* mesh = node->AddComponent<IMeshColliderComponent>();
            Check(mesh && mesh->SetShape({tile.Id, false}), "Cannot create tile collider");
        }
    measure("mesh");
    for (unsigned i = 0; i < count; ++i) {
        auto* object = movers[i]->GetGameObject();
        const auto position = object->GetTransform()->GetLocalPosition();
        Check(std::abs(position.Y - 1) < .1 && position.Z > 376. + 2 * (i / 20), "Invalid capsule motion");
        runtime.UnregisterObjectPropertyObserver(object->GetInstanceID(), &observer);
    }
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene) && runtime.SetProjectSettings(saved, error), error);
    runtime.SetResourceProvider(nullptr);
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
    Check(nodes[1]->AddComponent<IBoxColliderComponent>(), "Cannot add static reference collider");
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
    Samples create{}, destroy{}, replacement{}, visual{}, visualDestroy{}, step{}, topology{};
    for (std::size_t i = 0; i < step.size(); ++i) {
        auto* extra = scene->CreateGameObject("Extra", parent);
        Check(extra, "Cannot add Transform leaf");
        create[i] = TimeMs(sync);
        Check(scene->DestroyGameObject(extra), "Cannot remove Transform leaf");
        destroy[i] = TimeMs(sync);
        replace();
        replacement[i] = TimeMs(sync);
        auto* display = AttachDisplay(runtime, parent);
        auto* image = display->GetChild(0);
        display->SetActive(i % 2 != 0);
        Check(image->SetLayer(i % 2 ? 0 : 1), "Cannot change image layer");
        Check(display->SetParent(i % 2 ? parent : nodes[1], false), "Cannot move display");
        visual[i] = TimeMs(sync);
        Check(scene->DestroyGameObject(display), "Cannot destroy display");
        visualDestroy[i] = TimeMs(sync);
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
              << " visual_sync=" << Median(visual) << " visual_destroy=" << Median(visualDestroy)
              << " replace_frame=" << Median(step)
              << " add_collider_sync=" << Median(topology) << '\n';
    // Compare against a real topology change on the same tree and backend.
    // No absolute frame budget or assumption about processor speed.
    Check(4 * std::max({Median(create), Median(destroy), Median(replacement)}) < Median(topology),
          "Transform leaf edit costs as much as a physical topology change");
    Check(4 * std::max(Median(visual), Median(visualDestroy)) < Median(topology),
          "Display subtree edit costs as much as a physical topology change");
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
        CheckPublicationOrder(*runtime);
        CheckMovingContacts(*runtime);
        CheckMixedTree(*runtime);
        CheckLeafCost(*runtime);
        std::cout << "PASS " << backend << " physics leaf edits and topology changes\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
