#pragma once
#include "RuntimeMorphData.h"
#include <cmath>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace GRuntime {
// A driver reads the current logical pose, renderer-local animated base
// (before drivers, live offsets and clamping), or an instance parameter.
// JointAngle is the shortest local rotation from identity in radians [0, pi].
// JointDistance is the distance between logical world-space bone origins.
enum class MorphDriverSource : std::uint8_t { Constant, Channel, Parameter, JointAngle, JointDistance };
struct MorphDriverInput {
    MorphDriverSource Source = MorphDriverSource::Constant;
    std::uint64_t ID = 0; // channel or parameter
    float Value = 0; // constant
    std::string Bone, OtherBone; // canonical paths, OtherBone only for distance
    bool operator==(const MorphDriverInput&) const = default;
};
struct MorphDriverParameter {
    std::uint64_t ID = 0;
    float DefaultValue = 0;
    bool operator==(const MorphDriverParameter&) const = default;
};
struct MorphDriverPoint {
    float X = 0, Y = 0;
    bool operator==(const MorphDriverPoint&) const = default;
};
enum class MorphDriverOp : std::uint8_t { Add, Subtract, Multiply, Divide, Min, Max, Clamp, Remap, Curve };
struct MorphDriverStep {
    MorphDriverOp Op = MorphDriverOp::Add;
    MorphDriverInput Input; // right operand for Add through Max
    float Min = 0, Max = 1; // Clamp and Remap
    float ToMin = 0, ToMax = 1; // Remap saturates before mapping, reversal allowed
    std::vector<MorphDriverPoint> Curve; // strictly increasing X, linear, held endpoints
    bool operator==(const MorphDriverStep&) const = default;
};
struct MorphDriver {
    MorphChannelID Output = 0;
    MorphDriverInput Input;
    std::vector<MorphDriverStep> Steps; // applied in order to Input, no intermediate references
    bool operator==(const MorphDriver&) const = default;
};
struct MorphDriverSet {
    std::uint64_t AnimatorObjectID = 0;
    std::vector<MorphDriverParameter> Parameters;
    std::vector<MorphDriver> Drivers; // unique additive outputs. No output may be used as an input.
    bool operator==(const MorphDriverSet&) const = default;
};

// Structural validation is shared with document readers. Scene identities,
// mesh channels, joint paths and variable denominators are resolved at runtime.
inline bool ValidateMorphDriverSet(const MorphDriverSet& set, std::string& error) {
    error.clear();
    auto fail = [&](const std::string& message) { error = "Morph driver " + message; return false; };
    if (set.Drivers.empty() && (set.AnimatorObjectID || !set.Parameters.empty()))
        return fail("has no output");
    std::set<std::uint64_t> parameters, outputs;
    for (const auto& p : set.Parameters)
        if (!p.ID || !std::isfinite(p.DefaultValue) || !parameters.insert(p.ID).second)
            return fail("invalid or duplicate parameter " + std::to_string(p.ID));
    for (const auto& d : set.Drivers)
        if (!d.Output || !outputs.insert(d.Output).second)
            return fail("invalid or duplicate output " + std::to_string(d.Output));
    auto validInput = [&](const MorphDriverInput& i) {
        const auto path = [](const std::string& name) { return !name.empty() && name.find('\0') == name.npos; };
        if (!std::isfinite(i.Value)) return false;
        if (i.Source == MorphDriverSource::JointAngle || i.Source == MorphDriverSource::JointDistance)
            return set.AnimatorObjectID && !i.ID && i.Value == 0 && path(i.Bone) &&
                (i.Source == MorphDriverSource::JointAngle ? i.OtherBone.empty() : path(i.OtherBone));
        if (!i.Bone.empty() || !i.OtherBone.empty()) return false;
        if (i.Source == MorphDriverSource::Constant) return i.ID == 0;
        if (!i.ID || i.Value != 0) return false;
        if (i.Source == MorphDriverSource::Channel) return !outputs.contains(i.ID);
        return i.Source == MorphDriverSource::Parameter && parameters.contains(i.ID);
    };
    for (const auto& d : set.Drivers) {
        if (!validInput(d.Input))
            return fail("invalid input or feedback at output " + std::to_string(d.Output));
        for (std::size_t index = 0; index < d.Steps.size(); ++index) {
            const auto& s = d.Steps[index];
            auto badStep = [&] { return fail("invalid step " + std::to_string(index) +
                " at output " + std::to_string(d.Output)); };
            const bool binary = s.Op <= MorphDriverOp::Max;
            if (s.Op > MorphDriverOp::Curve || !std::isfinite(s.Min) || !std::isfinite(s.Max) ||
                !std::isfinite(s.ToMin) || !std::isfinite(s.ToMax) ||
                (binary ? !validInput(s.Input) : s.Input != MorphDriverInput{})) return badStep();
            if (s.Op == MorphDriverOp::Divide && s.Input.Source == MorphDriverSource::Constant && s.Input.Value == 0)
                return badStep();
            if (s.Op != MorphDriverOp::Remap && (s.ToMin != 0 || s.ToMax != 1)) return badStep();
            if (s.Op == MorphDriverOp::Clamp || s.Op == MorphDriverOp::Remap) {
                if (s.Min > s.Max || (s.Op == MorphDriverOp::Remap && s.Min == s.Max)) return badStep();
            } else if (s.Min != 0 || s.Max != 1) return badStep();
            if (s.Op == MorphDriverOp::Curve) {
                if (s.Curve.size() < 2) return badStep();
                for (std::size_t j = 0; j < s.Curve.size(); ++j) {
                    const auto& p = s.Curve[j];
                    if (!std::isfinite(p.X) || !std::isfinite(p.Y) || (j && p.X <= s.Curve[j-1].X)) return badStep();
                }
            } else if (!s.Curve.empty()) return badStep();
        }
    }
    return true;
}
} // namespace GRuntime
