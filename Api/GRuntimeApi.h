#ifndef __GRuntimeApi_h__
#define __GRuntimeApi_h__

#include "RuntimeTypeVisibility.h"
#include <string>
#include <functional>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <vector>
#include "Math/Bounds.h"
#include "Math/Color.h"
#include "Math/CoordinateSystem.h"
#include "Math/Plane.h"
#include "Math/Projection.h"
#include "Math/Ray.h"
#include "Math/Rect.h"
#include "Math/TransformMath.h"
#include "Math/Viewport.h"
#include "ResourceReference.h"
#include "RuntimeInputApi.h"
#include "RuntimeLogApi.h"
#include "RuntimePrefabApi.h"
#include "RuntimeProjectSettings.h"
#include "RuntimeStaticFlags.h"
#include "RuntimeAppearanceApi.h"


namespace GRuntime {
    // Current Scene/Prefab node documents use Unity world coordinates. Older
    // right-handed documents are rejected rather than silently reinterpreted.
    inline constexpr std::uint32_t SceneDocumentVersion = 2;
    struct AnimationNotification;
    struct RootMotionNotification;
    class GRUNTIME_PUBLIC_TYPE IRuntimeRenderer;
    class GRUNTIME_PUBLIC_TYPE IRuntimeViewport;
    struct NativeWindow;
    class IRuntimeResourceProvider;
    struct MeshCollisionBakeInput;
    struct CookedMeshCollisionData;
    using fCookMeshCollision = bool (*)(const MeshCollisionBakeInput&, CookedMeshCollisionData&, std::string&);
    struct MeshCollisionCooker {
        fCookMeshCollision Cook = nullptr;
        std::uint64_t Format = 0;
    };
    class GRUNTIME_PUBLIC_TYPE IScriptComponent;
    struct ScriptTypeRegistration;
    struct ScriptTypeInfo;
    struct GameModuleRegistration;
    struct BuiltinComponentInfo;
    struct PhysicsQuerySettings;
    struct PhysicsRaycastHit;
    struct EnvironmentLightingSettings;
    struct UIScreenPreviewGeometry;
    class IObject {
    public:
        virtual ~IObject() {}
    };

    class GRUNTIME_PUBLIC_TYPE IGameObject;
    class GRUNTIME_PUBLIC_TYPE IScene;
    class GRUNTIME_PUBLIC_TYPE ITransformComponent;
    class GRUNTIME_PUBLIC_TYPE ICameraComponent;
    class GRUNTIME_PUBLIC_TYPE IGRuntime;
    class GRUNTIME_PUBLIC_TYPE IRuntimeAnimatorOperationObserver;

    class GRUNTIME_PUBLIC_TYPE IComponent : IObject {
    public:
        virtual ~IComponent() {}
        IComponent(IGameObject * const gameObject) : _GameObject(gameObject) {}

        // 返回注册的接口类型，不返回 ImageComponent 等内部实现类的类型。
        virtual const std::type_info& GetComponentType() const = 0;
        // 场景序列化使用稳定标识，例如 GRuntime.Image；不能保存 RTTI/hash_code。
        virtual const char* GetTypeName() const = 0;
        // Owner-local live identity, assigned by Runtime, monotonic and never
        // reused. Scene/Prefab file IDs are separate and restored by ObjectDocument.
        virtual std::uint64_t GetComponentInstanceID() const { return _ComponentInstanceID; }
        IGameObject* GetGameObject() const { return _GameObject; }
        // 借用所属对象，组件不可迁移到另一个对象。
        IGameObject * const _GameObject;
        IComponent(const IComponent&) = delete;
        IComponent& operator=(const IComponent&) = delete;

    protected:
        // 生命周期仅由 Runtime 调用：登记归属后 OnCreate 一次，销毁前 OnRelease 一次。
        // OnInitialized 在本批节点、组件、属性及引用装配完成、结构修改提交后调用一次。
        // 它保证同批组件的数据可访问，不保证其他组件已执行自己的 OnInitialized。
        // 尚未初始化成功的组件不会进入任何帧回调；资源引用就绪不等于 GPU 上传完成。
        // Early/Update/Late 分别全体执行；本帧回调中新增组件从下一帧参加回调。
        // 回调中请求的结构修改与销毁延迟至当前回调/遍历结束，不直接 delete。
        virtual void OnCreate(IGRuntime * const runtime) {}
        virtual void OnInitialized(IGRuntime * const runtime) {}
        virtual void EarlyUpdate(IGRuntime * const runtime, float deltaSeconds) {} // 秒。
        virtual void Update(IGRuntime * const runtime, float deltaSeconds) {} // 秒。
        virtual void LateUpdate(IGRuntime * const runtime, float deltaSeconds) {} // 秒。
        virtual void FixedUpdate(IGRuntime * const runtime, float fixedDeltaSeconds) {}
        virtual void OnRelease(IGRuntime * const runtime) {}

    private:
        std::uint64_t _ComponentInstanceID = 0;
        friend class GameObjectState;
        friend class Runtime;
        friend class ScriptComponent;
    };

    // The host selects a domain per Runtime. Targets describe registered types.
    enum class ScriptExecutionDomain : std::uint8_t { Standalone, Server, Client };
    enum class ScriptTarget : std::uint8_t { Any, Server, Client };
    enum class ScriptLifecyclePhase : std::uint8_t {
        OnCreate, OnInitialized, EarlyUpdate, FixedUpdate, Update, LateUpdate, External, OnRelease
    };
    constexpr bool AllowsScriptTarget(ScriptExecutionDomain domain, ScriptTarget target) noexcept {
        return domain <= ScriptExecutionDomain::Client && target <= ScriptTarget::Client &&
            (domain == ScriptExecutionDomain::Standalone || target == ScriptTarget::Any ||
             (domain == ScriptExecutionDomain::Server && target == ScriptTarget::Server) ||
             (domain == ScriptExecutionDomain::Client && target == ScriptTarget::Client));
    }

    class GRUNTIME_PUBLIC_TYPE IScript : public IComponent {
    public:
        virtual ~IScript() {}
        using IComponent::IComponent;
    protected:
        // Owner thread, inside the script lifetime guard. Invoke exactly once
        // synchronously. Never retain the callable or Runtime pointer. On failure
        // unwind local work and rethrow. External covers Runtime-mediated UI and
        // physics callbacks. OnRelease can follow incomplete initialization.
        virtual void DispatchScriptLifecycle(IGRuntime*, ScriptLifecyclePhase,
                                             const std::function<void()>& invoke) { invoke(); }
    private:
        friend class ScriptComponent;
    };

    class GRUNTIME_PUBLIC_TYPE IModule {
    public:
        virtual ~IModule() {}

    protected:
        virtual bool Initialize(IGRuntime * const runtime) = 0;
        virtual bool Launch(IGRuntime * const runtime) = 0;
        virtual void LaunchFinished(IGRuntime * const runtime) {}

        virtual void EarlyUpdate(IGRuntime * const runtime, float deltaSeconds) {}
        virtual void Update(IGRuntime * const runtime, float deltaSeconds) {}
        virtual void LateUpdate(IGRuntime * const runtime, float deltaSeconds) {}
        virtual void FixedUpdate(IGRuntime * const runtime, float fixedDeltaSeconds) {}

        virtual void Release(IGRuntime * const runtime) {}

    private:
        friend class Runtime;
    };

    class GRUNTIME_PUBLIC_TYPE IGameObject : IObject {
    public:
        virtual ~IGameObject() {}

