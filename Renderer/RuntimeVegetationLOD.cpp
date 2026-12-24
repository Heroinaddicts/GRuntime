#include "RuntimeVegetationLOD.h"
#include "RuntimePickingMath.h"
#include "RuntimeResourceApi.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <numeric>
#include <map>

namespace GRuntime {
namespace {
using Point = PickingMath::Vector;
double LengthSquared(Point p) { return p.Dot(p); }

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

// Keep original endpoints. The sum of squared distances to the planes in
// both one-rings favours short edges along the surface, without generating
// new positions, interpolating wind weights or averaging UV islands.
struct Quadric {
    double XX{}, XY{}, XZ{}, XW{}, YY{}, YZ{}, YW{}, ZZ{}, ZW{}, WW{};
    void Add(Point n, double w) {
        XX += n.X * n.X;
        XY += n.X * n.Y;
        XZ += n.X * n.Z;
        XW += n.X * w;
        YY += n.Y * n.Y;
        YZ += n.Y * n.Z;
        YW += n.Y * w;
        ZZ += n.Z * n.Z;
        ZW += n.Z * w;
        WW += w * w;
    }
    void Merge(const Quadric &q) {
        XX += q.XX;
        XY += q.XY;
        XZ += q.XZ;
        XW += q.XW;
        YY += q.YY;
        YZ += q.YZ;
        YW += q.YW;
        ZZ += q.ZZ;
        ZW += q.ZW;
        WW += q.WW;
    }
    double At(Point p) const {
        return XX * p.X * p.X + YY * p.Y * p.Y + ZZ * p.Z * p.Z + WW +
               2 * (p.X * (XY * p.Y + XZ * p.Z + XW) + p.Y * (YZ * p.Z + YW) + p.Z * ZW);
    }
};

using Index = std::uint32_t;
constexpr Index Invalid = std::numeric_limits<Index>::max();
struct Vertex {
    Point Position;
    double U = 0, V = 0;
    Quadric Error;
    std::vector<Index> Faces;
    Index Section = Invalid;
    bool Shared = false;
};
struct Triangle {
    Index A, B, C;
    // Rotate the winding so the specified corner comes first.
    Triangle From(Index v) const { return v == A ? *this : v == B ? Triangle{B, C, A} : Triangle{C, A, B}; }
};

// Only an interior vertex with a single closed fan can disappear. The open
// edges of cards, material boundaries and split normals/UVs stay fixed.
// The bounded work array also makes unusual high-valence fans conservative.
struct Fan {
    std::array<Index, 64> Neighbours;
    unsigned Count;
    bool Read(Index v, const Vertex &source, const std::vector<Triangle> &triangles) {
        if (source.Shared || source.Faces.size() < 3 || source.Faces.size() > Neighbours.size())
            return false;
        Count = static_cast<unsigned>(source.Faces.size());
        std::array<Index, 64> next;
        for (unsigned i = 0; i < Count; ++i) {
            const auto face = triangles[source.Faces[i]].From(v);
            Neighbours[i] = face.B;
            next[i] = face.C;
        }
        for (unsigned i = 1; i < Count; ++i) {
            unsigned j = i;
            while (j < Count && Neighbours[j] != next[i - 1])
                ++j;
            if (j == Count)
                return false;
            std::swap(Neighbours[i], Neighbours[j]);
            std::swap(next[i], next[j]);
            for (unsigned k = 0; k < i; ++k)
                if (Neighbours[k] == Neighbours[i])
                    return false;
        }
        return next[Count - 1] == Neighbours[0];
    }
};

// Classify geometric islands before considering attribute splits. Touching
// positions bind their cards together for sampling only. No new triangles
// span islands. Large components and shared material boundaries stay intact.
struct Island {
    std::vector<Index> Faces;
    std::vector<Index> Vertices;
    Point Center{}, Axis{};
    double Area = 0;
    bool Locked = false;
    unsigned Points = 0;
};
struct Box {
    Point Low{INFINITY, INFINITY, INFINITY}, High{-INFINITY, -INFINITY, -INFINITY};
    void Include(Point p) {
        Low = {std::min(Low.X, p.X), std::min(Low.Y, p.Y), std::min(Low.Z, p.Z)};
        High = {std::max(High.X, p.X), std::max(High.Y, p.Y), std::max(High.Z, p.Z)};
    }
};

struct IslandSampler {
    std::vector<Index> Parents;
    std::vector<Island> Islands;
    std::vector<unsigned char> Skip;
    Box Bounds;

