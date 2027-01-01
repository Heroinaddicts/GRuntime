#pragma once
#include "Math/Vector3.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace GRuntime {
// Stable within a mesh asset. Vertex numbers refer to the final render vertices,
// after the importer split attribute seams. Zero is never a channel identity.
using MorphChannelID = std::uint64_t;
enum class MorphEvaluationMode : std::uint8_t { Clamped, LinearExtrapolation };
struct MorphDelta {
    std::uint32_t Vertex = 0;
    Vector3 Position, Normal, Tangent;
};
struct MorphTarget {
    float Weight = 0;
    std::vector<MorphDelta> Deltas; // strictly increasing Vertex
};
struct MorphChannel {
    MorphChannelID ID = 0;
    std::string Name;
    float MinWeight = 0, MaxWeight = 1, DefaultWeight = 0;
    std::vector<MorphTarget> Targets; // strictly increasing Weight, excluding the implicit rest shape at 0
    MorphEvaluationMode Mode = MorphEvaluationMode::Clamped;
};
struct MorphWeight {
    MorphChannelID ID = 0;
    float Value = 0;
    bool operator==(const MorphWeight&) const = default;
};

// Coefficients multiply absolute deltas from the rest mesh, never last frame's
// deformed position. An implicit zero endpoint has coefficient zero.
struct MorphSegment {
    std::uint32_t First = 0, Second = 0;
    float FirstFactor = 0, SecondFactor = 0;
};
inline MorphSegment ResolveMorphSegment(const MorphChannel& channel, float weight) {
    const auto& targets = channel.Targets;
    if (targets.empty() || !std::isfinite(weight) || !(channel.MinWeight < channel.MaxWeight)) return {};
    weight = std::clamp(weight, channel.MinWeight, channel.MaxWeight);
    if (weight == 0) return {};
    const auto it = std::lower_bound(targets.begin(), targets.end(), weight,
        [](const MorphTarget& target, float w) { return target.Weight < w; });
    auto second = static_cast<std::uint32_t>(it - targets.begin());
    if (it != targets.end() && it->Weight == weight) return {second, 0, 1, 0};
    // Extend the outer segment of the polyline, including its implicit knot
    // (0, rest). A one-sided curve uses its nearest-to-zero target in reverse.
    const bool extend = channel.Mode == MorphEvaluationMode::LinearExtrapolation;
    const auto fromRest = [&](std::uint32_t index) {
        const float t = weight / targets[index].Weight;
        return std::isfinite(t) ? MorphSegment{index, 0, t, 0} : MorphSegment{};
    };
    if (weight > 0 && (second == 0 || targets[second-1].Weight < 0)) {
        if (it != targets.end()) return fromRest(second);
        return extend ? fromRest(second-1) : MorphSegment{};
    }
    if (weight < 0 && (it == targets.end() || it->Weight > 0)) {
        if (second != 0) return fromRest(second-1);
        return extend ? fromRest(0) : MorphSegment{};
    }
    if (second == 0) {
        if (!extend) return {};
        if (targets.size() == 1 || targets[1].Weight > 0) return fromRest(0);
        second = 1;
    } else if (it == targets.end()) {
        if (!extend) return {};
        if (second == 1 || targets[second-2].Weight < 0) return fromRest(second-1);
        --second;
    } else {
        // Preserve the established rounding of interpolation inside a segment.
        const float a = targets[second-1].Weight;
        const float t = (weight - a) / (it->Weight - a);
        return {second-1, second, 1.0f - t, t};
    }
    const double a = targets[second-1].Weight, b = targets[second].Weight;
    const double t = (double(weight) - a) / (b - a);
    if (!(std::abs(t) <= (std::numeric_limits<float>::max)())) return {};
    return {second-1, second, static_cast<float>(1.0 - t), static_cast<float>(t)};
}

// Validate once on ingestion, never in the per-vertex path. Topology and
// sparse vertex ordering are checked by the mesh reader.
inline bool IsValidMorphEvaluation(const MorphChannel& channel) {
    const auto& targets = channel.Targets;
    if (targets.empty() || targets.size() > UINT32_MAX ||
        !std::isfinite(channel.MinWeight) || !std::isfinite(channel.MaxWeight) ||
        !std::isfinite(channel.DefaultWeight) || channel.MinWeight > 0 || channel.MaxWeight < 0 ||
        channel.MinWeight >= channel.MaxWeight || channel.DefaultWeight < channel.MinWeight ||
        channel.DefaultWeight > channel.MaxWeight) return false;
    float previous = -(std::numeric_limits<float>::infinity)();
    for (const auto& target : targets) {
        if (!std::isfinite(target.Weight) || target.Weight == 0 || target.Weight <= previous) return false;
        previous = target.Weight;
    }
    if (channel.Mode == MorphEvaluationMode::Clamped)
        return channel.MinWeight >= std::min(0.f, targets.front().Weight) &&
               channel.MaxWeight <= std::max(0.f, targets.back().Weight);
    if (channel.Mode != MorphEvaluationMode::LinearExtrapolation) return false;
    // Outside the authored range individual coefficients can exceed one.
    // Bound the products as well as their sum, even where they cancel.
    const auto safeEndpoint = [&](float w) {
        const auto s = ResolveMorphSegment(channel, w);
        if (s.FirstFactor == 0 && s.SecondFactor == 0) return false;
        const auto magnitude = [&](std::uint32_t index, float factor) {
            float peak = 0;
            if (factor != 0) for (const auto& delta : targets[index].Deltas) {
                for (const auto& v : {delta.Position, delta.Normal, delta.Tangent})
                    peak = std::max({peak, std::abs(v.X), std::abs(v.Y), std::abs(v.Z)});
            }
            return double(peak) * std::abs(factor);
        };
        return magnitude(s.First,s.FirstFactor) + magnitude(s.Second,s.SecondFactor) <= (std::numeric_limits<float>::max)();
    };
    return (channel.MinWeight >= std::min(0.f, targets.front().Weight) || safeEndpoint(channel.MinWeight)) &&
           (channel.MaxWeight <= std::max(0.f, targets.back().Weight) || safeEndpoint(channel.MaxWeight));
}

// A missing sparse vertex contributes zero. The sums are applied before skinning.
inline MorphDelta SampleMorphDelta(const MorphChannel& channel, MorphSegment segment, std::uint32_t vertex) {
    MorphDelta sum{vertex};
    auto add = [&](std::uint32_t index, float factor) {
        if (factor == 0 || index >= channel.Targets.size()) return;
        const auto& deltas = channel.Targets[index].Deltas;
        const auto it = std::lower_bound(deltas.begin(), deltas.end(), vertex,
            [](const MorphDelta& delta, std::uint32_t v) { return delta.Vertex < v; });
        if (it == deltas.end() || it->Vertex != vertex) return;
        sum.Position = sum.Position + it->Position * factor;
        sum.Normal = sum.Normal + it->Normal * factor;
        sum.Tangent = sum.Tangent + it->Tangent * factor;
    };
    add(segment.First, segment.FirstFactor);
    add(segment.Second, segment.SecondFactor);
    return sum;
}
}