        // 全部在所属宿主线程调用；返回指针由 Runtime 持有，外部不自行 delete。
        virtual std::uint64_t GetInstanceID() const = 0; // 所属 Runtime 内唯一、不复用；不是资产 GUID。
        virtual const std::string& GetName() const = 0;
        virtual void SetName(const std::string& name) = 0;
        // One Layer and one semantic Tag per object. Parent changes do not inherit either value.
        virtual std::uint8_t GetLayer() const = 0;
        virtual bool SetLayer(std::uint8_t layer) = 0; // 0..31, unnamed slots are still valid.
        virtual std::uint64_t GetTagID() const = 0;
        virtual const std::string& GetTag() const = 0; // Borrowed until project settings change.
        virtual bool SetTagID(std::uint64_t tagID) = 0;
        virtual bool SetTag(const std::string& name) = 0; // Undefined names fail without mutation.
        virtual bool CompareTag(const std::string& name) const = 0;
        // Authored metadata only. Known flags can be restored even when no
        // precomputation consumer is available; Editor capability checks are separate.
        virtual StaticFlags GetStaticFlags() const = 0;
        virtual bool SetStaticFlags(StaticFlags flags) = 0; // Unknown bits fail without mutation.
        bool IsStatic() const {return GetStaticFlags()!=StaticFlags::None;}

        // 未挂入存活场景的临时对象返回 nullptr；裸指针不会延长其帧尾寿命。
        virtual IScene* GetScene() const = 0;
        virtual IGameObject * Parent() const = 0;
        // nullptr 表示解除挂接；Scene 根不能设置父节点。结构回调内延迟提交。
        virtual bool SetParent(IGameObject* parent, bool keepWorldTransform = true) = 0;
        virtual std::size_t GetChildCount() const = 0;
        virtual IGameObject* GetChild(std::size_t index) const = 0; // 越界返回 nullptr。

        // 只查直接子节点；重名返回层级顺序中第一个。
        virtual IGameObject * FindChild(const std::string & name) const = 0;

        typedef std::function<void(IGameObject * const child)> fForeachChildCallback;
        // 空回调无操作，遍历期间的层级修改/销毁延迟到遍历结束。
        virtual void ForeachChild(const fForeachChildCallback & callback) const = 0;

        // 可先组装无场景子树，再整体挂入场景；已归属不同场景的对象不能直接互挂。
        // 拒绝空子节点、自身、祖先和场景根。
        // 保留世界变换时，若新父矩阵不可逆或结果不能表示为 TRS，失败且不改原层级。
        virtual bool AddChild(IGameObject* child, bool keepWorldTransform = true) = 0;
        // 真正解除直接父子关系，进入帧尾待回收集合；本帧重新挂接可保留。
        virtual bool RemoveChild(IGameObject* child, bool keepWorldTransform = true) = 0;
        // 调整同一父节点内的顺序，超界放到末尾，不改变父节点或任何变换。
        // 场景根、待销毁对象以及 Runtime 更新/遍历/事件回调期间拒绝；不延迟排队。
        // 已在目标位置返回 true 且不发通知。
        virtual bool SetSiblingIndex(std::size_t index) = 0;
        virtual void SetActive(bool active) = 0;
        virtual bool IsActiveSelf() const = 0;
        virtual bool IsActiveInHierarchy() const = 0;
        // 固有且唯一的 Transform，不允许移除；场景根为固定单位变换。
        virtual ITransformComponent* GetTransform() const = 0;

        // C 是已注册的公开接口；工厂在 Runtime 内部创建实现，不在模板中 new。
        // 多实例 Collider 每次创建新组件；其他内置接口重复添加返回已有对象。
        // 用户脚本同类型只能挂一个，重复添加返回 nullptr。
        template<typename C>
        C* AddComponent() {
            static_assert(std::is_convertible_v<C*, IComponent*>, "C must publicly derive from IComponent");
            return static_cast<C*>(AddComponent(typeid(C)));
        }
        template<typename C>
        C* GetComponent() const {
            static_assert(std::is_convertible_v<C*, IComponent*>, "C must publicly derive from IComponent");
            return static_cast<C*>(GetComponent(typeid(C)));
        }
        template<typename C>
        std::vector<C*> GetComponents() const {
            static_assert(std::is_convertible_v<C*, IComponent*>, "C must publicly derive from IComponent");
            std::vector<C*> result;
            for (std::size_t i=0;i<GetComponentCount();++i)
                if (auto* value=dynamic_cast<C*>(GetComponentAt(i))) result.push_back(value);
            return result;
        }
        template<typename C>
        bool RemoveComponent() {
            static_assert(std::is_convertible_v<C*, IComponent*>, "C must publicly derive from IComponent");
            return RemoveComponent(typeid(C));
        }
        virtual std::size_t GetComponentCount() const = 0;
        virtual IComponent* GetComponentAt(std::size_t index) const = 0; // 越界返回 nullptr。
        using fForeachComponentCallback = std::function<void(IComponent* component)>;
        virtual void ForeachComponent(const fForeachComponentCallback& callback) const = 0;
        // Inspector undo restores a component's original slot without rebuilding the object.
        virtual bool SetComponentIndex(IComponent*, std::size_t) { return false; }
        // Remove this exact live component; required for repeated Collider types.
        virtual bool RemoveComponentInstance(std::uint64_t) { return false; }
        IGameObject(const IGameObject&) = delete;
        IGameObject& operator=(const IGameObject&) = delete;

    protected:
        IGameObject() = default;
        // 按 type_info 值相等匹配，不比较 type_info 地址。未注册接口返回 nullptr；
        // 构造或 OnCreate 失败由 Runtime 回滚并清理，不留半挂载组件。
        virtual IComponent* AddComponent(const std::type_info& type) = 0;
        virtual IComponent* GetComponent(const std::type_info& type) const = 0;
        virtual bool RemoveComponent(const std::type_info& type) = 0;
    };

    struct SceneObjectIdentity {
        std::uint64_t ObjectID = 0; // InstanceID in this Runtime only.
        std::uint64_t FileID = 0; // Stable within this scene document; root is 0.
    };

    struct SceneComponentIdentity {
        IComponent* Component = nullptr;
        std::uint64_t FileID = 0; // Document-wide nonzero FileID, distinct from lifetime ID.
    };

    struct SceneComponentBinding {
        std::uint64_t ObjectID = 0;
        std::uint64_t ComponentInstanceID = 0;
        std::uint64_t FileID = 0;
    };