    Index Root(Index v) {
        while (Parents[v] != v) {
            Parents[v] = Parents[Parents[v]];
            v = Parents[v];
        }
        return v;
    }
    void Join(Index a, Index b) {
        a = Root(a);
        b = Root(b);
        if (a != b)
            Parents[std::max(a, b)] = std::min(a, b);
    }

    // Partition equal-complexity islands by their longest spatial axis.
    // Select a real island nearest the local area and orientation distribution.
    // Move all of its points with the same positive uniform scale, retaining
    // winding, relative shape, UVs and every other source attribute.
    void Select(std::span<Index> ids, unsigned count, std::vector<Vertex> &vertices) {
        if (ids.size() <= count)
            return;
        Box centres;
        for (auto id : ids)
            centres.Include(Islands[id].Center);
        const auto size = centres.High - centres.Low;
        if (count > 1) {
            const auto axis = [&](Point p) {
                return size.X >= size.Y && size.X >= size.Z ? p.X : size.Y >= size.Z ? p.Y : p.Z;
            };
            const auto left = count / 2;
            const auto split = std::size_t(ids.size()) * left / count;
            std::nth_element(ids.begin(), ids.begin() + split, ids.end(), [&](Index a, Index b) {
                const auto x = axis(Islands[a].Center), y = axis(Islands[b].Center);
                return x == y ? a < b : x < y;
            });
            Select(ids.first(split), left, vertices);
            Select(ids.subspan(split), count - left, vertices);
            return;
        }
        Point centre{}, axis{};
        double area = 0;
        for (auto id : ids) {
            const auto &island = Islands[id];
            centre = centre + island.Center * island.Area;
            axis = axis + island.Axis;
            area += island.Area;
        }
        if (!(area > 0))
            return;
        centre = centre * (1 / area);
        axis = axis * (1 / area);
        double best = std::numeric_limits<double>::infinity();
        Index selected = Invalid;
        for (auto id : ids) {
            const auto &island = Islands[id];
            const double ratio = island.Area * ids.size() / area;
            const double score = LengthSquared(island.Center - centre) / (LengthSquared(size) + area) +
                                 .08 * LengthSquared(island.Axis * (1 / island.Area) - axis) +
                                 .04 * (ratio + 1 / ratio - 2);
            if (score < best || (score == best && id < selected)) {
                best = score;
                selected = id;
            }
        }
        if (selected == Invalid)
            return;
        auto &island = Islands[selected];
        double scale = std::clamp(std::sqrt(area / island.Area), 1., 6.);
        Box bounds;
        for (auto v : island.Vertices)
            bounds.Include(vertices[v].Position);
        const auto span = bounds.High - bounds.Low, whole = Bounds.High - Bounds.Low;
        if (span.X > 0)
            scale = std::min(scale, whole.X / span.X);
        if (span.Y > 0)
            scale = std::min(scale, whole.Y / span.Y);
        if (span.Z > 0)
            scale = std::min(scale, whole.Z / span.Z);
        const auto low = Bounds.Low - bounds.Low * scale, high = Bounds.High - bounds.High * scale;
        auto shift = island.Center * (1 - scale);
        const auto clamp = [](double value, double a, double b) { return std::max(a, std::min(value, b)); };
        shift = {clamp(shift.X, low.X, high.X), clamp(shift.Y, low.Y, high.Y), clamp(shift.Z, low.Z, high.Z)};
        for (auto v : island.Vertices)
            vertices[v].Position = vertices[v].Position * scale + shift;
        for (auto id : ids)
            if (id != selected)
                for (auto f : Islands[id].Faces)
                    Skip[f] = 1;
    }

