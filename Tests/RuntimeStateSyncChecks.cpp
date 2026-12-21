#include "RuntimeStateSync.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace GRuntime;
using namespace GRuntime::StateSync;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void Sequences() {
    Sequence32 input;
    Check(input.Accept(0xfffffffeu) && input.Accept(0u), "sequence wrap");
    Check(!input.Accept(0xffffffffu) && !input.Accept(0) && !input.Accept(0x80000000u), "stale or ambiguous");
    Check(input.Accept(1) && input.Accept(3) && !input.Accept(2), "loss and reordering");
    input.Clear();
    Check(input.Accept(0), "new session starts at zero");
}

void Snapshots() {
    PoseBuffer<3> poses;
    Pose value{{2, 4, 8}, {}};
    Check(!poses.Sample(0, value) && value.Position.X == 2, "empty sample");
    Check(poses.Push(0, {100000, 0, -100000}, {}), "initial pose");
    Check(poses.Push(4, {100000.001, 4, -99999.999}, {0, 2, 0, 0}), "newer pose");
    Check(!poses.Push(4, {}, {}) && !poses.Push(3, {}, {}), "duplicate and stale ticks");
    const double nan = std::numeric_limits<double>::quiet_NaN();
    Check(!poses.Push(5, {nan, 0, 0}, {}) && !poses.Push(5, {}, {0, 0, 0, 0}) &&
          !poses.Push(5, {}, {0, 0, 0, INFINITY}) && poses.LatestTick() == 4 && poses.Size() == 2,
          "invalid pose changed history");
    Check(poses.Sample(2, value) && std::abs(value.Position.X - 100000.0005) < 1e-10 &&
          std::abs(value.Position.Z + 99999.9995) < 1e-10 && value.Position.Y == 2, "double position");
    Check(poses.Sample(0.5, value) && std::abs(value.Rotation.Y - std::sin(std::acos(-1.)/16)) < 1e-6,
          "fractional tick angular speed");
    Check(!poses.Sample(nan, value) && !poses.Sample(INFINITY, value) && value.Position.Y == 0.5,
          "invalid sample mutated output");
    Check(poses.Sample(-10, value) && value.Position.Y == 0 && poses.Sample(100, value) &&
          value.Position.Y == 4 && value.Rotation.Y == 1, "startup and dropped packets clamp");
    Check(poses.Push(5, {0, 5, 0}, {0, -1, 0, 0}) && poses.Sample(4.5, value) &&
          std::abs(value.Rotation.Y) == 1, "antipodal quaternion");
    Check(poses.Push(9, {0, 9, 0}, {}) && poses.Size() == 3 && poses.Sample(0, value) &&
          value.Position.Y == 4 && poses.Sample(7.5, value) && value.Position.Y == 7.5, "ring eviction");
    poses.Clear();
    Check(!poses.Sample(4, value) && poses.Size() == 0 && poses.Push(0, {}, {}), "new entity");
}

void PrecisionLimits() {
    PoseBuffer<2> poses;
    Pose value;
    const auto last = std::numeric_limits<std::uint64_t>::max();
    const auto limit = std::numeric_limits<double>::max();
    Check(poses.Push(last - 1, {-limit, 1, 4}, {}) && poses.Push(last, {limit, 3, 4}, {}) &&
          !poses.Push(0, {}, {}), "non-wrapping ticks");
    Check(poses.SampleAt(last - 1, 0.5, value) && value.Position == WorldPoint{0, 2, 4},
          "large tick or extreme coordinate lost precision");
    Check(!poses.SampleAt(last, -0.1, value) && !poses.SampleAt(last, 1, value) &&
          !poses.SampleAt(last, NAN, value) && value.Position.Y == 2, "invalid substep");
    Check(poses.Sample(limit, value) && value.Position.Y == 3, "past last representable tick");
    poses.Clear();
    constexpr float y = 0.9961947f, w = 0.0871557f;
    Check(poses.Push(2, {}, {0, y, 0, w}) && poses.Push(4, {}, {0, -y, 0, w}) &&
          poses.Sample(3, value) && std::abs(value.Rotation.Y) > 0.999999f &&
          std::abs(value.Rotation.W) < 1e-6f, "170 to -170 took the long way");
}

void Clocks() {
    FixedStepClock<60> server;
    Check(server.Tick() == 0 && server.Step() == 1 && server.Step() == 2, "server step count");
    server.Clear();
    Check(server.Tick() == 0 && server.Accumulate(server.StepSeconds / 2, 3) == 0 &&
          server.Fraction() == 0.5, "substep remainder");
    Check(!server.Accumulate(-1, 3) && !server.Accumulate(NAN, 3) && !server.Accumulate(1, 0) &&
          !server.Accumulate(INFINITY, 3) && server.Fraction() == 0.5, "invalid frame changed clock");
    Check(server.Accumulate(1, 3) == 3 && server.Fraction() == 0.5 && server.Tick() == 0,
          "unbounded catch-up or premature simulation");
    Check(server.Accumulate(server.StepSeconds / 2, 3) == 1 && server.Fraction() == 0, "discarded debt");
    for (int frames : {25, 50, 90, 120, 144, 165, 360}) {
        server.Clear();
        for (int i = 0; i < frames; ++i) {
            const auto count = server.Accumulate(1.0/frames, 3);
            for (unsigned j = 0; j < count; ++j) server.Step();
        }
        Check(server.Tick() == 60 && server.Fraction() == 0, "variable-rate client drift");
    }
}

void IndependentStreams() {
    FixedStepClock<60> server;
    PoseBuffer<> first, second;
    Pose a, b;
    for (int i = 0; i < 600; ++i) {
        const auto tick = server.Step();
        if (tick % 3 == 0) {
            const auto metres = static_cast<double>(tick) * server.StepSeconds;
            Check(first.Push(tick, {metres, 0, 0}, {}), "newer tick rejected");
            if (tick % 12 != 0) Check(second.Push(tick, {-metres, 0, 0}, {}), "peer tick rejected");
            Check(!first.Push(tick - 1, {}, {}), "delayed packet overwrote newer pose");
        }
        if (tick < 10) continue;
        const double renderTick = static_cast<double>(tick) - 6.5;
        Check(first.Sample(renderTick, a) && second.Sample(renderTick, b) &&
              std::abs(a.Position.X - renderTick * server.StepSeconds) < 1e-12 &&
              std::abs(b.Position.X + a.Position.X) < 1e-12, "dropped snapshot or cross-entity leakage");
    }
    first.Clear();
    Check(!first.Size() && second.LatestTick() == 597, "clearing one peer cleared another");
}
}

int main() {
    try {
        Sequences();
        Snapshots();
        PrecisionLimits();
        Clocks();
        IndependentStreams();
        std::cout << "PASS sequence wrap, pose precision and shortest arc, fixed clock, 600 ticks with loss\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
