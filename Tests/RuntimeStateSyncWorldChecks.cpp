#include "GRuntimeExport.h"
#include "RuntimeStateSync.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
using namespace GRuntime;
using Clock = StateSync::FixedStepClock<60>;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

double ExpectedX(unsigned entity, double tick) {
    return (entity ? -1.0 : 1.0) * (100000.0 + tick * 0.0005);
}

struct World {
    std::unique_ptr<IGRuntime> Runtime;
    std::uint64_t IDs[2]{};

    World(const char* sdk, unsigned replica) : Runtime(Export(sdk)) {
        Check(Runtime != nullptr, "Cannot load Runtime");
        auto* scene = Runtime->CreateScene("Simulation");
        Check(scene != nullptr, "Cannot create scene");
        scene->SetSimulationEnabled(true);
        // Deliberately give each world different local IDs for the same actors.
        for (unsigned i = 0; i < replica; ++i)
            Check(scene->CreateGameObject("Unrelated") != nullptr, "Cannot offset identities");
        for (unsigned entity = 0; entity < 2; ++entity) {
            auto* actor = scene->CreateGameObject("Actor");
            Check(actor != nullptr, "Cannot create actor");
            IDs[entity] = actor->GetInstanceID();
            actor->GetTransform()->SetLocalPosition({ExpectedX(entity, 0), 2, 0});
            if (replica) continue;
            auto* body = actor->AddComponent<IRigidbodyComponent>();
            Check(body && body->SetMotionType(PhysicsMotionType::Kinematic) && body->SetInterpolate(true),
                  "Cannot configure authority body");
        }
        std::string error;
        if (!Runtime->BeginExecution(error)) throw std::runtime_error(error);
    }
    IGameObject* Actor(unsigned entity) const {
        auto* actor = Runtime->QueryGameObject(IDs[entity]);
        Check(actor && actor->GetScene(), "Missing actor");
        return actor;
    }
    void Frame() {
        constexpr float dt = static_cast<float>(Clock::StepSeconds);
        Runtime->AdvanceFrame(dt, 1, dt, 0.f);
        Runtime->CompleteInputFrame();
        std::string error;
        if (!Runtime->EndFrame(error)) throw std::runtime_error(error);
    }
    ~World() {
        std::string error;
        Runtime->EndExecution(error);
    }
};

void Exercise(const char* sdk) {
    World server(sdk, 0);
    World clients[]{{sdk, 1}, {sdk, 2}};
    StateSync::PoseBuffer<> histories[2][2];
    Clock clock;
    double largestError = 0;
    for (unsigned step = 1; step <= 120; ++step) {
        for (unsigned entity = 0; entity < 2; ++entity) {
            auto* body = server.Actor(entity)->GetComponent<IRigidbodyComponent>();
            Check(body && body->MoveKinematic({ExpectedX(entity, step), 2, 0}, {}), "Kinematic move failed");
        }
        server.Frame();
        const auto tick = clock.Step();
        const double sampleTick = static_cast<double>(tick) - 6.5;
        for (unsigned peer = 0; peer < 2; ++peer) {
            auto& client = clients[peer];
            for (unsigned entity = 0; entity < 2; ++entity) {
                auto& history = histories[peer][entity];
                // Send every third simulation step. Peer two misses every fourth snapshot.
                if (tick % 3 == 0 && (!peer || tick % 12 != 0)) {
                    const auto* source = server.Actor(entity)->GetTransform();
                    Check(history.Push(tick, source->GetWorldMatrix().Translation(), source->GetLocalRotation()),
                          "Simulated pose rejected");
                }
                if (tick < 10) continue;
                StateSync::Pose pose;
                Check(history.Sample(sampleTick, pose), "No buffered pose");
                // All actors are direct children of identity scene roots.
                auto* transform = client.Actor(entity)->GetTransform();
                transform->SetLocalPosition(pose.Position - WorldPoint{});
                Check(transform->SetLocalRotation(pose.Rotation), "Invalid sampled rotation");
            }
            client.Frame();
            if (tick < 10) continue;
            for (unsigned entity = 0; entity < 2; ++entity) {
                const auto actual = client.Actor(entity)->GetTransform()->GetWorldMatrix().Translation();
                const WorldPoint expected{ExpectedX(entity, sampleTick), 2, 0};
                const auto error = (actual - expected).Length();
                Check(std::isfinite(error), "Invalid replica position");
                largestError = std::max(largestError, error);
            }
        }
    }
    std::cout << "120 ticks, two replicas at +/-100 km, maximum error " << largestError << " m\n";
    Check(largestError < 1e-6, "Replica position drifted by a micrometre or more");
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        Exercise(argv[1]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
