#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "TranslatedRenderChecks.h"
#include "DepthPrecisionShaders/GeneratedDepthLayers.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

using namespace GRuntime;
namespace {
constexpr char Guid[] = "ab099b49c5a4482382db146fc98b4243";
const ResourceReference WallMesh{Guid, 1}, OverlayMesh{Guid, 2};
const ResourceReference WallMaterial{Guid, 3}, OverlayMaterial{Guid, 4}, CustomOverlayMaterial{Guid, 5};
const ResourceReference LayerShader{Guid, 6};
const ResourceReference ProbeMesh{Guid, 7};
constexpr int Width = 1920, Height = 1080;
void Check(bool value, const std::string& why) {
    if (!value) {
        throw std::runtime_error(why);
    }
}
template <typename T> void Append(std::vector<std::uint8_t>& bytes, const T& value) {
    const auto* start = reinterpret_cast<const std::uint8_t*>(&value);
    bytes.insert(bytes.end(), start, start + sizeof(value));
}
template <std::size_t N>
void Code(ShaderProgramData& program, ShaderProgramFormat format, ShaderProgramPlatform platform,
          const unsigned char (&bytes)[N], const char* entry) {
    program.Codes.push_back({format, platform, entry, {bytes, bytes + N}});
}
// The eye is (-3,1,-8) relative to the target, with a 60 degree vertical FOV.
// Construct points on the target plane analytically, independent of Runtime's matrices.
Vector3d PixelOffset(double x, double y) {
    const Vector3d right = Vector3d{8, 0, -3} / std::sqrt(73.);
    const Vector3d up = Vector3d{3, 73, 8} / std::sqrt(73. * 74.);
    const double pixelSize = 2 * std::sqrt(74.) * std::tan(std::numbers::pi / 6) / Height;
    return (right * x - up * y) * pixelSize;
}
struct Provider final : IRuntimeResourceProvider {
    WorldPoint Origin{};
    float Gap = .002f;
    float OverlayAlpha = 1.f;
    bool WallLast = false;
    ShaderDepthCompare Compare = ShaderPassData{}.DepthCompare;
    std::uint64_t Revision = 1;
    std::uint64_t GetRevision() const override { return Revision; }
    bool LoadMesh(const ResourceReference& ref, MeshRenderData& data, std::string&) override {
        data = {};
        if (ref == ProbeMesh) {
            for (auto p : {PixelOffset(-16, -16), PixelOffset(16, -16), PixelOffset(16, 16), PixelOffset(-16, 16)}) {
                Append(data.Bytes, Vector3{float(p.X), float(p.Y), float(p.Z)});
                Append(data.Bytes, Vector3{0, 0, -1});
            }
            data.VertexCount = 4;
            data.VertexStride = 24;
            data.IndexOffset = data.Bytes.size();
            data.IndexCount = 6;
            for (std::uint32_t index : {0u, 1u, 2u, 0u, 2u, 3u}) Append(data.Bytes, index);
            data.Sections = {{0, 6, 0}};
            data.LocalBounds = {{0, 0, 0}, {.25f, .25f, .25f}};
            return true;
        }
        // The top and bottom halves straddle an opaque wall by two millimetres.
        // Both depth outcomes are visible within each instance.
        const float gap = Gap;
        for (int half = 0; half < 2; ++half) {
            const float y = half ? 0.f : -1.f;
            const float z = ref == WallMesh ? 0.f : (half ? -gap : gap);
            const std::array<Vector3, 4> corners{
                {{-.9f, y, z}, {.9f, y, z}, {.9f, y + 1, z}, {-.9f, y + 1, z}}};
            for (auto position : corners) {
                Append(data.Bytes, position);
                Append(data.Bytes, Vector3{0, 0, -1});
            }
        }
        data.VertexCount = 8;
        data.VertexStride = 24;
        data.IndexOffset = data.Bytes.size();
        data.IndexCount = 12;
        for (std::uint32_t index : {0u, 2u, 1u, 0u, 3u, 2u, 4u, 6u, 5u, 4u, 7u, 6u}) {
            Append(data.Bytes, index);
        }
        data.Sections = {{0, 12, 0}};
        data.LocalBounds = {{0, 0, 0}, {.9f, 1, gap}};
        return true;
    }
    bool LoadTexture(const ResourceReference&, TextureRenderData&, std::string&) override { return false; }
    bool LoadMaterial(const ResourceReference& ref, MaterialRenderData& data, std::string&) override {
        data = {};
        data.DoubleSided = true;
        data.EnableGPUInstancing = true;
        data.BaseColor = ref == WallMaterial ? Color{1, 0, 0, 1} : Color{0, 1, 0, 1};
        if (WallLast && ref == WallMaterial) data.SortingPriority = 2;
        if (ref == CustomOverlayMaterial) {
            data.Shader = LayerShader;
            data.SortingPriority = 1;
            MaterialPropertyData expected;
            expected.Name = "Origin";
            expected.Type = ShaderValueType::Float4;
            expected.Numbers[0] = Origin.X;
            expected.Numbers[1] = Origin.Y;
            expected.Numbers[2] = Origin.Z;
            expected.Numbers[3] = OverlayAlpha;
            data.Properties.push_back(expected);
        }
        return true;
    }
    bool LoadShader(const ResourceReference&, ShaderRenderData& data, std::string&) override {
        data = {};
        data.Name = "Depth precision";
        ShaderPassData pass;
        pass.Cull = ShaderCullMode::Off;
        pass.Blend = ShaderBlendMode::Alpha;
        pass.DepthWrite = false;
        pass.DepthCompare = Compare;
        pass.Vertex.Uniforms = {{0, 256u, ShaderUniformSource::Draw, {}}};
        pass.Fragment.Uniforms = {
            {0, 64, ShaderUniformSource::Frame, {}},
            {1, 16, ShaderUniformSource::Material, {{"Origin", ShaderValueType::Float4, 0}}}};
#define ADD(ENTRY, PROGRAM)                                                                                  \
    Code(PROGRAM, ShaderProgramFormat::SPIRV, ShaderProgramPlatform::Vulkan, EmbeddedShaders::ENTRY##SPIRV,  \
         EmbeddedShaders::ENTRY##SPIRVEntry);                                                                \
    Code(PROGRAM, ShaderProgramFormat::MSL, ShaderProgramPlatform::Apple, EmbeddedShaders::ENTRY##MSL,       \
         EmbeddedShaders::ENTRY##MSLEntry);                                                                  \
    Code(PROGRAM, ShaderProgramFormat::DXIL, ShaderProgramPlatform::Direct3D12,                              \
         EmbeddedShaders::ENTRY##DXIL, EmbeddedShaders::ENTRY##DXILEntry)
        ADD(LayerVertex, pass.Vertex);
        ADD(LayerFragment, pass.Fragment);
#undef ADD
        data.Passes.push_back(std::move(pass));
        return true;
    }
};

std::vector<std::uint8_t> Render(IGRuntime& runtime, IRuntimeViewport& viewport, Provider& provider,
                                 WorldPoint origin, bool batch, bool custom) {
    provider.Origin = origin;
    ++provider.Revision;
    auto* scene = runtime.CreateScene("Thin layers");
    Check(scene, "Create scene");
    for (float x : {-1.2f, 1.2f}) {
        for (bool overlay : {false, true}) {
            auto* node = scene->CreateGameObject(overlay ? "Overlay" : "Wall", nullptr);
            Check(node, "Create layer");
            node->GetTransform()->SetLocalPosition((origin - WorldPoint{}) + Vector3d{x, 0, 0});
            auto* mesh = node->AddComponent<IMeshComponent>();
            auto* renderer = node->AddComponent<IMeshRendererComponent>();
            Check(mesh && renderer, "Create render components");
            mesh->SetMesh(overlay ? OverlayMesh : WallMesh);
            const auto& overlayMaterial = custom ? CustomOverlayMaterial : OverlayMaterial;
            Check(renderer->SetMaterials({overlay ? overlayMaterial : WallMaterial}), "Assign layer material");
        }
    }
    RenderView view;
    view.Scene = scene;
    view.DrawGrid = false;
    view.ClearColor = {0, 0, 0, 1};
    view.EnableGPUInstancing = batch;
    view.Camera.Position = origin + Vector3{-3, 1, -8};
    Check(TryMakeLookAt(view.Camera.Position, origin, {0, 1, 0}, view.Camera.View), "Look at layers");
    view.Camera.Projection.NearPlane = .05f;
    view.Camera.Projection.FarPlane = 10000;
    if (!viewport.Render(view)) {
        throw std::runtime_error(viewport.GetLastError());
    }
    auto& stats = viewport.GetStatistics();
    Check(stats.InstancedDrawCalls == (batch ? (custom ? 1u : 2u) : 0u),
          "Unexpected number of instance batches");
    std::vector<std::uint8_t> pixels;
    std::string error;
    Check(viewport.ReadPixels(pixels, error), error);
    Check(pixels.size() == Width * Height * 4, "Incomplete readback");
    Check(runtime.DestroyScene(scene), "Destroy test scene");
    return pixels;
}
enum class Surface { Background, Wall, Overlay, InvalidWorld };

Surface Classify(const std::vector<std::uint8_t>& pixels, int index) {
    const int r = pixels[index * 4], g = pixels[index * 4 + 1], b = pixels[index * 4 + 2];
    if (r > g + 30 && r > b + 30) {
        return Surface::Wall;
    }
    if (g > r + 30 && g > b + 30) {
        return Surface::Overlay;
    }
    if (b > r + 30 && b > g + 30) {
        return Surface::InvalidWorld;
    }
    return Surface::Background;
}

// With forward D32 these layers quantize to the same value at 1 km. The
// visible halves must stay unchanged when we reverse the submission order.
void CheckDistantLayers(IGRuntime& runtime, IRuntimeViewport& viewport, Provider& provider,
                        CameraProjection projection, bool wallLast) {
    provider.WallLast = wallLast;
    provider.Gap = .002f;
    ++provider.Revision;
    auto* scene = runtime.CreateScene("Distant depth layers");
    Check(scene, "Create distant scene");
    const WorldPoint origin{100000.0005, -100000.0005, 100000.0005};
    for (bool overlay : {false, true}) {
        auto* node = scene->CreateGameObject(overlay ? "Split surface" : "Wall", nullptr);
        Check(node, "Create distant layer");
        node->GetTransform()->SetLocalPosition(origin - WorldPoint{});
        node->GetTransform()->SetLocalScale({640, 450, 1});
        auto* mesh = node->AddComponent<IMeshComponent>();
        auto* renderer = node->AddComponent<IMeshRendererComponent>();
        Check(mesh && renderer, "Distant render components");
        mesh->SetMesh(overlay ? OverlayMesh : WallMesh);
        Check(renderer->SetMaterials({overlay ? OverlayMaterial : WallMaterial}), "Distant material");
    }
    RenderView view;
    view.Scene = scene;
    view.DrawGrid = false;
    view.Camera.Position = origin - Vector3d{0, 0, 1000};
    Check(TryMakeLookAt(view.Camera.Position, origin, {0, 1, 0}, view.Camera.View), "Distant camera");
    auto& lens = view.Camera.Projection;
    lens.Projection = projection;
    lens.OrthographicHeight = 1100;
    lens.NearPlane = .1f;
    lens.FarPlane = 10000;
    if (!viewport.Render(view)) throw std::runtime_error(viewport.GetLastError());
    RenderedCamera camera;
    Check(viewport.GetRenderedCamera(camera) && viewport.GetStatistics().DrawCalls == 2, "Missing distant draws");
    const bool perspective = projection == CameraProjection::Perspective;
    const auto clip = camera.RelativeViewProjection * Vector4{0, 0, 1000, 1};
    const double expected = (10000. - 1000.) / (10000. - .1) * (perspective ? .1 / 1000. : 1.);
    std::vector<std::uint8_t> pixels;
    std::string error;
    Check(viewport.ReadPixels(pixels, error), error);
    Check(pixels.size() == Width * Height * 4, "Wrong depth probe extent");
    const std::string label = std::string("distant-") + (perspective ? "perspective" : "ortho") +
                              (wallLast ? "-wall-last" : "-wall-first");
    Test::CapturePrecisionFrame(label, pixels);
    unsigned errors = 0;
    for (int y = 120; y < 360; ++y) for (int x = Width / 2 - 400; x < Width / 2 + 400; ++x) {
        errors += Classify(pixels, (Height / 2 - y) * Width + x) != Surface::Overlay;
        errors += Classify(pixels, (Height / 2 + y) * Width + x) != Surface::Wall;
    }
    std::cout << label << " distance_m=1000 gap_mm=2 depth=" << clip.Z / clip.W
              << " interior=384000 wrong=" << errors << '\n';
    Check(errors == 0, label + " changed depth ordering at 1 km");
    Check(std::fabs(clip.Z / clip.W - expected) < 1e-7, "Wrong submitted camera depth");
    Check(runtime.DestroyScene(scene), "Destroy distant scene");
}

void CheckDepthComparisons(IGRuntime& runtime, IRuntimeViewport& viewport, Provider& provider) {
    using Op = ShaderDepthCompare;
    struct Case { Op Compare; bool Nearer, Equal, Farther; };
    provider.WallLast = false;
    provider.OverlayAlpha = .75f;
    // Measure the shaded Preview wall independently. It is darker than its
    // authored red tint and still contributes 25% behind a passing layer.
    provider.Compare = Op::Never;
    const auto wall = Render(runtime, viewport, provider, {}, false, true);
    for (auto test : {Case{Op::Never, false, false, false}, Case{Op::Always, true, true, true},
                      Case{Op::Less, true, false, false}, Case{Op::Greater, false, false, true},
                      Case{Op::LessEqual, true, true, false}, Case{Op::GreaterEqual, false, true, true},
                      Case{Op::Equal, false, true, false}, Case{Op::NotEqual, true, false, true}}) {
        provider.Compare = test.Compare;
        for (bool equal : {false, true}) {
            provider.Gap = equal ? 0.f : .002f;
            const auto pixels = Render(runtime, viewport, provider, {}, false, true);
            for (bool top : {false, true}) {
                const bool overlay = equal ? test.Equal : top ? test.Nearer : test.Farther;
                const int y = Height / 2 + (top ? -48 : 48);
                for (int x : {Width / 2 - 120, Width / 2 + 120}) {
                    const int index = y * Width + x;
                    Check(Classify(pixels, index) == (overlay ? Surface::Overlay : Surface::Wall),
                          "Custom depth semantics changed for comparison " + std::to_string(int(test.Compare)));
                    if (overlay) {
                        const auto* rgb = pixels.data() + index * 4;
                        const float red = wall[index * 4] * (1 - provider.OverlayAlpha);
                        Check(red > 0 && std::fabs(rgb[0] - red) <= 2 &&
                              std::fabs(rgb[1] - 255 * provider.OverlayAlpha) <= 2,
                            "Incorrect transparent blend, op=" +
                            std::to_string(int(test.Compare)) + " RGB=" + std::to_string(rgb[0]) + "," +
                            std::to_string(rgb[1]) + "," + std::to_string(rgb[2]));
                    }
                }
            }
        }
    }
    std::cout << "Custom transparent passes verified all 8 depth comparisons at nearer/equal/farther depths\n";
}

// Move each corner across a known pixel centre by +/-0.04 px. A shift smaller
// than one pixel can otherwise go unnoticed, even for identical silhouettes.
void CheckProjectedCorners(IGRuntime& runtime, IRuntimeViewport& viewport, Provider& provider,
                           WorldPoint origin, bool batch, bool custom) {
    provider.Origin = origin;
    ++provider.Revision;
    auto* scene = runtime.CreateScene("Projection probes");
    Check(scene, "Create projection scene");
    std::array<ITransformComponent*, 2> transforms{};
    for (auto& transform : transforms) {
        auto* node = scene->CreateGameObject("Probe", nullptr);
        Check(node, "Create probe");
        transform = node->GetTransform();
        auto* mesh = node->AddComponent<IMeshComponent>();
        auto* renderer = node->AddComponent<IMeshRendererComponent>();
        Check(mesh && renderer, "Probe components");
        mesh->SetMesh(ProbeMesh);
        Check(renderer->SetMaterials({custom ? CustomOverlayMaterial : OverlayMaterial}), "Probe material");
    }
    RenderView view;
    view.Scene = scene;
    view.DrawGrid = false;
    view.ClearColor = {0, 0, 0, 1};
    view.EnableGPUInstancing = batch;
    view.Camera.Position = origin + Vector3d{-3, 1, -8};
    view.Camera.Projection.VerticalFovRadians = float(std::numbers::pi / 3);
    view.Camera.Projection.NearPlane = .05f;
    view.Camera.Projection.FarPlane = 10000;
    Check(TryMakeLookAt(view.Camera.Position, origin, {0, 1, 0}, view.Camera.View), "Probe camera");
    constexpr int centers[] = {-64, 64};
    double maxError = 0;
    for (double shift : {-.04, .04}) {
        for (int i = 0; i < 2; ++i) {
            const auto offset = PixelOffset(centers[i] + .5 + shift, .5 + shift);
            transforms[i]->SetLocalPosition((origin - WorldPoint{}) + offset);
        }
        if (!viewport.Render(view)) throw std::runtime_error(viewport.GetLastError());
        Check(viewport.GetStatistics().InstancedDrawCalls == (batch ? 1u : 0u), "Wrong probe batch count");
        RenderedCamera camera;
        Check(viewport.GetRenderedCamera(camera), "Probe has no rendered camera");
        std::vector<std::uint8_t> pixels;
        std::string error;
        Check(viewport.ReadPixels(pixels, error), error);
        Check(pixels.size() == Width * Height * 4, "Wrong probe extent");
        const std::string label = std::string("corners-") + (custom ? "custom" : batch ? "instanced" : "single") +
                                  "-" + std::to_string(std::lround(origin.X)) + (shift < 0 ? "-minus" : "-plus");
        Test::CapturePrecisionFrame(label, pixels);
        for (int center : centers) {
            const int cx = Width / 2 + center, cy = Height / 2;
            for (int dx : {-16, 16}) for (int dy : {-16, 16}) {
                const auto p = origin + PixelOffset(center + .5 + shift + dx, .5 + shift + dy);
                const auto q = p - camera.Camera.Position;
                const auto absolute = camera.ViewProjection * Vector4d{p.X, p.Y, p.Z, 1};
                const auto relative = camera.RelativeViewProjection * Vector4{float(q.X), float(q.Y), float(q.Z), 1};
                for (auto clip : {absolute, Vector4d(relative)}) {
                    const double x = (1 + clip.X / clip.W) * Width / 2;
                    const double y = (1 - clip.Y / clip.W) * Height / 2;
                    const double delta = std::hypot(x - (cx + dx + .5 + shift), y - (cy + dy + .5 + shift));
                    Check(delta <= .1, "Rendered vertex projection error exceeds 0.1 px");
                    maxError = std::max(maxError, delta);
                }
            }
            const int first = -16 + int(shift > 0);
            for (int y = -17; y <= 17; ++y) for (int x = -17; x <= 17; ++x) {
                const bool covered = x >= first && x < first + 32 && y >= first && y < first + 32;
                const auto actual = Classify(pixels, (cy + y) * Width + cx + x);
                if (actual != (covered ? Surface::Overlay : Surface::Background)) {
                    throw std::runtime_error(label + " GPU subpixel probe mismatch at " +
                                             std::to_string(cx + x) + "," + std::to_string(cy + y));
                }
            }
        }
    }
    std::cout << "corner_probe shift_x=" << origin.X << " custom=" << custom << " batch=" << batch
              << " vertices=16 camera_max_px=" << maxError << " gpu_bracket_px=0.04\n";
    Check(runtime.DestroyScene(scene), "Destroy projection probes");
}

// Erode silhouettes and the step between halves by one pixel before comparing depth outcomes.
bool IsInterior(const std::vector<std::uint8_t>& reference, int index, Surface expected) {
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (Classify(reference, index + dy * Width + dx) != expected) {
                return false;
            }
        }
    }
    return true;
}
// Rasterized silhouette centroids additionally detect subpixel translation errors
// that the eroded depth/ID checks intentionally exclude.
std::array<double,2> Centroid(const std::vector<std::uint8_t>& pixels) {
    std::int64_t xSum=0,ySum=0,count=0;
    for(int y=0;y<Height;++y)for(int x=0;x<Width;++x) {
        if(Classify(pixels,y*Width+x)==Surface::Background)continue;
        xSum+=x;
        ySum+=y;
        ++count;
    }
    Check(count>0,"Precision fixture drew no geometry");
    return {double(xSum)/count,double(ySum)/count};
}
} // namespace
int main(int argc, char** argv) {
    try {
        const bool depthChecks = argc == 3 && std::string(argv[2]) == "--depth-comparisons";
        Check(argc == 2 || depthChecks, "Pass Runtime binary directory [--depth-comparisons]");
        Provider provider;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime), "Load Runtime");
        std::string error;
        std::unique_ptr<IRuntimeViewport> viewport(
            runtime->CreateOffscreenRenderer(Width, Height, &provider, error));
        if (!viewport) {
            std::cout << "SKIP: " << error << '\n';
            return 77;
        }
        if (depthChecks) {
            for (auto lens : {CameraProjection::Perspective, CameraProjection::Orthographic})
                for (bool wallLast : {true, false}) CheckDistantLayers(*runtime, *viewport, provider, lens, wallLast);
            CheckDepthComparisons(*runtime, *viewport, provider);
            return 0;
        }
        bool good = true;
        for (WorldPoint origin : {WorldPoint{}, WorldPoint{-10000.0005, 0, 0},
                                  WorldPoint{100000.0005, -100000.0005, 100000.0005}}) {
            CheckProjectedCorners(*runtime, *viewport, provider, origin, false, false);
            CheckProjectedCorners(*runtime, *viewport, provider, origin, true, false);
            CheckProjectedCorners(*runtime, *viewport, provider, origin, false, true);
        }
        struct Case {
            bool Custom;
            bool Batched;
            float Gap = .002f;
        };
        for (auto [custom, batch, gap] :
             {Case{false, false}, Case{false, true}, Case{true, false}, Case{true, true}, Case{true, false, .4f}}) {
            provider.Gap = gap;
            auto reference = Render(*runtime, *viewport, provider, {}, batch, custom);
            const std::string fixture=std::string(custom?"custom":"builtin")+(batch?"-instanced":"-single")+
                "-"+std::to_string(std::lround(gap*1000))+"mm";
            Test::CapturePrecisionFrame(fixture+"-0",reference);
            for (const WorldPoint shift : {WorldPoint{1438,390,1658},WorldPoint{9000,2700,11000},
                                           WorldPoint{-10000.0005,0,0},WorldPoint{100000.0005,-100000.0005,100000.0005}}) {
                auto moved = Render(*runtime, *viewport, provider, shift, batch, custom);
                Test::CapturePrecisionFrame(fixture+"-"+std::to_string(std::lround(shift.X)),moved);
                const auto baselineCenter=Centroid(reference),movedCenter=Centroid(moved);
                const double centroidError=std::hypot(movedCenter[0]-baselineCenter[0],movedCenter[1]-baselineCenter[1]);
                Check(centroidError<=.1,"Projected silhouette moved by more than 0.1 pixels");
                int front = 0, back = 0, errors = 0, wrongWorld = 0;
                std::int64_t overlayRowSum = 0, wallRowSum = 0;
                for (int y = 1; y < Height - 1; ++y) {
                    for (int x = 1; x < Width - 1; ++x) {
                        const int index = y * Width + x;
                        const Surface expected = Classify(reference, index);
                        if (expected != Surface::Wall && expected != Surface::Overlay) {
                            continue;
                        }
                        if (!IsInterior(reference, index, expected)) {
                            continue;
                        }
                        if (expected == Surface::Overlay) {
                            ++front;
                            overlayRowSum += y;
                        } else {
                            ++back;
                            wallRowSum += y;
                        }
                        const Surface actual = Classify(moved, index);
                        errors += actual != expected;
                        wrongWorld += actual == Surface::InvalidWorld;
                    }
                }
                std::cout << "custom=" << custom << " instancing=" << batch << " gap_m=" << gap
                          << " centroid_px=" << centroidError << " shiftX=" << shift.X << " front=" << front << " back=" << back
                          << " wrongDepthOrColour=" << errors << " wrongWorld=" << wrongWorld << '\n';
                // The upper (closer) half must show the overlay, the lower half the wall.
                good &= front > 200 && back > 200 && overlayRowSum * back < wallRowSum * front &&
                        errors == 0 && wrongWorld == 0;
            }
        }
        Check(good, "Moving the same overlay and wall far from the origin changed interior depth ordering or "
                    "absolute world inputs");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
