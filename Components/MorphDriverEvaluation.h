#pragma once
#include "Api/RuntimeMorphDriver.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace GRuntime {
// Only installed, structurally validated drivers are evaluated. The callback
// reads live inputs, never output weights (including results from this pass).
template<class Read>
bool EvaluateMorphDriver(const MorphDriver& driver, Read&& read, float& output, std::string& error) {
    auto fail = [&](const std::string& why) {
        error = "Morph driver output " + std::to_string(driver.Output) + ": " + why;
        return false;
    };
    auto sample = [&](const MorphDriverInput& input, double& value) {
        if (input.Source == MorphDriverSource::Constant) value = input.Value;
        else if (!read(input,value)) return fail(error);
        return std::isfinite(value) || fail("non-finite input");
    };
    double value;
    if (!sample(driver.Input,value)) return false;
    for (std::size_t index = 0; index < driver.Steps.size(); ++index) {
        const auto& step = driver.Steps[index];
        double rhs = 0;
        if (step.Op <= MorphDriverOp::Max && !sample(step.Input,rhs)) return false;
        switch (step.Op) {
        case MorphDriverOp::Add: value += rhs; break;
        case MorphDriverOp::Subtract: value -= rhs; break;
        case MorphDriverOp::Multiply: value *= rhs; break;
        case MorphDriverOp::Divide:
            if (rhs == 0) return fail("division by zero at step " + std::to_string(index));
            value /= rhs;
            break;
        case MorphDriverOp::Min: value = (std::min)(value,rhs); break;
        case MorphDriverOp::Max: value = (std::max)(value,rhs); break;
        case MorphDriverOp::Clamp:
            value = std::clamp(value,double(step.Min),double(step.Max));
            break;
        case MorphDriverOp::Remap: {
            const double t = (value-step.Min)/(double(step.Max)-step.Min);
            value = std::lerp(double(step.ToMin),double(step.ToMax),std::clamp(t,0.0,1.0));
            break;
        }
        case MorphDriverOp::Curve: {
            const auto& points = step.Curve;
            const auto it = std::lower_bound(points.begin(),points.end(),value,
                [](const auto& point,double x){ return point.X < x; });
            if (it == points.begin()) value = points.front().Y;
            else if (it == points.end()) value = points.back().Y;
            else {
                const auto& a = *(it-1);
                const double t = (value-a.X)/(double(it->X)-a.X);
                value = std::lerp(double(a.Y),double(it->Y),t);
            }
            break;
        }
        default: return fail("invalid operation");
        }
        if (!std::isfinite(value)) return fail("overflow at step " + std::to_string(index));
    }
    if (std::abs(value) > (std::numeric_limits<float>::max)()) return fail("correction exceeds float range");
    output = static_cast<float>(value);
    return true;
}
} // namespace GRuntime