    enum class SceneNodeEventType;
    struct SceneAuthoringChange {
        std::uint64_t ObjectID=0;
        SceneNodeEventType Type;
        std::string ComponentType;
    };
    class GRUNTIME_PUBLIC_TYPE IScene : public IGameObject {
    public:
        virtual ~IScene() {}
        // 场景是特殊根：Parent=nullptr，GetScene 返回自身，不允许挂到其他节点下。
        // parent=nullptr 表示场景根，拒绝其他场景的 parent。
        virtual IGameObject* CreateGameObject(const std::string& name, IGameObject* parent = nullptr) = 0;
        // 销毁对象和整棵子树；场景根通过 IGRuntime::DestroyScene 销毁。
        virtual bool DestroyGameObject(IGameObject* gameObject) = 0;
        // See RuntimeRenderChanges.h. Owner thread only. A failed update
        // leaves every participating part, animation and binding untouched.
        virtual bool ApplyRenderChanges(const RenderChangeSet&, std::string& error) = 0;
        // Preparation copies the request. Observe Ready before committing.
        // Cancelling a terminal or foreign ticket returns false. Runtime
        // dispatches one terminal event for each accepted live-scene request.
        virtual bool PrepareRenderChanges(const RenderChangeSet&, RenderChangeTicket&, std::string& error) = 0;
        virtual bool CommitRenderChanges(RenderChangeTicket, std::string& error) = 0;
        virtual bool CancelRenderChanges(RenderChangeTicket) = 0;
        // Host-owned simulation gate, default true. It pauses Update/FixedUpdate
        // without changing hierarchy activation, visibility or renderability.
        // This transient host state is not part of a scene authoring document.
        virtual void SetSimulationEnabled(bool enabled) { (void)enabled; }
        virtual bool IsSimulationEnabled() const { return true; }
        // 默认游戏相机必须属于本场景；nullptr 清除。Scene 观察相机由 Editor 独立管理。
        virtual bool SetMainCamera(ICameraComponent* camera) = 0;
        virtual ICameraComponent* GetMainCamera() const = 0;
        // Host supplies stable source identities during scene assembly/save.
        // FileID 0 denotes this scene root; ordinary nodes require nonzero IDs.
        virtual bool BindObjectIdentity(IGameObject*, std::uint64_t, std::string& error) {
            error="Scene object identities are unavailable";return false;
        }
        // Atomic publication; validation failure leaves every identity unchanged.
        virtual bool SetComponentIdentities(const std::vector<SceneComponentIdentity>&, std::string& error) {
            error="Scene component identities are unavailable";return false;
        }
        virtual bool BindObjectIdentities(const std::vector<SceneObjectIdentity>&, std::string& error) {
            error="Scene object identities are unavailable";return false;
        }
        virtual const EnvironmentLightingSettings& GetEnvironmentLighting() const = 0;
        // Scene-owned state; invalid input leaves the complete state unchanged.
        virtual bool SetEnvironmentLighting(const EnvironmentLightingSettings&) = 0;
        // Authored values/structure only; evaluated animation/physics poses and
        // transient host simulation state do not advance this revision.
        virtual std::uint64_t GetAuthoringRevision() const {return 0;}
        // Independent readers. False means the bounded journal no longer covers
        // afterRevision; rebuild one snapshot. Values are committed before queued events.
        virtual bool GetAuthoringChanges(std::uint64_t,std::vector<SceneAuthoringChange>& changes) const {changes.clear();return false;}
        // Publish just the identities introduced by an edit. Existing bindings
        // are retained. Validation failure leaves both indexes unchanged.
        virtual bool BindAuthoringIdentities(const std::vector<SceneObjectIdentity>&,
            const std::vector<SceneComponentBinding>&,std::string& error) {
            error="Incremental scene identities are unavailable";return false;
        }
    };

    // 可选的本地变换写入能力，生命周期与实现它的组件一致。
    class GRUNTIME_PUBLIC_TYPE ILocalTransformWriter {
    public:
        virtual ~ILocalTransformWriter() = default;
        // 所属对象线程一次提交本地 TRS。失败不写入，成功且未变时不通知。
        virtual bool TrySetLocalTRS(Vector3d position, Quaternion rotation, Vector3 scale) = 0;
    };

    class GRUNTIME_PUBLIC_TYPE ITransformComponent : public IComponent {
    public:
        virtual Vector3d GetLocalPosition() const = 0; // 米。
        virtual void SetLocalPosition(Vector3d position) = 0;
        virtual Quaternion GetLocalRotation() const = 0;
        // 自动归一化；零四元数/非有限值失败，保留原值。
        virtual bool SetLocalRotation(Quaternion rotation) = 0;
        virtual Vector3 GetLocalScale() const = 0; // 默认 (1,1,1)，零缩放可能造成不可逆。
        virtual void SetLocalScale(Vector3 scale) = 0;
        virtual bool IsAnimationDriven() const { return false; }
        virtual Mat4d GetLocalMatrix() const = 0; // T * R * S。
        virtual Mat4d GetWorldMatrix() const = 0; // ParentWorld * Local。
        // Display pose, including any interpolated Rigidbody ancestor. Physics
        // and gameplay queries continue to use GetWorldMatrix().
        virtual Mat4d GetPresentationWorldMatrix() const { return GetWorldMatrix(); }
        // 未实现可选扩展时返回 false，不逐项写入。内置变换实际改变时只通知一次。
        bool SetLocalTRS(Vector3d position, Quaternion rotation, Vector3 scale) {
            auto* writer = dynamic_cast<ILocalTransformWriter*>(this);
            return writer && writer->TrySetLocalTRS(position, rotation, scale);
        }
    protected:
        using IComponent::IComponent;
    };

    // UI 布局与固有 Transform 共存，由布局系统驱动变换。
    class GRUNTIME_PUBLIC_TYPE IRectTransformComponent : public IComponent {
    public:
        virtual Vector2 GetAnchorMin() const = 0; // 左下 (0,0)、右上 (1,1)。
        virtual Vector2 GetAnchorMax() const = 0;
        virtual void SetAnchors(Vector2 minimum, Vector2 maximum) = 0;
        virtual Vector2 GetPivot() const = 0; // 默认 (0.5,0.5)。
        virtual void SetPivot(Vector2 pivot) = 0;
        virtual Vector2 GetAnchoredPosition() const = 0; // Canvas 布局单位，X 右、Y 上。
        virtual void SetAnchoredPosition(Vector2 position) = 0;
        virtual Vector2 GetSizeDelta() const = 0; // 相对于锚点跨度的尺寸增量。
        virtual void SetSizeDelta(Vector2 size) = 0;
    protected:
        using IComponent::IComponent;
    };

    class GRUNTIME_PUBLIC_TYPE IImageComponent : public IComponent {
    public:
        virtual ResourceReference GetTexture() const = 0;
        virtual void SetTexture(const ResourceReference& texture) = 0;
        virtual Color GetColor() const = 0; // 实例颜色乘数，不修改共享贴图。
        virtual void SetColor(Color color) = 0;
        virtual Rect GetUVRect() const = 0; // 默认 Position(0,0)、Size(1,1)。
        virtual void SetUVRect(const Rect& rect) = 0;
    protected:
        using IComponent::IComponent;
    };

