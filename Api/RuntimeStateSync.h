#pragma once

#include "Math/Quaternion.h"
#include "Math/WorldMath.h"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

// Owner-thread value types. Keep one history per entity incarnation and one
// sequence filter per input stream. The game owns identity, validation and I/O.
namespace GRuntime::StateSync {

// Ordering modulo 2^32. Exactly half the range is ambiguous. Validate the peer
// and payload before Accept, since a successful call advances the watermark.
class Sequence32 {
public:
    bool Accept(std::uint32_t sequence) noexcept {
        const std::uint32_t distance = sequence - _Last;
        if (_Started && (distance == 0 || distance >= 0x80000000u)) return false;
        _Last = sequence;
        _Started = true;
        return true;
    }
    void Clear() noexcept { _Started = false; }
private:
    std::uint32_t _Last = 0;
    bool _Started = false;
};

struct Pose {
    WorldPoint Position; // World metres, double precision.
    Quaternion Rotation; // World orientation, XYZW.
};

// Strictly increasing, non-wrapping server ticks. No extrapolation. Clear the
// history when changing worlds or restarting a stream. No dynamic allocation.
template<std::size_t Capacity = 32>
class PoseBuffer {
    static_assert(Capacity >= 2);
public:
    std::size_t Size() const noexcept { return _Size; }
    std::uint64_t LatestTick() const noexcept { return _Size ? At(_Size - 1).Tick : 0; }
    void Clear() noexcept { _First = _Size = 0; }

    // Invalid input preserves all history, including the latest accepted tick.
    bool Push(std::uint64_t tick, WorldPoint position, Quaternion rotation) noexcept {
        Quaternion unit;
        if ((_Size && tick <= LatestTick()) || !RuntimeMath::IsFinite(position) ||
            !rotation.TryNormalize(unit)) return false;
        _Frames[(_First + _Size) % Capacity] = {tick, {position, unit}};
        if (_Size == Capacity) _First = (_First + 1) % Capacity;
        else ++_Size;
        return true;
    }

    // Fractional server tick. Clamp before/after history to its nearest pose.
    // Failure leaves result untouched. Use SampleAt for ticks beyond 2^53.
    bool Sample(double targetTick, Pose& result) const noexcept {
        if (!std::isfinite(targetTick)) return false;
        if (targetTick <= 0) return SampleAt(0, 0, result);
        if (targetTick >= 0x1p64) return SampleAt(UINT64_MAX, 0, result);
        const auto tick = static_cast<std::uint64_t>(targetTick);
        return SampleAt(tick, targetTick - static_cast<double>(tick), result);
    }

    // Split time into a whole tick and a fraction in [0,1). Subtract integer
    // ticks before conversion so adjacent ticks stay distinct in long sessions.
    bool SampleAt(std::uint64_t tick, double fraction, Pose& result) const noexcept {
        if (!_Size || !(fraction >= 0 && fraction < 1)) return false;
        if (tick >= LatestTick()) {
            result = At(_Size - 1).Value;
            return true;
        }
        if (tick < At(0).Tick) {
            result = At(0).Value;
            return true;
        }
        for (auto i = _Size - 1; i > 0; --i) {
            const auto& a = At(i - 1);
            if (tick < a.Tick) continue;
            const auto& b = At(i);
            const double t = (static_cast<double>(tick - a.Tick) + fraction) /
                             static_cast<double>(b.Tick - a.Tick);
            const auto& p = a.Value.Position;
            const auto& q = b.Value.Position;
            result = {{std::lerp(p.X, q.X, t), std::lerp(p.Y, q.Y, t), std::lerp(p.Z, q.Z, t)},
                      Interpolate(a.Value.Rotation, b.Value.Rotation, t)};
            return true;
        }
        return false;
    }

private:
    struct Frame { std::uint64_t Tick; Pose Value; };
    std::array<Frame, Capacity> _Frames{};
    std::size_t _First = 0, _Size = 0;
    const Frame& At(std::size_t i) const noexcept { return _Frames[(_First + i) % Capacity]; }

    static Quaternion Interpolate(Quaternion a, Quaternion b, double t) noexcept {
        if (t == 0) return a;
        double dot = double(a.X)*b.X + double(a.Y)*b.Y + double(a.Z)*b.Z + double(a.W)*b.W;
        // q and -q represent the same rotation. Take the shorter arc.
        if (dot < 0) {
            dot = -dot;
            b = {-b.X, -b.Y, -b.Z, -b.W};
        }
        double l = 1 - t, r = t;
        if (dot < 0.9995) {
            const double angle = std::acos(dot);
            const double denominator = std::sin(angle);
            l = std::sin(l * angle) / denominator;
            r = std::sin(r * angle) / denominator;
        }
        Quaternion q{float(l*a.X + r*b.X), float(l*a.Y + r*b.Y),
                     float(l*a.Z + r*b.Z), float(l*a.W + r*b.W)};
        q.TryNormalize(q);
        return q;
    }
};

// Count completed simulation steps. On a fixed-rate host call Step exactly
// once per simulation tick. Never use wall time to step that world a second time.
template<std::uint32_t Hertz = 60>
class FixedStepClock {
    static_assert(Hertz > 0);
public:
    static constexpr double StepSeconds = 1.0 / Hertz;
    std::uint64_t Tick() const noexcept { return _Tick; }
    std::uint64_t Step() noexcept { return _Tick == UINT64_MAX ? _Tick : ++_Tick; }
    void Clear() noexcept { _Tick = 0; _Fraction = 0; }

    // Variable-rate hosts only. Return how many fixed steps to run, then call
    // Step after each completed step. Drop whole steps above the catch-up limit,
    // retaining substep time. Invalid input does not mutate the accumulator.
    std::uint32_t Accumulate(double seconds, std::uint32_t maxSteps) noexcept {
        double elapsed = _Fraction + seconds * Hertz;
        if (!maxSteps || seconds < 0 || !std::isfinite(elapsed)) return 0;
        // Sums such as 12 frames at 144 Hz can land a few ulps below 5 ticks.
        // Snap only at a positive step boundary, preserving tiny time deltas.
        const double boundary = std::round(elapsed);
        if (boundary > 0 && std::abs(elapsed - boundary) <= 32 * std::numeric_limits<double>::epsilon())
            elapsed = boundary;
        double whole;
        _Fraction = std::modf(elapsed, &whole);
        return whole >= maxSteps ? maxSteps : static_cast<std::uint32_t>(whole);
    }
    double Fraction() const noexcept { return _Fraction; }
private:
    std::uint64_t _Tick = 0;
    double _Fraction = 0;
};

}
