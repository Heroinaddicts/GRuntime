#include "RuntimeVegetationLOD.h"
#include "RuntimePickingMath.h"
#include "RuntimeResourceApi.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>

namespace GRuntime {
namespace {
using Point = PickingMath::Vector;
using Triangle = std::array<std::uint32_t, 3>;

double Coordinate(Point p, unsigned axis) { return axis == 0 ? p.X : (axis == 1 ? p.Y : p.Z); }
double LengthSquared(Point p) { return p.Dot(p); }

struct Face {
    Triangle Vertices;
    Point Center;
    std::uint32_t Order;
};

// Reserve the small parts before sharing the remaining budget. A thin trunk
// or stem should survive even if another material contains thousands of leaves.
std::vector<unsigned> SectionBudgets(const MeshRenderData &mesh, unsigned target) {
    std::vector<unsigned> budgets;
    std::vector<double> weights;
    unsigned reserved = 0;
    for (const auto &section : mesh.Sections) {
        const unsigned count = section.IndexCount / 3;
        const unsigned base = count <= target / 8 ? count : std::min(count, 8u);
        if (base > target - reserved)
            return {};
        budgets.push_back(base);
        weights.push_back(std::sqrt(double(count)));
        reserved += base;
    }
    const auto bases = budgets;
    while (reserved < target) {
        std::size_t best = budgets.size();
        double score = 0;
        for (std::size_t i = 0; i < budgets.size(); ++i) {
            if (budgets[i] >= mesh.Sections[i].IndexCount / 3)
                continue;
            const double share = weights[i] / (1 + budgets[i] - bases[i]);
            if (share > score) {
                score = share;
                best = i;
            }
        }
        if (best == budgets.size())
            break;
        ++budgets[best];
        ++reserved;
    }
    return budgets;
}

struct Builder {
    const MeshRenderData &Source;
    MeshRenderData &Result;
    std::vector<Point> Positions;
    std::vector<std::uint32_t> Indices;

    // Preserve the complete prepared vertex payload, including UV seams and
    // colour variation. Only positions of clustered faces are fitted.
    void Emit(const Triangle &vertices, const std::array<Point, 3> &points) {
        for (unsigned i = 0; i < 3; ++i) {
            const auto *vertex = Source.Bytes.data() + std::size_t(vertices[i]) * Source.VertexStride;
            const auto start = Result.Bytes.size();
            Result.Bytes.insert(Result.Bytes.end(), vertex, vertex + Source.VertexStride);
            const float xyz[]{float(points[i].X), float(points[i].Y), float(points[i].Z)};
            std::memcpy(Result.Bytes.data() + start + Source.PositionOffset, xyz, sizeof(xyz));
            Indices.push_back(Result.VertexCount++);
        }
    }

    void CopyFace(const Face &face) {
        const auto &v = face.Vertices;
        Emit(v, {Positions[v[0]], Positions[v[1]], Positions[v[2]]});
    }