    enum class CanvasRenderMode { ScreenSpace, WorldSpace };
    enum class CanvasScaleMode { ConstantPixelSize,ScaleWithScreenSize,ConstantPhysicalSize };
    enum class CanvasScreenMatchMode { MatchWidthOrHeight,Expand,Shrink };
    enum class CanvasPhysicalUnit { Centimeters,Millimeters,Inches,Points,Picas };
    struct CanvasScaleSettings {
        CanvasScaleMode Mode=CanvasScaleMode::ScaleWithScreenSize;
        CanvasScreenMatchMode MatchMode=CanvasScreenMatchMode::Expand;
        float ScaleFactor=1.0f,WidthHeightMatch=0.5f,FallbackDpi=96.0f;
        CanvasPhysicalUnit PhysicalUnit=CanvasPhysicalUnit::Points;
        bool UseSafeArea=false;
        bool operator==(const CanvasScaleSettings&) const = default;
    };
    inline bool IsValidCanvasScaleSettings(const CanvasScaleSettings& value) {
        return value.Mode >= CanvasScaleMode::ConstantPixelSize && value.Mode <= CanvasScaleMode::ConstantPhysicalSize &&
            value.MatchMode >= CanvasScreenMatchMode::MatchWidthOrHeight && value.MatchMode <= CanvasScreenMatchMode::Shrink &&
            value.PhysicalUnit >= CanvasPhysicalUnit::Centimeters && value.PhysicalUnit <= CanvasPhysicalUnit::Picas &&
            std::isfinite(value.ScaleFactor) && value.ScaleFactor > 0.0f &&
            std::isfinite(value.WidthHeightMatch) && value.WidthHeightMatch >= 0.0f && value.WidthHeightMatch <= 1.0f &&
            std::isfinite(value.FallbackDpi) && value.FallbackDpi > 0.0f;
    }
    class GRUNTIME_PUBLIC_TYPE ICanvasComponent : public IComponent {
    public:
        virtual CanvasRenderMode GetRenderMode() const = 0;
        virtual void SetRenderMode(CanvasRenderMode mode) = 0;
        virtual Vector2 GetReferenceResolution() const = 0; // 布局参考尺寸，默认 (1920,1080)。
        virtual bool SetReferenceResolution(Vector2 resolution) = 0; // 有限且为正。
        virtual float GetPixelsPerUnit() const = 0; // 默认 100 个布局单位对应世界 1 米。
        virtual bool SetPixelsPerUnit(float value) = 0; // 有限且为正，仅用于世界空间 Canvas。
        // 屏幕空间 Canvas 由视图提供输出像素矩形；世界空间 Canvas 使用自身 Transform。
        // 布局坐标 X 右/Y 上，转屏幕坐标时由 UI 系统统一翻转 Y。
        virtual CanvasScaleSettings GetScaleSettings() const { return {}; }
        virtual bool SetScaleSettings(const CanvasScaleSettings&) { return false; }
    protected:
        using IComponent::IComponent;
    };

    class GRUNTIME_PUBLIC_TYPE IMeshComponent : public IComponent {
    public:
        virtual ResourceReference GetMesh() const = 0;
        virtual void SetMesh(const ResourceReference& mesh) = 0;
        virtual Bounds GetLocalBounds() const = 0; // 最近加载网格的局部包围盒。
    protected:
        using IComponent::IComponent;
    };

    enum class ShadowCastingMode : std::uint8_t {
        Off = 0,        // Skip shadow caster draws.
        On = 1,         // Use the material's face culling.
        TwoSided = 2,   // Disable face culling for shadow draws.
        ShadowsOnly = 3 // Cast shadows and omit the mesh from camera draws.
    };

    inline bool IsValidShadowCastingMode(ShadowCastingMode mode) {
        return mode==ShadowCastingMode::Off||mode==ShadowCastingMode::On||
            mode==ShadowCastingMode::TwoSided||mode==ShadowCastingMode::ShadowsOnly;
    }

    class GRUNTIME_PUBLIC_TYPE IMeshRendererComponent : public IComponent {
    public:
        virtual std::size_t GetMaterialCount() const = 0;
        virtual ResourceReference GetMaterial(std::size_t slot) const = 0;
        virtual bool SetMaterial(std::size_t slot, const ResourceReference& material) = 0;
        // 整表替换；空数组清除所有槽位，最多 1024 槽。失败保留原值。
        virtual bool SetMaterials(const std::vector<ResourceReference>& materials) = 0;
        virtual void SetVisible(bool visible) = 0;
        virtual bool IsVisible() const = 0;
        virtual ShadowCastingMode GetShadowCastingMode() const = 0; // Default: On.
        virtual bool SetShadowCastingMode(ShadowCastingMode mode) = 0; // Invalid modes leave the value unchanged.
        virtual bool GetReceiveShadows() const = 0; // Default: true. Used by built-in Lit materials.
        virtual void SetReceiveShadows(bool enabled) = 0;
        // Borrowed layout and snapshot views expire on mutation, resource
        // changes or destruction. All operations run on the Runtime owner thread.
        virtual std::span<const MorphChannelInfo> GetMorphLayout() const = 0;
        virtual bool ResolveMorph(MorphChannelID id, MorphHandle& out) const = 0;
        virtual bool ReadMorphWeight(MorphHandle handle, MorphSource source, float& out) const = 0;
        virtual bool ApplyMorphWeights(MorphLayer layer, std::span<const MorphWrite> writes) = 0;
        virtual bool ClearMorphWeights(MorphLayer layer) = 0;
        bool SetMorphWeight(MorphChannelID id, float value, MorphLayer layer = MorphLayer::Base) {
            MorphHandle handle;
            if (!ResolveMorph(id, handle)) return false;
            const MorphWrite write{handle, value};
            return ApplyMorphWeights(layer, {&write, 1});
        }
        // Each write replaces one property, not the material. A blank name
        // in ClearMaterialOverrides clears that slot's entire runtime layer.
        virtual bool ApplyMaterialOverrides(std::span<const MaterialOverride> writes) = 0;
        virtual bool ClearMaterialOverrides(std::uint32_t slot, std::string_view name = {}) = 0;
        bool SetMaterialValue(std::uint32_t slot, std::string_view name, MaterialValue value) {
            const MaterialOverride write{slot, std::string(name), std::move(value)};
            return ApplyMaterialOverrides({&write, 1});
        }
        virtual RendererDefaults GetAppearanceDefaults() const = 0;
        virtual bool SetAppearanceDefaults(const RendererDefaults& defaults) = 0;
        virtual const RendererAppearanceSnapshot* GetAppearanceSnapshot() const = 0;
        virtual std::string GetAppearanceError() const = 0;
        // Same-scene links. Setters copy values and retain immutable geometry.
        // Pass nullptr to detach. Getters borrow until the next mutation.
        virtual const SurfaceBinding* GetSurfaceBinding() const = 0;
        virtual bool SetSurfaceBinding(const SurfaceBinding* binding, std::string& error) = 0;
        virtual const MorphDriverSet* GetMorphDrivers() const = 0;
        virtual bool SetMorphDrivers(const MorphDriverSet* drivers, std::string& error) = 0;
        virtual bool SetMorphDriverParameter(std::uint64_t id, float value) = 0;
        // Automatic after LateUpdate. Tools can evaluate a paused pose explicitly.
        virtual bool EvaluateMorphDrivers(std::string& error) = 0;
    protected:
        using IComponent::IComponent;
    };

    enum class CameraProjection { Perspective, Orthographic };
    struct CameraSettings {
        CameraProjection Projection = CameraProjection::Perspective;
        float VerticalFovRadians = DegreesToRadians(60.0f);
        float OrthographicHeight = 10.0f; // 米，完整垂直跨度。
        float NearPlane = 0.1f;
        float FarPlane = 1000.0f;
        std::uint32_t CullingMask = 0xFFFFFFFFu;
    };

