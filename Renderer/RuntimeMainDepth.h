#pragma once
#include "Api/RuntimeShaderData.h"
#include "GRHIApi.h"

namespace GRuntime::MainDepth {
// Main and reflected cameras use reverse D32. The shadow atlases retain their
// own forward projections, clear values, comparisons and sampling biases.
inline constexpr float Clear = 0.0f;
inline constexpr GRHI::CompareOp NearerEqual = GRHI::CompareOp::GreaterEqual;

constexpr GRHI::CompareOp Compare(ShaderDepthCompare authored) {
    using Op = GRHI::CompareOp;
    switch (authored) {
        case ShaderDepthCompare::Never: return Op::Never;
        case ShaderDepthCompare::Less: return Op::Greater;
        case ShaderDepthCompare::Equal: return Op::Equal;
        case ShaderDepthCompare::LessEqual: return NearerEqual;
        case ShaderDepthCompare::Greater: return Op::Less;
        case ShaderDepthCompare::NotEqual: return Op::NotEqual;
        case ShaderDepthCompare::GreaterEqual: return Op::LessEqual;
        case ShaderDepthCompare::Always: return Op::Always;
    }
    return Op::Never;
}
}