    // Represent a small patch by a facet in the plane of an actual local
    // face. This preserves the distribution of leaf orientations from
    // oblique views, and keeps normals, UVs and colours on one atlas island.
    void Fit(std::span<const Face> faces) {
        Point center;
        Point low = Positions[faces.front().Vertices[0]], high = low;
        double area = 0;
        for (const auto &f : faces) {
            const auto &v = f.Vertices;
            const Point cross = (Positions[v[1]] - Positions[v[0]]).Cross(Positions[v[2]] - Positions[v[0]]);
            const double weight = std::sqrt(LengthSquared(cross));
            area += weight;
            center = center + f.Center * weight;
            for (auto i : v) {
                const auto p = Positions[i];
                low = {std::min(low.X, p.X), std::min(low.Y, p.Y), std::min(low.Z, p.Z)};
                high = {std::max(high.X, p.X), std::max(high.Y, p.Y), std::max(high.Z, p.Z)};
            }
        }
        if (!(area > 0))
            return;
        center = center * (1. / area);
        const auto nearest = std::min_element(faces.begin(), faces.end(), [&](const Face &a, const Face &b) {
            return LengthSquared(a.Center - center) < LengthSquared(b.Center - center);
        });
        const auto &v = nearest->Vertices;
        const auto v1 = Positions[v[1]] - Positions[v[0]], v2 = Positions[v[2]] - Positions[v[0]];
        auto normal = v1.Cross(v2);
        normal = normal * (1. / std::sqrt(LengthSquared(normal)));
        // Pull the area centroid towards occupied geometry to leave holes open.
        center = center * .65 + nearest->Center * .35;
        const auto perp = [&](Point p) { return p - normal * p.Dot(normal); };
        Point longest;
        for (const auto &f : faces)
            for (auto i : f.Vertices) {
                auto p = perp(Positions[i] - center);
                if (LengthSquared(p) > LengthSquared(longest))
                    longest = p;
            }
        if (!(LengthSquared(longest) > 0))
            return;
        const auto u = longest * (1. / std::sqrt(LengthSquared(longest))), w = normal.Cross(u);
        double x = 0, y = 0;
        for (const auto &f : faces)
            for (auto i : f.Vertices) {
                auto p = Positions[i] - center;
                const double along = p.Dot(u), across = p.Dot(w);
                x += along * along;
                y += across * across;
            }
        const double aspect = y > 0 ? std::clamp(std::sqrt(x / y), .7, 4.) : 4.;
        // Twice the original surface area equals span * width. A small margin
        // compensates for clipping the new corners to their source cluster.
        const double span = std::sqrt(area * aspect) * 1.04;
        const double width = span / aspect;
        std::array<Point, 3> q{center + u * (span * 2. / 3.), center - u * (span / 3.) + w * (width * .5),
                               center - u * (span / 3.) - w * (width * .5)};
        for (auto &p : q)
            p = {std::clamp(p.X, low.X, high.X), std::clamp(p.Y, low.Y, high.Y), std::clamp(p.Z, low.Z, high.Z)};
        const auto cross = (q[1] - q[0]).Cross(q[2] - q[0]);
        if (LengthSquared(cross) == 0) {
            CopyFace(*nearest);
            return;
        }
        if (cross.Dot(normal) < 0)
            std::swap(q[1], q[2]);
        Emit(v, q);
    }
    void Reduce(std::span<Face> faces, unsigned budget) {
        if (faces.size() <= budget) {
            for (const auto &face : faces)
                CopyFace(face);
            return;
        }
        if (budget == 1) {
            Fit(faces);
            return;
        }
        Point low = faces.front().Center, high = low;
        for (const auto &face : faces) {
            const auto c = face.Center;
            low = {std::min(low.X, c.X), std::min(low.Y, c.Y), std::min(low.Z, c.Z)};
            high = {std::max(high.X, c.X), std::max(high.Y, c.Y), std::max(high.Z, c.Z)};
        }
        const Point size = high - low;
        const unsigned axis = size.X >= size.Y && size.X >= size.Z ? 0 : (size.Y >= size.Z ? 1 : 2);
        const auto half = faces.size() / 2;
        std::sort(faces.begin(), faces.end(), [&](const Face &left, const Face &right) {
            const auto a = Coordinate(left.Center, axis), b = Coordinate(right.Center, axis);
            return a == b ? left.Order < right.Order : a < b;
        });
        std::size_t split = half;
        // Prefer a gap between branches near the median; keep recursion balanced.
        double gap = Coordinate(size, axis) * .0125;
        for (std::size_t i = std::max<std::size_t>(1, faces.size() / 4);
             i <= std::min(faces.size() - 1, faces.size() * 3 / 4); ++i) {
            const double space = Coordinate(faces[i].Center, axis) - Coordinate(faces[i - 1].Center, axis);
            if (space > gap) {
                gap = space;
                split = i;
            }
        }
        const unsigned leftBudget =
            std::clamp<unsigned>(unsigned(std::lround(double(budget) * split / faces.size())), 1, budget - 1);
        Reduce(faces.first(split), leftBudget);
        Reduce(faces.subspan(split), budget - leftBudget);
    }
};
}

bool BuildVegetationLOD(const MeshRenderData &source, unsigned level, MeshRenderData &output) {
    if (level != 1 && level != 2)
        return false;
    const unsigned target = level == 1 ? 1440 : 576;
    if (source.IndexCount / 3 <= target || source.Sections.empty() || !source.Bones.empty() ||
        source.BoneIndicesOffset >= 0 || source.BoneWeightsOffset >= 0 || !source.TerrainMaterials.empty())
        return false;
    if (!source.VertexCount || source.VertexStride < 12 || source.PositionOffset > source.VertexStride - 12 ||
        std::uint64_t(source.VertexCount) * source.VertexStride > source.IndexOffset ||
        source.IndexOffset > source.Bytes.size() ||
        source.IndexCount > (source.Bytes.size() - source.IndexOffset) / 4)
        return false;
    const auto budgets = SectionBudgets(source, target);
    if (budgets.empty())
        return false;
    MeshRenderData result;
    result.VertexStride = source.VertexStride;
    result.PositionOffset = source.PositionOffset;
    result.NormalOffset = source.NormalOffset;
    result.ColorOffset = source.ColorOffset;
    result.UVOffset = source.UVOffset;
    result.LocalBounds = source.LocalBounds;
    Builder builder{source, result, {}, {}};
    builder.Positions.reserve(source.VertexCount);
    for (std::uint32_t i = 0; i < source.VertexCount; ++i) {
        float xyz[3];
        std::memcpy(xyz, source.Bytes.data() + std::size_t(i) * source.VertexStride + source.PositionOffset,
                    sizeof(xyz));
        if (!std::isfinite(xyz[0]) || !std::isfinite(xyz[1]) || !std::isfinite(xyz[2]))
            return false;
        builder.Positions.emplace_back(xyz[0], xyz[1], xyz[2]);
    }
    result.Bytes.reserve(std::size_t(target) * 3 * source.VertexStride + std::size_t(target) * 12);
    builder.Indices.reserve(std::size_t(target) * 3);
    std::vector<Face> faces;
    for (std::size_t i = 0; i < source.Sections.size(); ++i) {
        const auto &section = source.Sections[i];
        if (section.FirstIndex > source.IndexCount ||
            section.IndexCount > source.IndexCount - section.FirstIndex || section.IndexCount % 3)
            return false;
        faces.clear();
        faces.reserve(section.IndexCount / 3);
        for (unsigned j = 0; j < section.IndexCount; j += 3) {
            Triangle v;
            const auto offset = source.IndexOffset + std::uint64_t(section.FirstIndex + j) * 4;
            std::memcpy(v.data(), source.Bytes.data() + offset, sizeof(v));
            if (*std::max_element(v.begin(), v.end()) >= source.VertexCount)
                return false;
            const auto &p = builder.Positions;
            if (LengthSquared((p[v[1]] - p[v[0]]).Cross(p[v[2]] - p[v[0]])) == 0)
                continue;
            faces.push_back({v, (p[v[0]] + p[v[1]] + p[v[2]]) * (1.0 / 3), j});
        }
        const auto first = static_cast<std::uint32_t>(builder.Indices.size());
        builder.Reduce(faces, budgets[i]);
        const auto count = static_cast<std::uint32_t>(builder.Indices.size()) - first;
        if (!count && section.IndexCount)
            return false;
        result.Sections.push_back({first, count, section.MaterialSlot});
    }
    if (builder.Indices.empty() || builder.Indices.size() >= source.IndexCount)
        return false;
    result.IndexCount = static_cast<std::uint32_t>(builder.Indices.size());
    while (result.Bytes.size() % 4)
        result.Bytes.push_back(0);
    result.IndexOffset = result.Bytes.size();
    result.Bytes.resize(result.IndexOffset + result.IndexCount * 4);
    std::memcpy(result.Bytes.data() + result.IndexOffset, builder.Indices.data(), result.IndexCount * 4);
    output = std::move(result);
    return true;
}
}
