#include "../Renderer/RuntimeVegetationLOD.h"
#include "RuntimeResourceApi.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

using namespace GRuntime;
namespace {
using Index = std::uint32_t;
using Point = std::array<float, 3>;
struct Vertex {
    Point Position, Normal;
    float Color[4], UV[2];
};
void Check(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

struct Geometry {
    std::vector<Vertex> Vertices;
    std::vector<Index> Indices;
    std::vector<MeshSection> Sections;

    // A split UV seam and hard normals separate two sheets. The positions
    // on the two seam edges are bit-identical at every height.
    void Tube(unsigned half) {
        constexpr unsigned sides = 32, steps = 64;
        const auto first = Index(Indices.size()), base = Index(Vertices.size());
        const unsigned width = sides / 2 + 1;
        for (unsigned i = 0; i <= steps; ++i)
            for (unsigned j = 0; j < width; ++j) {
                const double a = 2. * Pi * ((j + half * (width - 1)) % sides) / sides;
                const float x = float(std::sin(a)), z = float(std::cos(a)), h = float(i) / steps;
                Vertices.push_back({{.35f * x, 8 * h, .35f * z},
                                    {x, half ? .1f : -.1f, z},
                                    {h, 1 - h, 0, 1},
                                    {float(j) / (width - 1), h}});
                if (i < steps && j + 1 < width) {
                    const auto v = base + i * width + j;
                    Indices.insert(Indices.end(), {v, v + 1, v + width, v + 1, v + width + 1, v + width});
                }
            }
        Sections.push_back({first, Index(Indices.size()) - first, half + 2});
    }
    void Cards(unsigned count) {
        const auto first = Index(Indices.size());
        for (unsigned i = 0; i < count; ++i) {
            const auto v = Index(Vertices.size());
            for (unsigned j = 0; j < 4; ++j) {
                const float x = float(j % 2), y = float(j / 2);
                Vertices.push_back({{2.f * i + 2 + x, 2.f * (i % 9) + y, 0}, {0, 0, 1}, {1, 0, 1, y}, {x, y}});
            }
            Indices.insert(Indices.end(), {v, v + 1, v + 2, v + 1, v + 3, v + 2});
        }
        Sections.push_back({first, Index(Indices.size()) - first, 7});
    }
    MeshRenderData Mesh() const {
        MeshRenderData m;
        m.VertexStride = sizeof(Vertex);
        m.VertexCount = Index(Vertices.size());
        m.NormalOffset = offsetof(Vertex, Normal);
        m.ColorOffset = offsetof(Vertex, Color);
        m.UVOffset = offsetof(Vertex, UV);
        m.IndexOffset = Vertices.size() * sizeof(Vertex);
        m.IndexCount = Index(Indices.size());
        m.Sections = Sections;
        m.Bytes.resize(m.IndexOffset + m.IndexCount * 4);
        std::memcpy(m.Bytes.data(), Vertices.data(), m.IndexOffset);
        std::memcpy(m.Bytes.data() + m.IndexOffset, Indices.data(), m.IndexCount * 4);
        return m;
    }
};
void CheckSurface(const Geometry &source, const MeshRenderData &mesh) {
    Check(mesh.Sections.size() == 3 && mesh.VertexStride == sizeof(Vertex) &&
              mesh.NormalOffset == offsetof(Vertex, Normal) && mesh.ColorOffset == offsetof(Vertex, Color) &&
              mesh.UVOffset == offsetof(Vertex, UV),
          "Vertex or section layout changed");
    std::map<std::pair<Point, Point>, unsigned> edges;
    std::set<std::pair<unsigned, Point>> seams;
    for (unsigned s = 0; s < 3; ++s) {
        const auto &section = mesh.Sections[s];
        Check(section.MaterialSlot == source.Sections[s].MaterialSlot && section.IndexCount % 3 == 0 &&
                  section.FirstIndex + section.IndexCount <= mesh.IndexCount,
              "Material slot or section changed");
        if (s == 2)
            Check(section.IndexCount == source.Sections[s].IndexCount, "Independent cards lost faces");
        for (Index i = 0; i < section.IndexCount; i += 3) {
            Point p[3];
            for (unsigned j = 0; j < 3; ++j) {
                Index v;
                std::memcpy(&v, mesh.Bytes.data() + mesh.IndexOffset + 4 * (section.FirstIndex + i + j), 4);
                Check(v < mesh.VertexCount, "Invalid reduced index");
                Vertex vertex;
                std::memcpy(&vertex, mesh.Bytes.data() + v * sizeof(Vertex), sizeof(Vertex));
                const auto found =
                    std::find_if(source.Vertices.begin(), source.Vertices.end(), [&](const auto &original) {
                        return !std::memcmp(&original, &vertex, sizeof(Vertex));
                    });
                Check(found != source.Vertices.end(), "Generated vertex changed the original attributes");
                if (s == 2)
                    Check(Index(found - source.Vertices.begin()) ==
                              source.Indices[source.Sections[s].FirstIndex + i + j],
                          "Disconnected card indices were mixed");
                else {
                    Check((vertex.Normal[1] > 0) == bool(s), "Hard normal crossed a material boundary");
                    if (vertex.UV[0] == 0 || vertex.UV[0] == 1)
                        seams.emplace(s, vertex.Position);
                }
                p[j] = vertex.Position;
            }
            if (s < 2)
                for (unsigned j = 0; j < 3; ++j)
                    ++edges[std::minmax(p[j], p[(j + 1) % 3])];
        }
    }
    Check(seams.size() == 2 * 2 * 65, "Lost a hard edge or UV seam");
    unsigned rims = 0;
    for (const auto &[edge, count] : edges) {
        if (count == 2)
            continue;
        const auto a = edge.first[1], b = edge.second[1];
        Check(count == 1 && a == b && (a == 0 || a == 8), "Interior crack or non-manifold edge");
        ++rims;
    }
    Check(rims == 64, "Open rims changed");
}
void CheckWholeFragments() {
    Geometry g;
    g.Tube(0);
    g.Tube(1);
    // The first two closed components almost touch across an attribute
    // split. A discount for tiny detached parts must never open that seam.
    for (unsigned k = 0; k < 48; ++k) {
        const auto v = Index(g.Vertices.size());
        const float y = k == 1 ? .110001f : .1f + .13f * k;
        const float x = k < 2 ? 0.f : .005f * k;
        for (Point point : {Point{x, y, 0}, Point{x + .01f, y, 0}, Point{x, y + .01f, 0}, Point{x, y, .01f}})
            g.Vertices.push_back({point, {0, 0, 1}, {100.f + k, 0, 0, 1}, {0, 0}});
        for (auto delta : {0, 1, 2, 1, 0, 3, 2, 1, 3, 0, 2, 3})
            g.Indices.push_back(v + delta);
    }
    g.Sections = {{0, Index(g.Indices.size()), 0}};
    const auto source = g.Mesh();
    for (unsigned level : {1u, 2u}) {
        MeshRenderData mesh;
        Check(BuildVegetationLOD(source, level, mesh), "Skipped mixed connected topology");
        std::map<unsigned, unsigned> counts;
        for (unsigned i = 0; i < mesh.IndexCount; ++i) {
            Index v;
            std::memcpy(&v, mesh.Bytes.data() + mesh.IndexOffset + 4 * i, 4);
            Check(v < mesh.VertexCount, "Out of range mixed index");
            Vertex vertex;
            std::memcpy(&vertex, mesh.Bytes.data() + v * sizeof(Vertex), sizeof(Vertex));
            if (vertex.Color[0] >= 100)
                ++counts[unsigned(vertex.Color[0])];
        }
        Check(counts.contains(100) && counts.contains(101), "Nearly touching fragments disappeared");
        for (const auto &[_, n] : counts)
            Check(n == 12, "A closed component was partially deleted");
        Check(level == 1 ? counts.size() == 48 : counts.size() < 48, "Tiny component sampling chose the wrong level");
    }
}

void CheckCardSampling(const Geometry &source) {
    const auto input = source.Mesh();
    const auto &original = input.Sections.back();
    unsigned previous = original.IndexCount;
    for (unsigned level : {1u, 2u}) {
        MeshRenderData mesh;
        Check(BuildVegetationLOD(input, level, mesh), "No sampled sheet LOD");
        const auto &section = mesh.Sections.back();
        Check(section.MaterialSlot == 7 && section.IndexCount % 6 == 0 && section.IndexCount < previous &&
                  section.IndexCount > 0,
              "A sampled sheet was split, lost its slot or never switched levels");
        previous = section.IndexCount;
        double area = 0;
        std::set<unsigned> regions;
        for (unsigned i = 0; i < section.IndexCount; i += 6) {
            std::array<Vertex, 6> vertices;
            for (unsigned j = 0; j < 6; ++j) {
                Index index;
                std::memcpy(&index, mesh.Bytes.data() + mesh.IndexOffset + 4 * (section.FirstIndex + i + j), 4);
                Check(index < mesh.VertexCount, "Bad card index");
                auto &v = vertices[j];
                std::memcpy(&v, mesh.Bytes.data() + index * sizeof(Vertex), sizeof(Vertex));
                const auto first = source.Indices[original.FirstIndex + j];
                const auto &ref = source.Vertices[first];
                Check(!std::memcmp(&v.Normal, &ref.Normal, sizeof(Vertex) - offsetof(Vertex, Normal)),
                      "Card attribute payload changed");
            }
            const auto width = vertices[1].Position[0] - vertices[0].Position[0];
            const auto height = vertices[2].Position[1] - vertices[0].Position[1];
            Check(width > 0 && std::abs(width - height) < .001 && vertices[1].Position == vertices[3].Position &&
                      vertices[2].Position == vertices[5].Position,
                  "Card winding or adjacency lost");
            area += double(width) * height;
            regions.insert(unsigned(vertices[0].Position[0] / 220));
        }
        Check(regions.size() >= 10, "Sampling omitted spatial regions");
        Check(area > .9 * (original.IndexCount / 6) && area < 1.1 * (original.IndexCount / 6), "Sampled area drifted");
        if (input.Sections.size() > 1)
            Check(mesh.Sections.front().IndexCount < input.Sections.front().IndexCount,
                  "Tiny islands disabled connected surface simplification");
    }
}
}

int main() try {
    Geometry shape;
    shape.Tube(0);
    shape.Tube(1);
    shape.Cards(4);
    const auto original = shape.Mesh();
    MeshRenderData output;
    auto previous = original.IndexCount;
    for (unsigned level : {1u, 2u}) {
        Check(BuildVegetationLOD(original, level, output) && output.IndexCount < previous, "LOD did not simplify");
        CheckSurface(shape, output);
        previous = output.IndexCount;
        std::cout << "level=" << level << " triangles=" << previous / 3 << '\n';
    }
    const auto saved = output;
    const auto reject = [&](const MeshRenderData &input, unsigned level) {
        Check(!BuildVegetationLOD(input, level, output) && output.Bytes == saved.Bytes &&
                  output.VertexCount == saved.VertexCount && output.IndexCount == saved.IndexCount &&
                  output.Sections.size() == saved.Sections.size(),
              "Invalid or irreducible input changed the previous LOD");
    };
    reject(original, 0);
    reject(original, 3);
    auto bad = original;
    bad.Bytes.pop_back();
    reject(bad, 1);
    bad = original;
    bad.UVOffset = bad.VertexStride - 1;
    reject(bad, 2);
    bad = original;
    bad.Sections[0].IndexCount -= 1;
    reject(bad, 1);
    bad = original;
    std::memcpy(bad.Bytes.data() + bad.IndexOffset, &bad.VertexCount, 4);
    reject(bad, 2);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    bad = original;
    std::memcpy(bad.Bytes.data(), &nan, sizeof(nan));
    reject(bad, 1);
    CheckWholeFragments();
    Geometry cards;
    cards.Cards(1100);
    CheckCardSampling(cards);
    Geometry mixed;
    mixed.Tube(0);
    mixed.Tube(1);
    mixed.Cards(1100);
    CheckCardSampling(mixed);
    std::cout << "PASS continuous surface, seams, sections, cards and atomic fallback\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
}