    class GRUNTIME_PUBLIC_TYPE ICameraComponent : public IComponent {
    public:
        virtual const CameraSettings& GetSettings() const = 0;
        virtual bool SetSettings(const CameraSettings& settings) = 0; // 校验失败不修改。
        // Unity: Scale(1,1,-1) * inverse(world position + rotation), ignoring scale.
        virtual bool GetViewMatrix(Mat4d& output) const = 0;
        virtual bool GetProjectionMatrix(float aspect, Mat4& output) const = 0;
        virtual bool GetPresentationViewMatrix(Mat4d& output) const { return GetViewMatrix(output); }
        // Aim local +Z at a world-space point without moving the camera.
        // Degenerate input or an animation-driven camera transform leaves the pose unchanged.
        bool LookAt(WorldPoint worldTarget, Vector3 worldUp = {0.0f, 1.0f, 0.0f}) {
            auto* transform = _GameObject ? _GameObject->GetTransform() : nullptr;
            if (!transform || transform->IsAnimationDriven()) return false;

            const auto world = transform->GetWorldMatrix();
            const WorldPoint eye=world.Translation();
            Vector3d forward, up, right;
            if (!(worldTarget-eye).TryNormalize(forward) || !Vector3d(worldUp).TryNormalize(up) ||
                !up.Cross(forward).TryNormalize(right)) return false;
            up = forward.Cross(right);

            Mat4d view;
            Quaternion localRotation;
            if (!GetViewMatrix(view) || !transform->GetLocalRotation().TryNormalize(localRotation)) return false;
            const auto cameraToParent = RuntimeMath::ComposeTRSd({}, localRotation, {1,1,1});
            // Use the effective rotation from GetViewMatrix, including animated parents.
            // Undo the view's Z reflection before rotating camera space into parent space.
            const auto inParentSpace = [&](Vector3d direction, Vector3& result) {
                const auto inView = view.TransformVector(direction);
                return RuntimeMath::TryNarrow(cameraToParent.TransformVector({inView.X,inView.Y,-inView.Z}),result);
            };
            Vector3 localForward, localUp;
            Quaternion rotation;
            return inParentSpace(forward,localForward) && inParentSpace(up,localUp) &&
                   RuntimeMath::TryMakeLookRotation(localForward,localUp,rotation) &&
                   transform->SetLocalRotation(rotation);
        }
    protected:
        using IComponent::IComponent;
    };

    enum class SceneNodeEventType {
        Create, Destroy, Reparent, Rename, ActiveChanged,
        ComponentAdded, ComponentRemoved, ComponentChanged, OperationFailed, MainCameraChanged,
        TagChanged, LayerChanged, StaticFlagsChanged,
        SiblingOrderChanged, // ParentID/OldParentID 相同，仅兄弟顺序改变。
        EnvironmentLightingChanged, WeatherSettingsChanged, EnvironmentSettingsChanged
    };
    struct SceneNodeEvent {
        SceneNodeEventType Type = SceneNodeEventType::Create;
        std::uint64_t SceneID = 0;
        std::uint64_t ObjectID = 0;
        std::uint64_t ParentID = 0;
        std::uint64_t OldParentID = 0;
        std::string Name;
        std::string ComponentType;
        std::string Error;
    };
    struct AnimatorIKNotification;
    class IRuntimeListener {
    public:
        virtual ~IRuntimeListener() = default;
        virtual void OnAnimatorIK(const AnimatorIKNotification&) {}
        virtual void OnSceneNodeEvent(const SceneNodeEvent& event) = 0;
        // Coalesced at the Runtime event boundary, including evaluated poses.
        // Visual invalidation does not imply a change to the authored document.
        virtual void OnSceneVisualChanged(std::uint64_t) {}
        // Host-thread, end-of-Update delivery. Unregister before destroying the listener.
        virtual void OnAnimationEvent(const AnimationNotification&) {}
        // Return true to take over movement (e.g. GPhysics); builtin ApplyToObject then does not apply it.
        virtual bool OnRootMotion(const RootMotionNotification&) { return false; }
        // Owner-thread event boundary, no borrowed objects or resources.
        virtual void OnRenderChangeEvent(const RenderChangeEvent&) {}
    };

    // Host-thread subscription to one live object's value changes. Runtime stores
    // identities only; unregister before destroying the observer. Delivery is at
    // a safe boundary under IsExecuting(), so edits must wait until it returns.
    class IRuntimePropertyObserver {
    public:
        virtual ~IRuntimePropertyObserver() = default;
        virtual void OnRuntimeObjectPropertiesChanged(std::uint64_t sceneID,std::uint64_t objectID) = 0;
    };

    // Optional extension obtained by dynamic_cast from IGRuntime.
    // Owner thread only. Pass a current GetLiveScript() borrow, never a pointer
    // saved across callbacks. Neither operation starts or enables a script.
    // InvokeScript runs synchronously under ScriptLifecyclePhase::External.
    // PostScript accepts work for this native lifetime only. A bounded snapshot
    // runs on the next simulation frame, before fixed/variable callbacks.
    // Stop, removal and code unload discard pending work. Successful posting
    // means accepted, not delivered. A callback may invalidate its own target.
    class GRUNTIME_PUBLIC_TYPE IScriptDispatcher {
    public:
        virtual ~IScriptDispatcher() = default;
        virtual bool InvokeScript(const IScript* target, const std::function<void(IScript&)>& invoke,
                                  std::string& error) = 0;
        virtual bool PostScript(const IScript* target, std::function<void(IScript&)> invoke,
                                std::string& error) = 0;
    };

    // Optional per-Runtime service registry. Obtain IRuntimeServiceRegistry via
    // dynamic_cast from IGRuntime. The registry copies the nonempty
    // name and borrows the service. Owner thread only, including script calls.
    // A name cannot be overwritten. Unregister with its matching pointer on
    // owner reset, before destruction or unloading. Lookup returns nullptr for
    // an unknown name or a foreign thread. No pointers survive Runtime teardown.
    class GRUNTIME_PUBLIC_TYPE IRuntimeService {
    public:
        virtual ~IRuntimeService() = default;
    };
    class GRUNTIME_PUBLIC_TYPE IRuntimeServiceRegistry {
    public:
        virtual ~IRuntimeServiceRegistry() = default;
        virtual bool RegisterRuntimeService(std::string_view name, IRuntimeService* service) = 0;
        virtual void UnregisterRuntimeService(std::string_view name, IRuntimeService* service) = 0;
        virtual IRuntimeService* FindRuntimeService(std::string_view name) const = 0;
    };

    // One pair per accepted fixed step, including explicit FixedUpdate.
    // Step starts at 1 and never resets during this Runtime's lifetime.
    struct FixedStepEvent {
        std::uint64_t Step = 0;
        float DeltaSeconds = 0;
        bool Success = false; // After only. False on failure or skipped physics.
    };

    // Synchronous owner-thread callbacks under IsExecuting(). The event is
    // borrowed only during the call. Before precedes module/script FixedUpdate.
    // After observes authoritative physics poses before presentation interpolation.
    // A failing Before marks this step failed but does not cancel simulation.
    // After exceptions cannot change an already published result. Both report
    // OperationFailed without interrupting delivery to other listeners.
    class GRUNTIME_PUBLIC_TYPE IFixedStepListener {
    public:
        virtual ~IFixedStepListener() = default;
        virtual void OnBeforeFixedStep(const FixedStepEvent& event) = 0;
        virtual void OnAfterFixedStep(const FixedStepEvent& event) = 0;
    };

    // Optional extension obtained by dynamic_cast from IGRuntime.
    // Registration is non-owning and spans execution sessions. Owner thread only.
    // Additions start next step. Removal takes effect immediately, including
    // before After. Unregister before destroying a listener or unloading its code.
    class GRUNTIME_PUBLIC_TYPE IFixedStepRuntime {
    public:
        virtual ~IFixedStepRuntime() = default;
        virtual bool RegisterFixedStepListener(IFixedStepListener* listener) = 0;
        virtual void UnregisterFixedStepListener(IFixedStepListener* listener) = 0;
    };