    // Only remove whole, small, disconnected pieces. Do not touch sheet
    // islands here. They retain their own spatial distribution and coverage.
    using PositionMap = std::map<std::array<float, 3>, Index>;
    void ThinFragments(const std::vector<Vertex> &vertices, unsigned faces, const PositionMap &positions) {
        const auto diameter2 = LengthSquared(Bounds.High - Bounds.Low);
        double total = 0;
        for (const auto &part : Islands)
            total += part.Area;
        const double margin = std::sqrt(diameter2) * 1.e-5;
        // A split seam may have slightly different coordinates. Only use
        // proximity as a veto, never to join faces or to move a vertex.
        const auto touches = [&](Index vertex) {
            const auto p = vertices[vertex].Position;
            unsigned checked = 0;
            for (auto it = positions.lower_bound({float(p.X - margin), -INFINITY, -INFINITY});
                 it != positions.end() && it->first[0] <= p.X + margin; ++it) {
                if (++checked > 128)
                    return true;
                if (Root(it->second) != Root(vertex) &&
                    LengthSquared(vertices[it->second].Position - p) <= margin * margin)
                    return true;
            }
            return false;
        };
        std::vector<Index> candidates;
        for (Index i = 0; i < Islands.size(); ++i) {
            const auto &part = Islands[i];
            if (part.Locked || part.Faces.size() < part.Points || part.Area > total * .002)
                continue;
            Box bounds;
            for (auto v : part.Vertices)
                bounds.Include(vertices[v].Position);
            if (LengthSquared(bounds.High - bounds.Low) > .0025 * diameter2)
                continue;
            if (bounds.Low.X <= Bounds.Low.X || bounds.Low.Y <= Bounds.Low.Y || bounds.Low.Z <= Bounds.Low.Z ||
                bounds.High.X >= Bounds.High.X || bounds.High.Y >= Bounds.High.Y || bounds.High.Z >= Bounds.High.Z)
                continue;
            if (std::any_of(part.Vertices.begin(), part.Vertices.end(), touches))
                continue;
            candidates.push_back(i);
        }
        std::sort(candidates.begin(), candidates.end(), [&](Index a, Index b) {
            return Islands[a].Area == Islands[b].Area ? a < b : Islands[a].Area < Islands[b].Area;
        });
        double allowance = total * .02;
        for (auto id : candidates) {
            const auto &part = Islands[id];
            if (part.Area > allowance)
                break;
            allowance -= part.Area;
            if (Skip.empty())
                Skip.resize(faces);
            for (auto f : part.Faces)
                Skip[f] = 1;
        }
    }

