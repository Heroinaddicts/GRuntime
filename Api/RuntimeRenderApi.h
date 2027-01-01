#pragma once
#include "GRuntimeApi.h"
#include "Math/WorldMath.h"
#include "RuntimeResourceApi.h"
#include <memory>
#include <span>

namespace GRuntime {

// Native window identity only; ownership remains with the platform/Qt host.
// Cocoa: NSView*, Win32: HWND, X11: Window, SDL: borrowed SDL_Window*.
// An SDL host and GRHI must share the same SDL library instance.
enum class NativeWindowSystem : std::uint8_t { Cocoa, Win32, X11, Wayland, SDL };
struct NativeWindow {
    NativeWindowSystem System = NativeWindowSystem::Cocoa;
    std::uintptr_t Handle = 0;
    std::uintptr_t Display = 0;
};

// Swapchain policy only. RenderView::WaitForSurface controls frame acquisition separately.
enum class PresentationMode : std::uint8_t { VSync, Mailbox, Immediate, Unavailable = 255 };

// Optional extension borrowed via dynamic_cast from IRuntimeViewport. Call on the
// window thread between frames, outside Runtime callbacks. New windows use VSync.
class IPresentationControl {
public:
    virtual ~IPresentationControl() = default;
    virtual bool SupportsPresentationMode(PresentationMode mode) const = 0;
    // Offscreen or unavailable surfaces return Unavailable and support no modes.
    virtual PresentationMode GetPresentationMode() const = 0;
    // Unsupported requests fail with an error. The caller chooses any fallback.
    virtual bool SetPresentationMode(PresentationMode mode, std::string& error) = 0;
};

struct RenderCamera {
    Mat4d View; // Absolute world-to-view matrix.
    // Renderer 按实际渲染目标像素宽高计算投影矩阵。
    CameraSettings Projection;
    WorldPoint Position;
};

// 世界坐标调试几何；不进入场景、不生成 Component，也不参与场景保存。
// 不检测深度的几何最后绘制，适用于始终可见的编辑工具。
struct DebugLine {
    WorldPoint From, To;
    Color Tint;
    bool DepthTest = false;
};
struct DebugTriangle {
    WorldPoint A, B, C;
    Color Tint;
    bool DepthTest = false;
};
struct DebugDrawList {
    std::vector<DebugLine> Lines;
    std::vector<DebugTriangle> Triangles;
};

struct UIDebugTriangle {
    Vector2 A, B, C;
    Color Tint;
};
struct UIDebugDrawList {
    std::vector<UIDebugTriangle> Triangles;
};

// 宿主视图选项，不进入场景/Prefab，不启动或推进物理模拟。
struct ColliderDebugOptions {
    std::uint64_t SelectedObjectID = 0;
    bool DrawAll = false;
    bool IncludeChildren = true;
    bool DepthTest = false;
};

// A view can temporarily draw a static MeshRenderer using different geometry.
// The node's transform and visibility still apply. Its material slots and
// the preview mesh's TerrainMaterials resolve just like a published mesh.
struct RenderMeshPreview {
    std::uint64_t ObjectID = 0;
    std::uint64_t Revision = 0;
    std::shared_ptr<const MeshRenderData> Mesh;
};

enum class ClusterDebugView { None, LightCount, DepthSlice, HiZ, SceneDepth, Tile, LightBudget, ShadowAtlas, Overdraw };

struct RenderView {
    IScene* Scene = nullptr;
    RenderCamera Camera;
    bool DrawGrid = true;
    Color ClearColor{0.09f, 0.10f, 0.12f, 1.0f};
    // 仅在 Render 调用期间借用；最多 1,048,576 个调试顶点。
    const DebugDrawList* DebugDraw = nullptr;
    // false：跳过 3D 场景、相机、网格及调试几何。可与 DrawUI 一起使用。
    bool DrawScene = true;
    // Runtime 自动归组；关闭可用于逐对象绘制对照，不改变资源或场景数据。
    // 材质也必须允许实例化，且 Shader/绘制顺序满足合批条件。
    bool EnableGPUInstancing = true;
    // 交互宿主可在呈现队列繁忙时跳过本帧，并在下一个宿主帧重试。
    bool WaitForSurface = true;
    // 宿主可在镜头导航或视口缩放期间复用上次成功提交的阴影图及其采样坐标。
    // 场景、光源和投影设置须匹配。分层时，动态投影物移动会更新动态层。
    // 旧图覆盖外的区域可能暂时无阴影。
    // 交互结束后以 false 提交一帧，按当前镜头和宽高比更新阴影。
    bool ReuseShadowsWhileNavigating = false;
    // Optional object subtree being transformed interactively in this view.
    // Its shadows update separately. Pass zero when the interaction ends.
    std::uint64_t TransformPreviewObjectID = 0;
    // Draws screen-space Canvas content over the view. Requires a live Scene,
    // including when DrawScene is false and the scene has no active camera.
    bool DrawUI = false;
    // With DrawUI, frame the selected object's screen Canvas inside the view
    // and show its bounds. Zero uses the full-target gameplay layout.
    std::uint64_t UIPreviewObjectID = 0;
    // Game render-target size for the Canvas preview aspect. Zero uses the
    // selected Canvas reference resolution instead.
    Vector2 UIScreenPreviewLayoutSize;
    // Optional host overlay drawn after UI. Borrowed only during Render.
    // Coordinates are render-target pixels with a top-left origin.
    const UIDebugDrawList* UIScreenDebugDraw = nullptr;
    // Read eligible 3D material textures ahead of visibility and upload across frames.
    bool EnableTexturePrefetch = false;
    bool EnableBakedIndirectLighting = true; // Disable for a fresh indirect-light capture.
    // Explicit offscreen capture of linear scene color, before exposure, tone
    // mapping and overlays. Uses native resolution independent of project SSAA.
    // Ordinary viewports do not retain a readable image.
    bool CaptureLinearColor = false;
    StaticFlags RequiredStaticFlags = StaticFlags::None; // A mesh must carry all bits.