    // Optional extension obtained by dynamic_cast from IGRuntime.
    // Owner thread, outside callbacks and traversal. Only a live, parentless
    // detached object may be held. Pass a freshly resolved QueryGameObject(id).
    // The hold covers its subtree, is idempotent and ends on attachment.
    // Releasing the hold allows collection at EndFrame, never immediate deletion.
    class GRUNTIME_PUBLIC_TYPE IDetachedObjectRetention {
    public:
        virtual ~IDetachedObjectRetention() = default;
        virtual bool HoldDetachedObject(IGameObject* object, bool hold, std::string& error) = 0;
    };

    class GRUNTIME_PUBLIC_TYPE IPrefabOriginRuntime {
    public:
        virtual ~IPrefabOriginRuntime() = default;
        virtual bool IsPrefabAssemblyActive() const {return false;}
        virtual bool GetPrefabOrigin(const IGameObject*, ResourceReference&, std::uint64_t& rootRuntimeId,
                                     std::uint64_t& sourceId) const = 0;
    };

    // Optional extension obtained by dynamic_cast from a live IGRuntime.
    // Probe a candidate SDK independently of the current execution state.
    // No settings, worlds or caches of this Runtime change.
    // Checks actual initialization. Use at load/save time, not every frame.
    class GRUNTIME_PUBLIC_TYPE IPhysicsBackendProbe {
    public:
        virtual ~IPhysicsBackendProbe() = default;
        virtual bool IsPhysicsBackendAvailable(PhysicsBackend backend, std::string& error) const = 0;
    };

    class GRUNTIME_PUBLIC_TYPE IGRuntime {
    public:
        virtual ~IGRuntime() = default;

