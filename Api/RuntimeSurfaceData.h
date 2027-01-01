#pragma once
#include "Math/Vector3.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace GRuntime {
// One entry per final follower vertex, in vertex order. Triangle is a
// zero-based primitive ordinal in the source's complete UInt32 index stream.
struct SurfacePoint {
    std::uint32_t Triangle = 0;
    Vector3 Barycentric; // weights of A, B, C in index order
    Vector3 Offset;      // metres in the rest triangle's T, B, N frame
    float Weight = 1;    // finite in [0,1]
};

// Signatures include rest positions and ordered topology. Runtime IDs are
// deliberately separate, so multiple instances may share the same geometry.
struct SurfaceBindingData {
    std::uint64_t SourceSignature = 0, TargetSignature = 0;
    std::uint32_t SourceVertexCount = 0, SourceIndexCount = 0;
    std::vector<SurfacePoint> Points;
};
struct SurfaceBinding {
    std::uint64_t SourceObjectID = 0;
    std::shared_ptr<const SurfaceBindingData> Data;
};
} // namespace GRuntime