    void Prepare(std::vector<Vertex> &vertices, const Index *indices, unsigned faces, unsigned budget, bool far) {
        if (faces <= budget)
            return;
        Parents.resize(vertices.size());
        std::iota(Parents.begin(), Parents.end(), 0);
        // The position pass can only join indexed components. A continuous
        // indexed mesh cannot reach the population threshold after that pass.
        std::vector<Index> owners(vertices.size(), Invalid);
        unsigned components = 0;
        for (Index i = 0; i < faces * 3; ++i) {
            const auto v = indices[i];
            if (owners[v] == Invalid) {
                owners[v] = 0;
                ++components;
            }
            if (i % 3 && Root(v) != Root(indices[i - i % 3])) {
                Join(v, indices[i - i % 3]);
                --components;
            }
        }
        if (components < 32)
            return;
        PositionMap positions;
        for (Index v = 0; v < vertices.size(); ++v) {
            if (owners[v] == Invalid)
                continue;
            owners[v] = Invalid;
            const auto p = vertices[v].Position;
            Bounds.Include(p);
            auto [it, inserted] = positions.try_emplace(std::array<float, 3>{float(p.X), float(p.Y), float(p.Z)}, v);
            if (!inserted)
                Join(v, it->second);
        }
        for (Index i = 0; i < faces; ++i) {
            const auto *t = indices + 3 * i;
            auto &id = owners[Root(t[0])];
            if (id == Invalid) {
                id = Index(Islands.size());
                Islands.emplace_back();
            }
            auto &part = Islands[id];
            part.Faces.push_back(i);
            const auto a = vertices[t[0]].Position, b = vertices[t[1]].Position, c = vertices[t[2]].Position;
            const auto n = (b - a).Cross(c - a);
            const double weight = std::sqrt(LengthSquared(n));
            part.Area += weight;
            part.Axis = part.Axis + n;
            part.Center = part.Center + (a + b + c) * (weight / 3);
        }
        if (Islands.size() < 32)
            return;
        for (const auto &[point, index] : positions)
            ++Islands[owners[Root(index)]].Points;
        for (Index i = 0; i < vertices.size(); ++i) {
            const auto id = owners[Root(i)];
            if (id == Invalid)
                continue;
            Islands[id].Vertices.push_back(i);
            Islands[id].Locked |= vertices[i].Shared;
        }
        if (far)
            ThinFragments(vertices, faces, positions);
        std::array<std::vector<Index>, 33> buckets;
        unsigned count = 0;
        for (Index i = 0; i < Islands.size(); ++i) {
            auto &part = Islands[i];
            if (part.Locked || !part.Area || part.Faces.size() >= buckets.size() || part.Points <= part.Faces.size())
                continue;
            Box extent;
            for (auto v : part.Vertices)
                extent.Include(vertices[v].Position);
            if (LengthSquared(extent.High - extent.Low) > .0625 * LengthSquared(Bounds.High - Bounds.Low))
                continue;
            part.Center = part.Center * (1 / part.Area);
            buckets[part.Faces.size()].push_back(i);
            ++count;
        }
        if (count < 32)
            return;
        Skip.resize(faces);
        for (auto &group : buckets)
            if (!group.empty()) {
                for (auto id : group)
                    for (auto v : Islands[id].Vertices)
                        vertices[v].Shared = true;
                const auto copies = std::max(1u, unsigned(std::lround(double(group.size()) * budget / faces)));
                Select(group, copies, vertices);
            }
    }
};

struct Surface {
    std::vector<Vertex> Vertices;
    std::vector<Triangle> Triangles;
    std::vector<Index> Active;
    struct Choice {
        double Cost;
        Index Source, Target;
    };
    std::vector<Choice> Choices;