        // Runtime owns and shares the GPU device. Hosts pass only their native window.
        // Delete returned viewports before this Runtime and the resource provider.
        virtual IRuntimeViewport* CreateViewport(const NativeWindow&, IRuntimeResourceProvider*, std::string& error) = 0;
        virtual IRuntimeViewport* CreateOffscreenRenderer(std::uint32_t width, std::uint32_t height,
            IRuntimeResourceProvider*, std::string& error) = 0;
        virtual IScene* CreateScene(const std::string& name) = 0;
        virtual bool DestroyScene(IScene* scene) = 0;
        virtual std::size_t GetSceneCount() const = 0;
        virtual IScene* GetScene(std::size_t index) const = 0;
        virtual IGameObject* QueryGameObject(std::uint64_t instanceID) const = 0;
        virtual bool RegisterObjectPropertyObserver(std::uint64_t,IRuntimePropertyObserver*) {return false;}
        virtual void UnregisterObjectPropertyObserver(std::uint64_t,IRuntimePropertyObserver*) {}
        // Synchronize changed physics configuration/poses without time integration,
        // script callbacks, or collision/trigger delivery. Call outside Runtime work.
        virtual bool SynchronizePhysics(std::string& error) {error="Physics synchronization is unavailable";return false;}
        virtual const RuntimeProjectSettings& GetProjectSettings() const = 0;
        // Host-thread safe point. Validate and replace all definitions atomically; reject deletion
        // of a Tag still referenced by any live node, including inactive/detached nodes.
        // Backend changes require stopped execution. Preflight checks availability
        // without modifying the live world. Commit retires backend state only,
        // retaining scene objects and subscriptions. Physics rebuilds on demand.
        virtual bool CanApplyProjectSettings(const RuntimeProjectSettings&,std::string& error) const = 0;
        virtual bool SetProjectSettings(const RuntimeProjectSettings&,std::string& error) = 0;
        // Active attached ordinary objects only. Optional scene must belong to this Runtime.
        // Undefined Tag names return no results; the one-object result has the smallest live ID.
        virtual IGameObject* FindGameObjectWithTag(const std::string&,const IScene* scene=nullptr) const = 0;
        virtual std::vector<IGameObject*> FindGameObjectsWithTag(const std::string&,const IScene* scene=nullptr) const = 0;
        virtual std::vector<BuiltinComponentInfo> GetBuiltinComponentTypes() const;
        virtual IComponent* AddBuiltinComponent(IGameObject*, const std::string&, std::string& error);
        virtual bool RemoveBuiltinComponent(IGameObject*, const std::string&, std::string& error);
        virtual bool RegisterScriptType(const ScriptTypeRegistration&, std::string& error);
        // Host-thread, stopped execution. Validate and publish one module's
        // complete type catalog and authored field definitions atomically.
        virtual bool ReplaceScriptTypes(const std::vector<std::string>& removeTypes,
            const std::vector<ScriptTypeRegistration>& addTypes, std::string& error);
        virtual bool UnregisterScriptType(const std::string& typeID, std::string& error);
        virtual std::vector<ScriptTypeInfo> GetScriptTypes() const;
        // Scene-local authored identities. The Runtime performs all native
        // reference fixups; Editor/Player hosts only supply values and IDs.
        virtual bool BindSceneObjectIdentity(IGameObject*, std::uint64_t, std::string& error) {
            error="Scene object identities are unavailable";return false;
        }
        virtual IGameObject* QuerySceneObjectByFileID(const IScene*, std::uint64_t) const {return nullptr;}
        virtual bool GetSceneObjectFileID(const IGameObject*, std::uint64_t&) const {return false;}
        virtual bool BindSceneObjectIdentities(IScene*, const std::vector<SceneObjectIdentity>&, std::string& error) {
            error="Scene object identities are unavailable";return false;
        }
        // Atomically replace the attached scene's component bindings. Detached
        // components retain their reserved FileIDs until reattachment or destruction.
        virtual bool SetSceneComponentIdentities(IScene*, const std::vector<SceneComponentIdentity>&, std::string& error) {
            error="Scene component identities are unavailable";return false;
        }
        virtual IComponent* QuerySceneComponentByFileID(const IScene*, std::uint64_t) const {return nullptr;}
        virtual bool GetSceneComponentFileID(const IComponent*, std::uint64_t&) const {return false;}
        virtual bool IsComponentType(const IComponent*, const std::string&) const {return false;}
        virtual IScriptComponent* AddScriptComponent(IGameObject*, const std::string& typeID,
            const ResourceReference& source, std::uint64_t instanceID, std::string& error);
        virtual bool RemoveScriptComponent(IGameObject*, std::uint64_t instanceID, std::string& error);
        virtual bool SetScriptExecutionEnabled(bool enabled, std::string& error);
        virtual bool IsScriptExecutionEnabled() const { return false; }
        // Owner thread, idle and stopped only. The selection survives EndExecution.
        virtual bool SetScriptExecutionDomain(ScriptExecutionDomain, std::string& error) {
            error="Script execution domains are unavailable";return false;
        }
        virtual ScriptExecutionDomain GetScriptExecutionDomain() const { return ScriptExecutionDomain::Standalone; }
        // Owner thread only. True for the innermost native script dispatch on
        // this Runtime, including its hook, External and OnRelease. Never pass
        // a retained pointer. Null and calls outside dispatch return false.
        virtual bool IsInvokingScript(const IScript*) const { return false; }
        // Host-thread gameplay session. Prepare every initially active script before
        // OnCreate, commit their structural changes, then OnInitialized before ticks.
        // A failed begin releases all created instances and leaves execution disabled.
        virtual bool BeginExecution(std::string& error) { return SetScriptExecutionEnabled(true,error); }
        virtual bool EndExecution(std::string& error) { return SetScriptExecutionEnabled(false,error); }
        // Dispatch pending value events without evaluating components or advancing time.
        virtual void ProcessPendingEvents() { Update(0); }
        // Host thread. Borrowed state is stable until the next input/Host-frame
        // operation; gameplay scripts query it during their FixedUpdate/Update.
        virtual const RuntimeInputState& GetInputState() const {static const RuntimeInputState empty;return empty;}
        // Focused, unpaused gameplay accepts device state changes. Device discovery
        // remains available while unfocused. Repeat keydown does not repeat Pressed.
        virtual bool SubmitInputEvent(const RuntimeInputEvent&) {return false;}
        virtual void ResetInput() {}
        // Host only: call once after the complete fixed+variable gameplay frame,
        // not per viewport or per fixed substep. Held persists; edge/delta reset.
        virtual void CompleteInputFrame() {}
        // Host only: pause/resume reset input so stale presses cannot cross modes.
        virtual void SetInputEnabled(bool) {}
        // 主线程订阅，不持有监听者；销毁监听者前注销。事件在 Update 尾部派发。
        // 不回放注册前的事件；先订阅，再查询节点树。回调参数只在本次调用有效。
        virtual bool RegisterListener(IRuntimeListener* listener) = 0;
        virtual void UnregisterListener(IRuntimeListener* listener) = 0;
        // Update、Render、节点/组件遍历及事件回调内部返回 true；此时禁止同步加载场景。
        virtual bool IsExecuting() const = 0;
        // Borrowed prepared resource service; set before creating/loading animation instances.
        // The service must outlive this Runtime or be detached before it is destroyed.
        virtual void SetResourceProvider(IRuntimeResourceProvider*) {}
        virtual IRuntimeResourceProvider* GetResourceProvider() const { return nullptr; }
        // Owner-thread physics query. Synchronizes pending author transforms
        // without advancing time; succeeds only when a Collider is hit.
        virtual bool Raycast(IScene*,const WorldRay&,double maxDistance,PhysicsRaycastHit&,
            const PhysicsQuerySettings&,std::string& error) {error="Physics queries are unavailable";return false;}
        virtual IGameObject* InstantiateModel(IScene*, const ResourceReference&, IGameObject*, std::string& error) { error="Model instantiation is unavailable";return nullptr; }
        // Owner thread while idle or in a mutable script callback. Hierarchy
        // and authored fields are ready on return. Use Begin/EndConstruction
        // to set initial values before OnCreate. Inside callbacks activation
        // waits for the safe boundary. Mappings change only on success.
        // parent=nullptr denotes the scene root. All internal authored references
        // are remapped to fresh scene identities before any initialization runs.
        virtual IGameObject* InstantiatePrefabData(IScene*, const PrefabData&, IGameObject*,
            std::vector<PrefabObjectMapping>&, std::string& error) { error="Prefab instantiation is unavailable";return nullptr; }
        virtual IGameObject* InstantiatePrefab(IScene*, const ResourceReference&, IGameObject*,
            std::vector<PrefabObjectMapping>&, std::string& error) { error="Prefab instantiation is unavailable";return nullptr; }
        // Owner thread. Dynamic prefab nodes retain their original instance
        // root ID and template object ID across reparenting. Raw PrefabData has
        // no resource reference. False leaves all outputs untouched.
        bool GetPrefabOrigin(const IGameObject* object, ResourceReference& resource,
                             std::uint64_t& rootRuntimeId, std::uint64_t& sourceId) const {
            const auto* origins=dynamic_cast<const IPrefabOriginRuntime*>(this);
            return origins && origins->GetPrefabOrigin(object,resource,rootRuntimeId,sourceId);
        }
        // 完整宿主帧：Early → 每个 Fixed + Physics → Update → Animation → Late。
        // fixedStepCount 由宿主时钟计算；仅它推进模拟，Scene/Game 等视口不再推进。
        // 所有时间必须有限且非负；有固定步时 fixedDeltaSeconds 必须大于零。
        // 本帧新增组件先完成初始化，从下一帧开始接收帧回调。
        virtual void AdvanceFrame(float deltaSeconds, std::uint32_t fixedStepCount, float fixedDeltaSeconds) = 0;
        // 变量帧入口，等价于 AdvanceFrame(deltaSeconds, 0, 0)。
        virtual void Update(float deltaSeconds) = 0;
        // Explicit host fixed-step dispatch; editing and animation preview do not run player code.
        virtual void FixedUpdate(float fixedDeltaSeconds) {} // 有限且非负，单位秒。
        // 旧的无 View 帧入口不猜测窗口或游戏主相机。3D 绘制使用 CreateViewport/CreateOffscreenRenderer + RenderView。
        virtual void Render() = 0;
        // 不指定 parent 时创建可配置的临时对象；本帧挂入场景后才能初始化，
        // 默认由 EndFrame 回收未挂载对象。也可显式指定 parent（包括临时父节点）。
        // 跨 Runtime 或已销毁父节点返回 nullptr。
        // Runtime owns the result and its intrinsic Transform. Components and
        // local TRS can be configured immediately, including in OnInitialized.
        // During callbacks/traversal, Parent/Children are committed at the safe
        // operation boundary; they do not change while that callback is running.
        virtual IGameObject* CreateGameObject(const std::string& name, IGameObject* parent = nullptr) { return nullptr; }
        // Host-thread assembly scope, nestable. Structural APIs still commit normally;
        // initialization, simulation and rendering wait until the outer scope closes.
        // Use this around scene/model loading or configuration across several calls.
        virtual bool BeginConstruction(std::string& error) = 0;
        // Close the scope even on initialization failure. On rollback destroy partial
        // objects before closing it. A callback's scope commits after its safe boundary.
        virtual bool EndConstruction(std::string& error) = 0;
        // Host 每帧调用一次，放在所有逻辑步和 Scene/Game 视口处理之后。
        // 提交结构并回收无场景归属且未保留的子树。不推进时间，构建范围内暂缓回收。
        virtual bool EndFrame(std::string& error) = 0;
        // Host only. Bind the scene shown in the gameplay viewport and its
        // logical-pixel size and optional render-target size. A resize or
        // scene change cancels the current pointer capture. Pass nullptr to detach it.
        virtual void SetUIInputViewport(IScene*, Vector2, Vector2 renderedSize = {}) {}
        // Hit-test the Canvas preview shown by RenderView::UIPreviewObjectID.
        // Sizes and pointer coordinates use render-target pixels, top-left origin.
        // Set gameViewportSize to the Game render-target size to match its aspect.
        virtual std::uint64_t PickUIScreenPreview(IScene*, std::uint64_t, Vector2, Vector2, Vector2 gameViewportSize = {}) const { return 0; }
        // Geometry uses the same render-target pixel coordinates and layout as PickUIScreenPreview.
        virtual bool GetUIScreenPreviewGeometry(IScene*, std::uint64_t, Vector2, UIScreenPreviewGeometry&,
                                                Vector2 gameViewportSize = {}) const { return false; }
        // Host-only Play transition, outside Runtime callbacks and execution.
        // Parked authoring scenes retain object/component identities but are hidden from gameplay.
        // Previously borrowed authoring handles are unavailable until restoration.
        virtual bool ParkAuthoringScenes(const std::vector<std::uint64_t>&, std::string& error) {
            error = "Runtime does not support parking authoring scenes";
            return false;
        }
        // Restores authoring scenes in their previous relative order, ahead of any
        // remaining gameplay scenes. The host still owns gameplay-scene cleanup.
        virtual bool RestoreAuthoringScenes(std::string& error) {
            error = "Runtime does not support restoring authoring scenes";
            return false;
        }
        // Acquire on the owner thread after selecting the project backend. An
        // unavailable backend yields a null Cook and zero Format. The returned
        // function is thread-safe, uses no instance state and stays callable
        // while the Runtime module remains loaded. A copy keeps its original
        // backend after a settings change. Reacquire and key caches by Format.
        // A valid render mesh may have no usable triangle mesh or convex hull.
        // Unsupported shape types leave their corresponding output empty.
        virtual MeshCollisionCooker GetMeshCollisionCooker() const { return {}; }
        // Owner thread. A live gameplay module is borrowed until its Release
        // finishes. All instances are discoverable before any Initialize runs.
        virtual IModule* FindModule(const std::string&) { return nullptr; }
        template<typename ModuleType>
        ModuleType* FindModule(const std::string& name) {
            static_assert(std::is_base_of_v<IModule,ModuleType>);
            return dynamic_cast<ModuleType*>(FindModule(name));
        }
        // Idle host-thread publication. Replaces the specified script types
        // and the complete project module catalog in one transaction.
        virtual bool ReplaceGameLogicTypes(const std::vector<std::string>& removeScriptTypes,
            const std::vector<ScriptTypeRegistration>& scripts,
            const std::vector<GameModuleRegistration>& modules,std::string& error);