    // Host caps for the authored scene budget. Either zero disables the pass.
    std::uint32_t MaxSpotShadowLights = 4;
    std::uint32_t MaxSpotShadowResolution = 4096;
    bool EnablePlanarReflections = true; // The scene and a visible Lit material must also opt in.
    // Export/bake tools can capture the scene without feeding probes back into the capture.
    bool EnableReflectionProbes = true;
    // Borrowed during Render. Geometry is cached per renderer and revision.
    std::span<const RenderMeshPreview> MeshPreviews;
    ClusterDebugView ClusterDebug = ClusterDebugView::None;
    std::uint32_t DebugHiZLevel = 0; // Zero selects the first 2x2 reduction. Clamped to the last level.
};

struct SceneRaycastHit {
    std::uint64_t ObjectID = 0;
    double Distance = 0; // 世界单位；传入 Direction 会归一化。
    WorldPoint Position;
    Vector3 Normal; // 世界三角形几何法线，保留镜像变换后的绕序。
    std::uint32_t TriangleIndex = 0;
    std::uint32_t SectionIndex = 0; // Mesh section index.
    std::uint32_t PartIndex = 0; // Vegetation prototype part index.
    std::uint64_t InstanceID = 0; // Stable vegetation ID within ObjectID, zero for a regular mesh.
};

struct RenderedCamera {
    RenderCamera Camera;
    Mat4d ViewProjection; // Absolute world to canonical clip. NDC depth is 1 at near and 0 at far.
    std::uint32_t Width = 0, Height = 0; // 实际目标像素，不是宿主逻辑尺寸。
    std::uint64_t SceneID = 0;
    Mat4 RelativeViewProjection; // Input coordinates relative to Camera.Position.
};

struct RenderStatistics {
    std::uint32_t DrawCalls = 0;
    std::uint32_t Triangles = 0;
    std::uint32_t VisibleObjects = 0;
    std::uint32_t SkippedObjects = 0;
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    // Instances counts mesh sections (an object with two sections counts twice).
    std::uint32_t InstancedDrawCalls = 0;
    std::uint32_t InstancedInstances = 0;
    std::uint32_t SavedDrawCalls = 0;
    std::uint32_t InstanceBufferUploads = 0;
    std::uint64_t ResidentInstanceBytes = 0;
    // CPU scene/light snapshots rebuilt this frame (unchanged scenes use zero).
    std::uint32_t SceneSnapshotRebuilds = 0;
    std::uint32_t LightSnapshotRebuilds = 0;
    // Additional depth-only work, separate from visible color draw statistics.
    std::uint32_t ShadowDrawCalls = 0;
    std::uint32_t ShadowMapUpdates = 0;
    std::uint32_t ShadowCascadeCount = 0;
    // A successfully drawn visible user Shader consumes GameSproutFrame.
    // Hosts can use this result when the user enables material animation preview.
    bool RequiresContinuousRendering = false;
    // These counters are populated when using authored or interactive shadow layers.
    // ShadowMapUpdates and ShadowDrawCalls sum both layers in that mode.
    bool LayeredShadows = false;
    std::uint32_t StaticShadowMapUpdates = 0;
    std::uint32_t DynamicShadowMapUpdates = 0;
    std::uint32_t StaticShadowDrawCalls = 0;
    std::uint32_t DynamicShadowDrawCalls = 0;
    std::uint32_t UIDrawCalls = 0;
    std::uint32_t UITriangles = 0;
    // Number of static atlas tiles touched, including partial repairs.
    std::uint32_t StaticShadowCascadesUpdated = 0;
    std::uint64_t InstanceTransformUploadBytes = 0;
    std::uint64_t InstanceVisibilityUploadBytes = 0;
    // Hosts rendering on demand should request another frame while pending.
    bool TexturePrefetchPending = false;
    std::uint32_t PrefetchedTextures = 0;
    std::uint64_t PrefetchUploadBytes = 0;
    std::uint32_t SpotShadowLights = 0;
    std::uint32_t SpotShadowTilesUpdated = 0;
    std::uint32_t SpotShadowDrawCalls = 0;
    std::uint32_t PlanarReflectionDrawCalls = 0;
    std::uint32_t PlanarReflectionWidth = 0, PlanarReflectionHeight = 0;
    std::uint32_t ReflectionProbeDrawCalls = 0; // Color batches using a local cubemap.
    std::uint64_t InstanceSkinPaletteUploadBytes = 0;
    std::uint32_t SkinnedInstancedDrawCalls = 0, SkinnedInstancedInstances = 0;
    // Unique plants contributing a visible main-camera color section.
    // Multiple prefab parts and material sections count once per plant.
    std::uint32_t VisibleVegetationInstances = 0;
    // Main view only. Color draw counts exclude the separate depth pass.
    std::uint32_t LocalLightCount = 0, ClusterTilesX = 0, ClusterTilesY = 0, ClusterDepthSlices = 0;
    // Derived reductions only. The full-resolution prepass D32 is the source.
    std::uint32_t HiZLevels = 0, ClusterDispatches = 0, DepthPrepassDrawCalls = 0;
    std::uint64_t ClusterMaskBytes = 0;
    ClusterDebugView AppliedClusterDebug = ClusterDebugView::None;
    // LocalLightCount counts the active scene lights before view culling.
    std::uint32_t ClusterLightCount = 0; // Local lights submitted to this view's GPU grid.
    std::uint64_t ClusterLightUploadBytes = 0; // Includes the light table header. Zero without upload.
    // Deformed shapes requested by the view, including shadow-only geometry.
    std::uint32_t MorphActiveChannels = 0, MorphDirtyInstances = 0, MorphUniqueShapes = 0;
    std::uint32_t MorphDispatches = 0, MorphCacheHits = 0, MorphBatchSplits = 0;
    std::uint64_t MorphVertices = 0, MorphWeightUploadBytes = 0, MorphSourceUploadBytes = 0;
    std::uint64_t MorphOutputBytes = 0, MorphPeakOutputBytes = 0;
    std::uint64_t MorphResolveNanoseconds = 0, InstanceColorUploadBytes = 0;
    std::uint32_t InstanceColorBatches = 0, MaterialTextureSplits = 0, MaterialParameterSplits = 0, MaterialShaderSplits = 0;
    // Surface evaluation occurs in bind space before the follower's skin.
    // OutputBytes counts distinct outputs used this frame, not in-flight copies.
    std::uint32_t SurfaceDispatches = 0, SurfaceCacheHits = 0;
    std::uint64_t SurfaceVertices = 0, SurfaceBindingUploadBytes = 0, SurfaceOutputBytes = 0;
};

enum class GpuTimingState { Disabled, Unsupported, Pending, Ready, Failed };

// Segments counts measured native pass segments. A zero duration is valid
// when Segments is nonzero. Unmarked work and presentation are not included.
struct GpuPassTiming {
    std::uint64_t Nanoseconds = 0;
    std::uint32_t Segments = 0;
};
struct GpuFrameTiming {
    std::uint64_t SampleId = 0; // Monotonic within this viewport, not a CPU frame number.
    std::uint32_t Width = 0, Height = 0; // Output extent of the measured submission.
    GpuPassTiming DirectionalShadow, SpotShadow, DepthPrepass, HiZ, LightCulling;
    GpuPassTiming Forward, Reflection, Display, Diagnostics, Morph;
};

// Optional viewport extension, discovered by dynamic_cast. Owner thread
// only, outside Render and Runtime callbacks. Disabled by default. Disabling
// discards pending queries and the last sample. Sampling never waits for GPU.
class GRUNTIME_PUBLIC_TYPE IRuntimeGpuTiming {
public:
    virtual ~IRuntimeGpuTiming() = default;
    virtual void SetGpuTimingEnabled(bool enabled) = 0;
    // Ready returns the most recent completed submission, possibly older than
    // the displayed image. All other states clear out. Safe after the last draw.
    virtual GpuTimingState PollGpuTiming(GpuFrameTiming& out) = 0;
};

class GRUNTIME_PUBLIC_TYPE IRuntimeRenderer {
public:
    virtual ~IRuntimeRenderer() = default;
    // 不推进游戏逻辑，不改变 Scene/MainCamera 或节点；不可在 Runtime 回调中调用。
    // 目标暂时不可用（最小化等）成功跳过；GetStatistics().Width/Height 为零。
    virtual bool Render(const RenderView& view) = 0;
    virtual const std::string& GetLastError() const = 0;
    virtual const RenderStatistics& GetStatistics() const = 0;
    // 最近成功提交帧；Render 失败/目标不可用后返回 false 并清空输出。
    virtual bool GetRenderedCamera(RenderedCamera& camera) const = 0;
    // 以下查询均在宿主线程执行，禁止在 Runtime/provider 回调或 Render 内重入。
    // 蒙皮对象使用当前已求值姿态；Render 和查询均不推进动画时间。
    // 精确、双面的最近 Mesh 三角形拾取；跳过非激活/不可见/缺失资源及奇异变换。
    // 无命中返回 false 且输出清空；非法参数也返回 false，GetLastError 给出原因。
    // cullingMask 根据每个对象的 Layer 筛选可拾取的 Mesh。
    virtual bool Raycast(IScene* scene, const WorldRay& worldRay, SceneRaycastHit& hit,
                         std::uint32_t cullingMask = ~0u) = 0;
    // 从Mesh引用顶点（蒙皮对象为当前变形顶点）的本地AABB变换得到保守世界AABB；其中心=M*localCenter。
    // 可用于聚焦非激活/不可见对象；旋转时操作中心不因重新拟合世界顶点而漂移。
    virtual bool GetWorldBounds(IScene* scene, std::uint64_t objectID, WorldBounds& bounds) = 0;
    // 追加所选对象的精确 Mesh 边线；边按索引去重。失败不修改已有列表。
    virtual bool AppendSelectionOutline(IScene* scene, std::uint64_t objectID, DebugDrawList& draw,
        const Color& tint = Color{1.0f, 0.65f, 0.05f, 1.0f}, bool depthTest = false) = 0;
    // 追加真实碰撞形状边线，Mesh 使用静态绑定几何/烹制后的凸包，不随蒙皮变形。
    // 默认只画所选对象及子树；无选中且 DrawAll=false 时不画。
    // DrawAll 画活动、启用的碰撞器；所选子树的禁用/非活动形状用灰色提示。
    // 仅查询公共资源和当前变换，不依赖已启动的物理世界。单个无效/缺失形状
    // 会跳过并记录 GetLastError；非法查询或超出几何容量失败且不改变已有列表。
    virtual bool AppendColliderWireframes(IScene* scene, const ColliderDebugOptions& options,
        DebugDrawList& draw) = 0;
};

// Created by Runtime, deleted by the caller before its Runtime/resource provider.
// Window-backed instances release their presentation binding before the native
// window is destroyed. Recreate the viewport after a native handle replacement.
class GRUNTIME_PUBLIC_TYPE IRuntimeViewport : public IRuntimeRenderer {
public:
    // Tightly packed RGBA8 after a successful offscreen submission, including
    // clear-only frames. A new Render attempt or successful Resize invalidates
    // the previous image. Failure clears pixels and reports the reason.
    virtual bool ReadPixels(std::vector<std::uint8_t>& pixels, std::string& error) = 0;
    // Zero dimensions suspend an offscreen viewport; no scene/camera is rendered.
    virtual bool Resize(std::uint32_t width, std::uint32_t height, std::string& error) = 0;
    // After a successful CaptureLinearColor frame. Each channel is little-endian
    // IEEE binary16, with four channels per pixel and rows from top to bottom.
    virtual bool ReadLinearColorHalf(std::vector<std::uint8_t>& pixels, std::string& error) {
        pixels.clear();error="Linear color capture is unavailable";return false;
    }
};

}