    void Add(Triangle t) {
        auto &a = Vertices[t.A];
        auto &b = Vertices[t.B];
        auto &c = Vertices[t.C];
        const auto cross = (b.Position - a.Position).Cross(c.Position - a.Position);
        const double length = std::sqrt(LengthSquared(cross));
        if (!length)
            return;
        const auto normal = cross * (1 / length);
        const auto w = -normal.Dot(a.Position);
        for (auto v : {t.A, t.B, t.C}) {
            auto &point = Vertices[v];
            if (point.Faces.empty())
                Active.push_back(v);
            point.Faces.push_back(static_cast<Index>(Triangles.size()));
            point.Error.Add(normal, w);
        }
        Triangles.push_back(t);
    }
    bool Legal(const Fan &fan, Index source, Index target) const {
        const auto &from = Vertices[source];
        const auto &to = Vertices[target];
        unsigned k = 0;
        while (k < fan.Count && fan.Neighbours[k] != target)
            ++k;
        if (k == fan.Count || to.Faces.size() > fan.Neighbours.size())
            return false;
        // Link condition. No third common neighbour may create a pinch,
        // and the tetrahedron case cannot leave two coincident triangles.
        const auto left = fan.Neighbours[(k + fan.Count - 1) % fan.Count], right = fan.Neighbours[(k + 1) % fan.Count];
        for (auto i : to.Faces) {
            const auto t = Triangles[i].From(target);
            if (t.B == source || t.C == source)
                continue;
            if (fan.Count == 3 && ((t.B == left && t.C == right) || (t.B == right && t.C == left)))
                return false;
            for (unsigned j = 0; j < fan.Count; ++j) {
                const auto x = fan.Neighbours[j];
                if (x != left && x != right && (x == t.B || x == t.C))
                    return false;
            }
        }
        for (auto i : from.Faces) {
            const auto t = Triangles[i].From(source);
            if (t.B == target || t.C == target)
                continue;
            const auto &b = Vertices[t.B];
            const auto &c = Vertices[t.C];
            const auto edge = c.Position - b.Position;
            const auto old = edge.Cross(from.Position - b.Position);
            const auto now = edge.Cross(to.Position - b.Position);
            if (now.Dot(old) <= 1.e-6 * LengthSquared(old))
                return false;
            const auto uv = [&](const Vertex &v) { return (c.U - b.U) * (v.V - b.V) - (c.V - b.V) * (v.U - b.U); };
            const auto previous = uv(from);
            if (previous != 0 && previous * uv(to) <= 0)
                return false;
        }
        return true;
    }
    void Collapse(Index source, Index target) {
        auto &from = Vertices[source];
        auto &to = Vertices[target];
        to.Error.Merge(from.Error);
        for (auto i : from.Faces) {
            auto &face = Triangles[i];
            const auto t = face.From(source);
            if (t.B == target || t.C == target) {
                for (auto v : {t.B, t.C}) {
                    auto &list = Vertices[v].Faces;
                    const auto found = std::find(list.begin(), list.end(), i);
                    *found = list.back();
                    list.pop_back();
                }
                face.A = Invalid;
            } else {
                face = {target, t.B, t.C};
                to.Faces.push_back(i);
            }
        }
        from.Faces.clear();
    }
    void Reduce(unsigned budget) {
        auto remaining = Triangles.size();
        Fan fan;
        while (remaining > budget + 1) {
            Choices.clear();
            for (auto id : Active) {
                const auto &vertex = Vertices[id];
                if (!fan.Read(id, vertex, Triangles))
                    continue;
                Choice best{std::numeric_limits<double>::infinity(), id, Invalid};
                for (unsigned k = 0; k < fan.Count; ++k) {
                    const auto other = fan.Neighbours[k];
                    const auto &end = Vertices[other];
                    const double cost = std::max(0., vertex.Error.At(end.Position) + end.Error.At(end.Position)) +
                                        .001 * LengthSquared(vertex.Position - end.Position);
                    if (cost < best.Cost && Legal(fan, id, other))
                        best = {cost, id, other};
                }
                if (best.Target != Invalid)
                    Choices.push_back(best);
            }
            std::sort(Choices.begin(), Choices.end(), [](const Choice &a, const Choice &b) {
                return a.Cost == b.Cost ? a.Source < b.Source : a.Cost < b.Cost;
            });
            const auto before = remaining;
            for (const auto &choice : Choices) {
                if (remaining <= budget + 1)
                    break;
                if (!fan.Read(choice.Source, Vertices[choice.Source], Triangles) ||
                    !Legal(fan, choice.Source, choice.Target))
                    continue;
                Collapse(choice.Source, choice.Target);
                remaining -= 2;
            }
            if (remaining == before)
                break;
        }
    }
    void Clear() {
        for (auto id : Active) {
            Vertices[id].Faces.clear();
            Vertices[id].Error = {};
        }
        Active.clear();
        Triangles.clear();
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
    if (source.IndexCount % 3 || source.IndexOffset % 4 || !source.VertexCount || source.VertexStride < 12 ||
        source.PositionOffset > source.VertexStride - 12 ||
        (source.UVOffset >= 0 && unsigned(source.UVOffset) > source.VertexStride - 8) ||
        std::uint64_t(source.VertexCount) * source.VertexStride > source.IndexOffset ||
        source.IndexOffset > source.Bytes.size() || source.IndexCount > (source.Bytes.size() - source.IndexOffset) / 4)
        return false;
    const auto budgets = SectionBudgets(source, target);
    if (budgets.empty())
        return false;
    Surface surface;
    surface.Vertices.resize(source.VertexCount);
    for (Index i = 0; i < source.VertexCount; ++i) {
        auto &v = surface.Vertices[i];
        const auto *bytes = source.Bytes.data() + std::size_t(i) * source.VertexStride;
        float p[3];
        std::memcpy(p, bytes + source.PositionOffset, sizeof(p));
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
            return false;
        v.Position = {p[0], p[1], p[2]};
        if (source.UVOffset >= 0) {
            float uv[2];
            std::memcpy(uv, bytes + source.UVOffset, sizeof(uv));
            if (!std::isfinite(uv[0]) || !std::isfinite(uv[1]))
                return false;
            v.U = uv[0];
            v.V = uv[1];
        }
    }
    std::vector<Index> indices(source.IndexCount);
    std::memcpy(indices.data(), source.Bytes.data() + source.IndexOffset, indices.size() * sizeof(Index));
    for (std::size_t i = 0; i < source.Sections.size(); ++i) {
        const auto &section = source.Sections[i];
        if (section.FirstIndex > source.IndexCount || section.IndexCount > source.IndexCount - section.FirstIndex ||
            section.IndexCount % 3)
            return false;
        for (Index j = 0; j < section.IndexCount; ++j) {
            const auto v = indices[section.FirstIndex + j];
            if (v >= source.VertexCount)
                return false;
            auto &vertex = surface.Vertices[v];
            vertex.Shared |= vertex.Section != Invalid && vertex.Section != i;
            vertex.Section = static_cast<Index>(i);
        }
    }
    // Protect seams between sections even when their UVs split the indices.
    if (source.Sections.size() > 1) {
        std::map<std::array<float, 3>, Index> positions;
        for (Index i = 0; i < surface.Vertices.size(); ++i) {
            auto &v = surface.Vertices[i];
            if (v.Section == Invalid)
                continue;
            const auto p = v.Position;
            const auto [it, fresh] = positions.try_emplace(std::array<float, 3>{float(p.X), float(p.Y), float(p.Z)}, i);
            auto &other = surface.Vertices[it->second];
            if (!fresh && (other.Section != v.Section || other.Shared))
                v.Shared = other.Shared = true;
        }
    }
    MeshRenderData result;
    result.VertexStride = source.VertexStride;
    result.PositionOffset = source.PositionOffset;
    result.NormalOffset = source.NormalOffset;
    result.ColorOffset = source.ColorOffset;
    result.UVOffset = source.UVOffset;
    result.LocalBounds = source.LocalBounds;
    std::vector<Index> compact(source.VertexCount, Invalid), reduced;
    for (std::size_t i = 0; i < source.Sections.size(); ++i) {
        const auto &section = source.Sections[i];
        const auto first = static_cast<Index>(reduced.size());
        IslandSampler sampler;
        sampler.Prepare(surface.Vertices, indices.data() + section.FirstIndex, section.IndexCount / 3, budgets[i],
                        level == 2);
        for (Index j = 0; j < section.IndexCount; j += 3) {
            if (!sampler.Skip.empty() && sampler.Skip[j / 3])
                continue;
            const auto *v = indices.data() + section.FirstIndex + j;
            surface.Add({v[0], v[1], v[2]});
        }
        surface.Reduce(budgets[i]);
        for (const auto &t : surface.Triangles)
            if (t.A != Invalid) {
                for (auto v : {t.A, t.B, t.C}) {
                    if (compact[v] == Invalid) {
                        compact[v] = result.VertexCount++;
                        const auto *src = source.Bytes.data() + std::size_t(v) * source.VertexStride;
                        const auto start = result.Bytes.size();
                        result.Bytes.insert(result.Bytes.end(), src, src + source.VertexStride);
                        const auto p = surface.Vertices[v].Position;
                        const float xyz[]{float(p.X), float(p.Y), float(p.Z)};
                        std::memcpy(result.Bytes.data() + start + source.PositionOffset, xyz, sizeof(xyz));
                    }
                    reduced.push_back(compact[v]);
                }
            }
        const auto count = static_cast<Index>(reduced.size()) - first;
        if (!count && section.IndexCount)
            return false;
        result.Sections.push_back({first, count, section.MaterialSlot});
        surface.Clear();
    }
    if (reduced.empty() || reduced.size() >= source.IndexCount)
        return false;
    result.IndexCount = static_cast<Index>(reduced.size());
    while (result.Bytes.size() % 4)
        result.Bytes.push_back(0);
    result.IndexOffset = result.Bytes.size();
    result.Bytes.resize(result.IndexOffset + reduced.size() * sizeof(Index));
    std::memcpy(result.Bytes.data() + result.IndexOffset, reduced.data(), reduced.size() * sizeof(Index));
    output = std::move(result);
    return true;
}
}