        // Owner thread only. Unregister borrowed listeners before destroying them.
        virtual bool RegisterLogListener(IRuntimeLogListener*) { return false; }
        virtual void UnregisterLogListener(IRuntimeLogListener*) {}
        // UTF-8 message. Calls made from a log listener are ignored.
        void Log(RuntimeLogLevel level, std::string_view message,
                 RuntimeSourceLocation location = RuntimeSourceLocation::current()) noexcept {
            WriteLog(level, message, location.file_name(), location.line());
        }

    private:
        virtual void WriteLog(RuntimeLogLevel, std::string_view, const char*, std::uint_least32_t) noexcept {}

    public:
        // Host only. Detach the handler before destroying its context. Null detaches.
        virtual void SetInputOutputHandler(InputOutputTarget, InputOutputHandler, void*) {}
        // Owner thread. Returns false if unavailable, unfocused, or rejected by the device.
        virtual bool SendInputOutput(const InputOutputCommand&) { return false; }
        // Logical pixels in the same coordinate space as MousePosition and Touches.
        // Both dimensions are zero while no gameplay viewport is bound.
        virtual Vector2 GetInputViewportSize() const { return {}; }
        // Host only. Submit actual presented content geometry; a null scene detaches it.
        virtual void SetInputViewportMetrics(IScene*,const RuntimeInputViewportMetrics&) {}
        virtual RuntimeInputViewportMetrics GetInputViewportMetrics() const { return {}; }
        // Main-thread registration. Unregister the borrowed listener before destruction.
        virtual bool RegisterInputViewportListener(IRuntimeInputViewportListener*) { return false; }
        virtual void UnregisterInputViewportListener(IRuntimeInputViewportListener*) {}
        // Gameplay view only. Local positions use Canvas units about the object's pivot, X right/Y up.
        // A valid inverse can return a position outside the rectangle during a drag.
        virtual bool ScreenPointToUILocal(std::uint64_t,Vector2,Vector2&) const { return false; }
        virtual bool UILocalPointToScreen(std::uint64_t,Vector2,Vector2&) const { return false; }
        virtual bool GetUIRectLocalBounds(std::uint64_t,Rect&) const { return false; }
        virtual bool HitTestUIRect(std::uint64_t,Vector2) const { return false; }
        // Claim a pointer on its Down event. The owner must be an active object in the gameplay UI.
        // Release when reading Up/Cancel. Runtime also drops ended and invalid captures at frame end.
        virtual bool CaptureUIPointer(RuntimePointerId,std::uint64_t) { return false; }
        virtual bool ReleaseUIPointer(RuntimePointerId,std::uint64_t) { return false; }
        virtual std::uint64_t GetUIPointerCapture(RuntimePointerId) const { return 0; }
        // Hosts pass their remaining fixed-step time divided by the fixed step.
        // Interpolates previous to current physics pose, with one fixed step of
        // display latency. The three-argument overload shows the current pose.
        virtual void AdvanceFrame(float deltaSeconds, std::uint32_t fixedStepCount,
                                  float fixedDeltaSeconds, float physicsInterpolationAlpha) {
            (void)physicsInterpolationAlpha;
            AdvanceFrame(deltaSeconds,fixedStepCount,fixedDeltaSeconds);
        }
        bool SetCursorMode(InputCursorMode mode) {
            InputOutputCommand command{InputOutputType::SetCursorMode};
            command.CursorMode=mode;
            return SendInputOutput(command);
        }
        bool WarpCursor(Vector2 position) {
            InputOutputCommand command{InputOutputType::WarpCursor};
            command.X=position.X; command.Y=position.Y;
            return SendInputOutput(command);
        }
        bool StartTextInput() { return SendInputOutput({InputOutputType::StartTextInput}); }
        bool StopTextInput() { return SendInputOutput({InputOutputType::StopTextInput}); }
        bool SetTextInputArea(Vector2 position, Vector2 size, std::int32_t cursor=0) {
            InputOutputCommand command{InputOutputType::SetTextInputArea};
            command.X=position.X; command.Y=position.Y; command.Width=size.X; command.Height=size.Y; command.Cursor=cursor;
            return SendInputOutput(command);
        }
        bool RumbleGamepad(InputDeviceId id, float low, float high, std::uint32_t durationMs) {
            InputOutputCommand command{InputOutputType::Rumble,id};
            command.Low=low; command.High=high; command.DurationMs=durationMs;
            return SendInputOutput(command);
        }
        bool RumbleGamepadTriggers(InputDeviceId id, float left, float right, std::uint32_t durationMs) {
            InputOutputCommand command{InputOutputType::RumbleTriggers,id};
            command.Low=left; command.High=right; command.DurationMs=durationMs;
            return SendInputOutput(command);
        }
        bool SetGamepadLed(InputDeviceId id, std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
            InputOutputCommand command{InputOutputType::SetLed,id};
            command.Red=red; command.Green=green; command.Blue=blue;
            return SendInputOutput(command);
        }
        bool EnableInputSensor(InputDeviceId id, bool enabled=true) {
            InputOutputCommand command{InputOutputType::EnableSensor,id};
            command.Enabled=enabled;
            return SendInputOutput(command);
        }
        // Owner thread, borrowed until unregistered. Null, duplicate and
        // shutdown registrations fail. Unregister before unloading the observer.
        virtual bool RegisterAnimatorOperationObserver(IRuntimeAnimatorOperationObserver*) = 0;
        virtual void UnregisterAnimatorOperationObserver(IRuntimeAnimatorOperationObserver*) = 0;
        // Owner thread. Snapshot with the resource revisions before starting
        // worker-side validation. Zero means no provider is available.
        virtual std::uint64_t GetResourceProviderGeneration() {return 0;}
    };

}

#define GET_MODULE(runtime, value, Name) ((value)=(runtime)->FindModule<I##Name>(#Name))

namespace GRuntime {
    inline bool IsPrefabAssemblyActive(const IGRuntime& runtime) {
        const auto* extension=dynamic_cast<const IPrefabOriginRuntime*>(&runtime);
        return extension && extension->IsPrefabAssemblyActive();
    }
}

#include "RuntimeAnimationApi.h"
#include "RuntimeScriptApi.h"
#include "RuntimePhysicsApi.h"
#include "RuntimeLightingApi.h"
#include "RuntimeUIApi.h"
#include "RuntimeTerrainVegetationApi.h"

#endif //__GRuntimeApi_h__
