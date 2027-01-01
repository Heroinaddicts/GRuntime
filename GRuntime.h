#pragma once
#include "Api/GRuntimeApi.h"
#include "Api/RuntimePropertyObserver.h"
#include "Api/RuntimeSceneStateApi.h"
#include "Api/RuntimeRenderPreload.h"
#include "Api/RuntimeWeatherApi.h"
#include "Api/RuntimeEnvironmentApi.h"
#include "Animation/AnimationResources.h"
#include "Renderer/RuntimeRenderWorkers.h"
#include "RuntimeNodeIndex.h"
#include "GRHIApi.h"
#include <deque>
#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <thread>
#include <typeindex>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace GRuntime {
class GameObjectState;
class Scene;
class TransformComponent;
class AnimatorComponent;
class ScriptComponent;
class ButtonComponent;
class RuntimePhysicsSystem;
class RenderResourceCache;
class RenderResourceLease;

class Runtime final : public IGRuntime, public IWeatherRuntime, public IEnvironmentRuntime,
                      public IPrefabOriginRuntime, public IDetachedObjectRetention, public IFixedStepRuntime,
                      public IRuntimeServiceRegistry, public IScriptDispatcher, public IPhysicsShapeQueries,
                      public IPhysicsBackendProbe, public IRuntimeSceneState, public IRenderResourcePreloader {
public:
    Runtime();
    ~Runtime() override;
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    IRuntimeViewport* CreateViewport(const NativeWindow&,IRuntimeResourceProvider*,std::string&) override;
    IRuntimeViewport* CreateOffscreenRenderer(std::uint32_t,std::uint32_t,IRuntimeResourceProvider*,std::string&) override;
    bool RequestRenderPreload(std::span<const RenderPreloadItem>,std::string&) override;
    IScene* CreateScene(const std::string& name) override;
    IGameObject* CreateGameObject(const std::string& name,IGameObject* parent=nullptr) override;
    bool DestroyScene(IScene* scene) override;
    bool ParkAuthoringScenes(const std::vector<std::uint64_t>&,std::string&) override;
    bool RestoreAuthoringScenes(std::string&) override;
    std::size_t GetSceneCount() const override { return _Scenes.size(); }
    IScene* GetScene(std::size_t index) const override;
    bool GetWeatherSettings(const IScene&,WeatherSettings&) const override;
    bool SetWeatherSettings(IScene&,const WeatherSettings&) override;
    bool GetWeatherState(const IScene&,WeatherState&) const override;
    bool SetTimeOfDay(IScene&,float hours) override;
    bool TransitionWeather(IScene&,const WeatherPreset&,float durationSeconds) override;
    bool TriggerLightning(IScene&,const WeatherLightning&) override;
    std::uint64_t SubscribeLightning(LightningCallback) override;
    void UnsubscribeLightning(std::uint64_t) override;
    bool AdvanceWeatherPreview(IScene&,float deltaSeconds) override;
    bool RegisterEnvironmentParameter(const EnvironmentParameterDefinition&) override;
    bool RegisterEnvironmentEffect(const EnvironmentEffectDescriptor&) override;
    bool UnregisterEnvironmentParameter(const std::string&) override;
    bool UnregisterEnvironmentEffect(const std::string&) override;
    std::vector<EnvironmentParameterDefinition> GetEnvironmentParameters() const override;
    std::vector<EnvironmentEffectDescriptor> GetEnvironmentEffects() const override;
    bool RegisterEnvironmentEvent(const EnvironmentEventDescriptor&) override;
    bool UnregisterEnvironmentEvent(const std::string&) override;
    std::vector<EnvironmentEventDescriptor> GetEnvironmentEvents() const override;
    bool GetEnvironmentSettings(const IScene&,EnvironmentSettings&) const override;
    bool SetEnvironmentSettings(IScene&,const EnvironmentSettings&) override;
    bool ResolveEnvironment(const IScene&,WorldPoint,EnvironmentSnapshot&) const override;
    bool EmitEnvironmentEvent(IScene&,const EnvironmentEvent&) override;
    std::uint64_t SubscribeEnvironmentEvents(EnvironmentEventCallback) override;
    void UnsubscribeEnvironmentEvents(std::uint64_t) override;
    bool AdvanceEnvironmentPreview(IScene&,float deltaSeconds) override;
    IGameObject* QueryGameObject(std::uint64_t id) const override;
    bool ReadSceneNodes(IScene*,std::span<const std::uint64_t>,std::vector<SceneNodeState>&,std::string&) const override;
    bool RemapSceneComponentReferences(SceneComponentState&,const SceneReferenceMapper&,std::string&) const override;
    bool GetSceneComponentScriptType(const SceneComponentState&,std::string&,std::string&) const override;
    bool ValidateSceneComponentResources(const SceneComponentState&,std::string&) const override;
    bool WriteSceneNodes(IScene*,std::span<const SceneNodeState>,const std::map<std::uint64_t,std::uint64_t>&,
        std::size_t&,std::string&) override;
    bool CollectSceneComponentResources(const SceneComponentState&,std::vector<ResourceReference>&,
        std::string&) const override;
    bool IsPrefabAssemblyActive() const override {return IsOwnerThread() && _PrefabAssemblyBase!=0;}
    bool RegisterObjectPropertyObserver(std::uint64_t,IRuntimePropertyObserver*) override;
    void UnregisterObjectPropertyObserver(std::uint64_t,IRuntimePropertyObserver*) override;
    bool RegisterAnimatorOperationObserver(IRuntimeAnimatorOperationObserver*) override;
    void UnregisterAnimatorOperationObserver(IRuntimeAnimatorOperationObserver*) override;
    bool IsDispatchingAnimatorOperation() const {return _DispatchingAnimatorOperation;}
    template<class Fill>
    void ReportAnimatorOperation(const IAnimatorComponent& animator,AnimatorOperationKind kind,Fill fill) noexcept {
        if(_AnimatorObservers.empty()||_DispatchingAnimatorOperation||_ShuttingDown||!IsOwnerThread())return;
        if((kind==AnimatorOperationKind::SetSpeed||kind==AnimatorOperationKind::SetLoop)&&
           (_RestoringAnimatorSettings==animator.GetGameObject()||
            (_PrefabAssemblyBase&&animator.GetGameObject()->GetInstanceID()>_PrefabAssemblyBase)))return;
        try {
            AnimatorOperation op;
            op.Kind=kind;
            const auto* object=animator.GetGameObject();
            if(const auto* scene=object->GetScene())op.SceneID=scene->GetInstanceID();
            op.ObjectID=object->GetInstanceID();
            op.ComponentInstanceID=animator.GetComponentInstanceID();
            fill(op);
            DispatchAnimatorOperation(op);
        } catch(...) {
            // Observation cannot change a committed operation's return value.
        }
    }
    void ReportAnimatorOperation(const IAnimatorComponent& animator,AnimatorOperationKind kind) noexcept {
        ReportAnimatorOperation(animator,kind,[](AnimatorOperation&){});
    }
    bool SynchronizePhysics(std::string&) override;
    MeshCollisionCooker GetMeshCollisionCooker() const override;
    void MarkObjectPropertiesChanged(std::uint64_t objectID, RuntimePropertyChange change);
    // Internal matrix cache clock. Mutations advance it synchronously, before
    // deferred Editor events, so every query observes the committed hierarchy.
    std::uint64_t GetTransformEpoch() const {return _TransformEpoch;}
    void InvalidateTransforms();
    std::uint64_t GetPresentationEpoch() const { return _PresentationEpoch; }
    void InvalidatePresentationTransforms();
    bool HasPresentationOverrides() const {return _PresentationOverrideCount!=0;}
    void TrackPresentationOverride(bool active) {
        if(active)++_PresentationOverrideCount;
        else --_PresentationOverrideCount;
    }
    // Shared once per host frame; rendering two views never advances this clock.
    Vector4 GetShaderTime() const;
    // Internal factory metadata: inherited IComponent no-op hooks do not need
    // a frame visit. Inaccessible/ambiguous user overrides stay conservative.
    static constexpr std::uint8_t UpdateTick=1,FixedTick=2,EarlyTick=4,LateTick=8,AllTicks=15;
    template<typename Implementation> static constexpr std::uint8_t ComponentTickMask() {
        std::uint8_t mask=0;
        if constexpr(requires { &Implementation::Update; }) {
            if constexpr(!std::is_same_v<decltype(&Implementation::Update),decltype(&IComponent::Update)>)mask|=1;
        }else mask|=1;
        if constexpr(requires { &Implementation::FixedUpdate; }) {
            if constexpr(!std::is_same_v<decltype(&Implementation::FixedUpdate),decltype(&IComponent::FixedUpdate)>)mask|=2;
        }else mask|=2;
        if constexpr(requires { &Implementation::EarlyUpdate; }) {
            if constexpr(!std::is_same_v<decltype(&Implementation::EarlyUpdate),decltype(&IComponent::EarlyUpdate)>)mask|=EarlyTick;
        }else mask|=EarlyTick;
        if constexpr(requires { &Implementation::LateUpdate; }) {
            if constexpr(!std::is_same_v<decltype(&Implementation::LateUpdate),decltype(&IComponent::LateUpdate)>)mask|=LateTick;
        }else mask|=LateTick;
        return mask;
    }
    void RegisterAnimationComponent(std::uint64_t objectID,const IComponent*);
    void UnregisterAnimationComponent(std::uint64_t objectID,const IComponent*);
    void RegisterComponentTick(std::uint64_t objectID,std::uint8_t mask);
    void UnregisterComponentTick(std::uint64_t objectID,std::uint8_t mask);
    void RegisterScriptIdentity(std::uint64_t objectID,std::uint64_t instanceID);
    void UnregisterScriptIdentity(std::uint64_t objectID,std::uint64_t instanceID);
    std::vector<std::pair<std::uint64_t,std::uint64_t>> SnapshotScriptIdentities() const;

    void CheckObservedScriptProperties(std::uint64_t objectID);
    void MarkNativeScriptPropertiesChanged() {if(!_PropertyObservations.empty())_ObservedScriptFieldsDirty=true;}
    const RuntimeProjectSettings& GetProjectSettings() const override { return _ProjectSettings; }
    bool IsPhysicsBackendAvailable(PhysicsBackend, std::string& error) const override;
    bool CanApplyProjectSettings(const RuntimeProjectSettings&,std::string&) const override;
    bool SetProjectSettings(const RuntimeProjectSettings&,std::string&) override;
    IGameObject* FindGameObjectWithTag(const std::string&,const IScene* = nullptr) const override;
    std::vector<IGameObject*> FindGameObjectsWithTag(const std::string&,const IScene* = nullptr) const override;
    const std::string& TagName(std::uint64_t) const;
    bool SetObjectTag(GameObjectState&,std::uint64_t);
    void ForgetObjectTag(const GameObjectState&);
    std::vector<BuiltinComponentInfo> GetBuiltinComponentTypes() const override;
    IComponent* AddBuiltinComponent(IGameObject*,const std::string&,std::string&) override;
    bool RemoveBuiltinComponent(IGameObject*,const std::string&,std::string&) override;
    bool RegisterScriptType(const ScriptTypeRegistration&,std::string&) override;
    bool ReplaceScriptTypes(const std::vector<std::string>&,const std::vector<ScriptTypeRegistration>&,std::string&) override;
    bool ReplaceGameLogicTypes(const std::vector<std::string>&,const std::vector<ScriptTypeRegistration>&,
        const std::vector<GameModuleRegistration>&,std::string&) override;
    IModule* FindModule(const std::string&) override;
    bool UnregisterScriptType(const std::string&,std::string&) override;
    std::vector<ScriptTypeInfo> GetScriptTypes() const override;
    bool BindSceneObjectIdentity(IGameObject*,std::uint64_t,std::string&) override;
    IGameObject* QuerySceneObjectByFileID(const IScene*,std::uint64_t) const override;
    bool GetSceneObjectFileID(const IGameObject*,std::uint64_t&) const override;
    bool BindSceneObjectIdentities(IScene*,const std::vector<SceneObjectIdentity>&,std::string&) override;
    bool SetSceneComponentIdentities(IScene*,const std::vector<SceneComponentIdentity>&,std::string&) override;
    bool BindAuthoringIdentities(IScene*,const std::vector<SceneObjectIdentity>&,
        const std::vector<SceneComponentBinding>&,std::string&);
    IComponent* QuerySceneComponentByFileID(const IScene*,std::uint64_t) const override;
    bool GetSceneComponentFileID(const IComponent*,std::uint64_t&) const override;
    bool IsComponentType(const IComponent*,const std::string&) const override;
    IComponent* NormalizeComponent(const IComponent*) const;
    void TrackComponentAddress(const IComponent* component,std::uint64_t objectID) noexcept;
    void ForgetComponentAddress(const IComponent* component) noexcept;
    void InvalidateScriptComponentReferences(IComponent*);
    void InvalidateNativeScriptReferences(ScriptComponent*);
    void ForgetSceneComponentIdentity(const IComponent*);
    void InvalidateScriptObjectReferences(IGameObject*);
    void InvalidateDetachedScriptReferences(Scene*);
    void RefreshScriptObjectReferences();
    void ForgetSceneObjectIdentity(std::uint64_t);
    IScriptComponent* AddScriptComponent(IGameObject*,const std::string&,const ResourceReference&,std::uint64_t,std::string&) override;
    bool RemoveScriptComponent(IGameObject*,std::uint64_t,std::string&) override;
    bool SetScriptExecutionEnabled(bool,std::string&) override;
    bool SetScriptExecutionDomain(ScriptExecutionDomain,std::string&) override;
    ScriptExecutionDomain GetScriptExecutionDomain() const override {return _ScriptDomain;}
    bool IsInvokingScript(const IScript*) const override;
    bool InvokeScript(const IScript*,const std::function<void(IScript&)>&,std::string&) override;
    bool PostScript(const IScript*,std::function<void(IScript&)>,std::string&) override;
    bool IsScriptExecutionEnabled() const override {return _ScriptExecutionEnabled;}
    bool BeginExecution(std::string&) override;
    bool EndExecution(std::string&) override;
    ScriptComponent* ExchangeInvokingScript(ScriptComponent* value) {auto* previous=_InvokingScript;_InvokingScript=value;return previous;}
    ScriptComponent* GetInvokingScript() const {return _InvokingScript;}
    void DropPhysicsSubscriptions(std::uint64_t objectID,std::uint64_t componentID);
    void DropUISubscriptions(std::uint64_t objectID, std::uint64_t componentID) noexcept;
    bool Raycast(IScene*,const WorldRay&,double,PhysicsRaycastHit&,const PhysicsQuerySettings&,std::string&) override;
    using IPhysicsShapeQueries::CastShape;
    bool CastShape(IScene*, const PhysicsQueryShape&, Vector3d, std::vector<PhysicsShapeHit>&,
                   const PhysicsQuerySettings&, std::string&) override;
    void ProcessPendingEvents() override;
    bool BeginConstruction(std::string&) override;
    bool EndConstruction(std::string&) override;
    bool EndFrame(std::string&) override;
    bool HoldDetachedObject(IGameObject*,bool,std::string&) override;
    bool IsStartingScripts() const {return _StartingScripts;}
    const RuntimeInputState& GetInputState() const override {return _Input;}
    bool SubmitInputEvent(const RuntimeInputEvent&) override;
    void ResetInput() override;
    void CompleteInputFrame() override;
    void SetInputEnabled(bool) override;
    void SetInputOutputHandler(InputOutputTarget,InputOutputHandler,void*) override;
    bool SendInputOutput(const InputOutputCommand&) override;
    Vector2 GetInputViewportSize() const override { return _InputViewport.ContentRect.Size; }
    RuntimeInputViewportMetrics GetInputViewportMetrics() const override { return _InputViewport; }
    void SetInputViewportMetrics(IScene*,const RuntimeInputViewportMetrics&) override;
    bool RegisterInputViewportListener(IRuntimeInputViewportListener*) override;
    void UnregisterInputViewportListener(IRuntimeInputViewportListener*) override;
    bool ScreenPointToUILocal(std::uint64_t,Vector2,Vector2&) const override;
    bool UILocalPointToScreen(std::uint64_t,Vector2,Vector2&) const override;
    bool GetUIRectLocalBounds(std::uint64_t,Rect&) const override;
    bool HitTestUIRect(std::uint64_t,Vector2) const override;
    bool CaptureUIPointer(RuntimePointerId,std::uint64_t) override;
    bool ReleaseUIPointer(RuntimePointerId,std::uint64_t) override;
    std::uint64_t GetUIPointerCapture(RuntimePointerId) const override;
    RuntimeInputViewportMetrics InputViewportForScene(const IScene& scene) const {
        return scene.GetInstanceID() == _UIInputSceneID ? _InputViewport : RuntimeInputViewportMetrics{};
    }
    void SetUIInputViewport(IScene*, Vector2, Vector2) override;
    std::uint64_t PickUIScreenPreview(IScene*, std::uint64_t, Vector2, Vector2, Vector2) const override;
    bool GetUIScreenPreviewGeometry(IScene*, std::uint64_t, Vector2, UIScreenPreviewGeometry&, Vector2) const override;
    const std::set<std::uint64_t>& UICanvasObjects() const { return _UICanvasObjects; }
    void RegisterUICanvas(std::uint64_t id) { _UICanvasObjects.insert(id); }
    void UnregisterUICanvas(std::uint64_t id) { _UICanvasObjects.erase(id); }
    void RegisterUIButton(ButtonComponent* button) { _UIButtons.insert(button); }
    void UnregisterUIButton(ButtonComponent* button) { _UIButtons.erase(button); }
    ButtonComponent* FindUIButton(std::uint64_t objectID, std::uint64_t componentID) const;
    const ScriptTypeRegistration* FindScriptType(const std::string&) const;
    const ScriptTypeRegistration* FindScriptType(const std::type_info&) const;
    void NotifyScriptError(IGameObject*,const std::string&);
    bool RegisterListener(IRuntimeListener* listener) override;
    void UnregisterListener(IRuntimeListener* listener) override;
    bool RegisterFixedStepListener(IFixedStepListener*) override;
    void UnregisterFixedStepListener(IFixedStepListener*) override;
    bool RegisterRuntimeService(std::string_view,IRuntimeService*) override;
    void UnregisterRuntimeService(std::string_view,IRuntimeService*) override;
    IRuntimeService* FindRuntimeService(std::string_view) const override;
    bool RegisterLogListener(IRuntimeLogListener* listener) override;
    void UnregisterLogListener(IRuntimeLogListener* listener) override;
    bool IsExecuting() const override { return _Depth != 0 || _Updating || _Flushing || _InitializingComponents || _EndingFrame; }
    bool IsOwnerThread() const noexcept {return std::this_thread::get_id()==_OwnerThread;}
    void AdvanceFrame(float deltaSeconds,std::uint32_t fixedStepCount,float fixedDeltaSeconds) override;
    void AdvanceFrame(float deltaSeconds,std::uint32_t fixedStepCount,float fixedDeltaSeconds,float physicsInterpolationAlpha) override;
    void Update(float deltaSeconds) override;
    void FixedUpdate(float fixedDeltaSeconds) override;
    void Render() override;
    void SetResourceProvider(IRuntimeResourceProvider*) override;
    IRuntimeResourceProvider* GetResourceProvider() const override {return _AnimationResources.GetProvider();}
    struct AppearanceResources& AppearanceCache();
    std::uint64_t GetResourceProviderGeneration() override;
    void ResetAppearanceCache() { _AppearanceCache.reset(); }
    IGameObject* InstantiateModel(IScene*,const ResourceReference&,IGameObject*,std::string&) override;
    IGameObject* InstantiatePrefabData(IScene*,const PrefabData&,IGameObject*,std::vector<PrefabObjectMapping>&,std::string&) override;
    IGameObject* InstantiatePrefab(IScene*,const ResourceReference&,IGameObject*,std::vector<PrefabObjectMapping>&,std::string&) override;
    bool GetPrefabOrigin(const IGameObject*,ResourceReference&,std::uint64_t&,std::uint64_t&) const override;
    AnimationResources& GetAnimationResources() {return _AnimationResources;}
    void SetAnimationBindingOwners(std::uint64_t owner,const std::vector<AnimationNodeBinding>& oldBindings,
        const std::set<std::uint64_t>& newTargets);
    void SetSkinAnimatorReference(std::uint64_t owner,std::uint64_t oldAnimator,std::uint64_t newAnimator);
    void ForgetObjectAnimationBindings(std::uint64_t objectID);
    void ForgetAnimatorReferences(std::uint64_t objectID);
    bool DispatchAnimatorIK(AnimatorComponent&,std::uint32_t);
    bool QueueAnimation(AnimatorComponent&,const AnimationNotification&);
    bool QueueRootMotion(AnimatorComponent&,const RootMotionNotification&);

    GameObjectState* Find(IGameObject* object) const;
    GameObjectState* Find(std::uint64_t id) const;
    IGameObject* CreateObject(Scene* scene, const std::string& name, IGameObject* parent);
    bool RequestDestroy(GameObjectState* object, bool scene);
    bool RequestReparent(GameObjectState* child, GameObjectState* parent, bool keepWorld);
    bool RequestRemoveComponent(GameObjectState* object, IComponent* component, std::uint64_t serial);
    bool IsUsable(const GameObjectState* object) const;
    bool IsInScene(const GameObjectState* object) const;
    bool IsParked(const GameObjectState* object) const;
    void QueueComponentInitialization(GameObjectState&,std::uint64_t serial);
    void QueueObjectInitialization(GameObjectState&,bool recursive);
    void QueueScriptInitialization(ScriptComponent&);
    bool CommitScriptActivations(std::string& error) {return InitializePendingComponents(error,true);}
    void BeginOperation() { ++_Depth; }
    void EndOperation() noexcept;
    void Notify(GameObjectState& object,SceneNodeEventType type,const char* component="",std::uint64_t oldParent=0,
        bool rendererMaterialsOnly=false);
    bool IsShuttingDown() const { return _ShuttingDown; }
    bool IsConstructing() const { return _ConstructionDepth!=0; }
    bool PreparePhysics(std::string& error);
    const RuntimePhysicsSystem* GetPreparedPhysics() const { return _PhysicsSystem; }
    void ResetPhysics(bool releaseSystem = false);
    void InvalidatePhysicsTransform(const GameObjectState& object);
    void ResetPhysicsPresentation(std::uint64_t scene, const GameObjectState* subtree=nullptr);

private:
    bool EnsurePhysicsBackend(std::string& error) const;
    void DiscardPhysicsBackend();
    bool EnsurePhysicsSystem(std::string& error);
    IGameObject* AssemblePrefab(IScene*,const PrefabData&,const ResourceReference&,IGameObject*,
                               std::vector<PrefabObjectMapping>&,std::string&);
    void NotifyTransformChange(GameObjectState& object);
    void RecordNodeChange(GameObjectState& object,SceneNodeEventType type,const char* component,
        std::uint64_t oldParent,bool builtinTransform=false);
    void AdvanceFrameInternal(float deltaSeconds,std::uint32_t fixedStepCount,float fixedDeltaSeconds,
                              float alpha,bool collapseHistory);
    void PresentPhysicsTransforms(float alpha,bool collapseHistory);
    void ReleasePhysicsScene(std::uint64_t scene);
    void NotifyPhysicsChange(const GameObjectState& object, SceneNodeEventType type, const char* component);
    void WriteLog(RuntimeLogLevel level, std::string_view message, const char* file,
                  std::uint_least32_t line) noexcept override;

    enum class CommandType { Attach, Reparent, DestroyObject, DestroyScene, RemoveComponent };
    struct Command {
        CommandType Type;
        std::uint64_t ObjectID;
        std::uint64_t ParentID = 0;
        bool KeepWorld = true;
        IComponent* Component = nullptr;
        std::uint64_t Serial = 0;
    };
    struct EventRecord {
        std::uint64_t Sequence;
        SceneNodeEvent Event;
        bool BuiltinTransform=false;
    };
    struct InitializationRecord { std::uint64_t ObjectID; std::uint64_t Serial; };
    struct Listener { IRuntimeListener* Pointer; std::uint64_t AfterSequence; std::uint64_t AfterAnimationSequence=0; };
    struct AnimationRecord {
        std::uint64_t Sequence=0,ObjectID=0,Serial=0,Version=0;
        bool Motion=false;
        AnimationNotification Event;
        RootMotionNotification RootMotion;
    };
    GRHI::IDevice* RenderDevice(std::string& error);
    void ReleaseGraphics();
    std::uint64_t NextID();
    bool RegisterNode(GameObjectState& state);
    bool ReparentNow(GameObjectState& child, GameObjectState* parent, bool keepWorld);
    bool CanReparent(GameObjectState& child, GameObjectState* parent, bool keepWorld, Mat4d* local = nullptr) const;
    void DestroyNow(GameObjectState& state);
    void FlushCommands() noexcept;
    void DispatchEvents();
    void RefreshObservedScriptProperties();
    void DispatchObjectPropertyChanges();
    void DispatchAnimationEvents();
    AnimatorComponent* ResolveAnimation(const AnimationRecord&) const;
    bool QueueAnimationRecord(AnimatorComponent&,AnimationRecord);
    void RenderWorld();
    void ResetUIPointer();
    enum class UIInputPointer { None,Mouse,Touch,Pen };
    void QueueUIPointer(UIInputPointer,InputDeviceId,InputContactId,Vector2,bool down,bool canceled=false);
    void PublishInputPointer(RuntimePointerId,InputPointerPhase,Vector2,std::uint64_t);
    void CancelInputPointers();
    void CompleteInputPointers();
    bool IsInputUIOwner(std::uint64_t) const;
    bool SubmitDeviceInput(const RuntimeInputEvent&);
    bool SubmitTouchInput(const RuntimeInputEvent&);
    bool SubmitPenInput(const RuntimeInputEvent&);
    void ClearDeviceInputOnFocusLoss();
    void CompleteDeviceInputFrame();
    void ResetInputOutputs();
    void LoseInputFocus();
    void DispatchUIPointer();
    struct FrameComponent {
        std::uint64_t ObjectID=0,Serial=0;
        std::uint8_t Mask=0;
        bool Animation=false,Skipped=false;
    };
    std::vector<FrameComponent> SnapshotFrameComponents(bool fixedOnly) const;
    IComponent* ResolveFrameComponent(const FrameComponent&) const;
    void RecoverCallbackConstruction(FrameComponent&,IComponent&,std::size_t expectedDepth);
    void TickComponentPhase(std::vector<FrameComponent>&,std::uint8_t,float);
    friend class ScriptComponent;
    friend class Scene;
    friend class RenderTransaction;
    friend class MeshRendererComponent;
    std::uint64_t RegisterScriptLifetime(IScript*,ScriptComponent&);
    void EndScriptLifetime(IScript*,std::uint64_t) noexcept;
    void DiscardScriptPosts(std::uint64_t lifetime=0) noexcept;
    void DispatchScriptPosts(std::uint64_t through);
    ScriptComponent* ResolveScriptTarget(const IScript*,bool posting) const;
    void TickFixedStep(std::vector<FrameComponent>&,float);
    void DispatchFixedStep(const FixedStepEvent&,std::uint64_t lastListener,bool after) noexcept;
    void ReportFixedStepError(const char* phase,const char* reason) noexcept;
    void TickAnimationPhase(std::vector<FrameComponent>&,float);
    bool ReplaceTypeCatalog(const std::vector<std::string>&,const std::vector<ScriptTypeRegistration>&,
        const std::vector<GameModuleRegistration>*,std::string&);
    bool SetScriptExecutionState(bool,std::string&);
    bool StartGameModules(std::string&);
    void StopGameModules() noexcept;
    void TickGameModulePhase(std::uint8_t phase,float deltaSeconds);
    void NotifyGameModuleError(const std::string& module,const char* phase,const char* error) noexcept;
    void FinishTickNotifications();
    Scene* FindWeatherScene(const IScene&) const;
    static void AdvanceSceneWeather(Scene&,float deltaSeconds);
    static void AdvanceSceneLightning(Scene&,float deltaSeconds);
    void AdvanceWeather(float deltaSeconds);
    void DispatchWeatherEvents();
    void AdvanceEnvironment(float deltaSeconds);
    static void AdvanceSceneEnvironment(Scene&,float deltaSeconds);
    void InvalidateEnvironmentViews();
    bool QueueEnvironmentEvent(const Scene&,EnvironmentEvent);
    void DispatchEnvironmentEvents(std::uint64_t throughSequence);
    bool StartWeatherLightning(Scene&,const WeatherLightning&,bool legacy);
    bool StepPhysics(float deltaSeconds);
    bool InitializePendingComponents(std::string& error,bool allowScripts,bool initialSession=false);
    bool DispatchScriptsPrepared(std::string& error);
    void NotifyInitializationError(GameObjectState&,IComponent&,const std::string&);
    std::vector<Scene*> _Scenes;
    std::vector<Scene*> _ParkedScenes;
    struct LightningListener {
        std::shared_ptr<LightningCallback> Callback;
        std::uint64_t AfterSequence;
    };
    struct LightningRecord {
        std::uint64_t SceneID;
        WeatherLightningEvent Event;
    };
    std::map<std::uint64_t,LightningListener> _LightningListeners;
    std::deque<LightningRecord> _LightningEvents;
    std::uint64_t _NextLightningListener=0,_LightningSequence=0;
    std::map<std::string,EnvironmentParameterDefinition,std::less<>> _EnvironmentParameters;
    std::map<std::string,EnvironmentEffectDescriptor,std::less<>> _EnvironmentEffects;
    std::map<std::string,EnvironmentEventDescriptor,std::less<>> _EnvironmentEventTypes;
    struct EnvironmentListener {
        std::shared_ptr<EnvironmentEventCallback> Callback;
        std::uint64_t AfterSequence;
    };
    struct EnvironmentRecord {
        std::uint64_t SceneID;
        EnvironmentEvent Event;
    };
    std::map<std::uint64_t,EnvironmentListener> _EnvironmentListeners;
    std::deque<EnvironmentRecord> _EnvironmentEvents;
    std::uint64_t _NextEnvironmentListener=0,_EnvironmentEventSequence=0;
    RuntimeNodeIndex _Nodes;
    // Materialized only on the first address lookup. IDs are hints, never
    // permission to dereference a pointer supplied by a script.
    using ComponentOwners=std::unordered_map<const IComponent*,std::uint64_t>;
    mutable std::unique_ptr<ComponentOwners> _ComponentOwners;
    struct TickCounts {std::size_t Variable=0,Fixed=0,Early=0,Late=0;};
    std::map<std::uint64_t,TickCounts> _TickObjects;
    std::map<std::uint64_t,std::size_t> _AnimationObjects;
    // Non-owning, stable IDs. A changed bone/Animator can affect a renderer
    // outside its own hierarchy, so track which objects actually reference it.
    using AnimationReferenceIndex=std::map<std::uint64_t,std::set<std::uint64_t>>;
    AnimationReferenceIndex _AnimatorsByBone;
    AnimationReferenceIndex _SkinsByAnimator;
    // Allocate only for scenes that explicitly register a follow link or a driver.
    struct DeformationLinks {
        AnimationReferenceIndex Followers;
        std::map<std::uint64_t,std::uint64_t> Drivers; // renderer -> optional Animator
    };
    std::unique_ptr<DeformationLinks> _Deformations;
    bool _ApplyingRenderChanges = false;
    void EvaluateMorphDrivers();
    void ForgetMeshLinks(std::uint64_t objectID, const struct SurfaceBinding* oldBinding);
    void ForgetDriverAnimator(std::uint64_t animatorID);
    bool AffectsAnimationBindings(const GameObjectState& root,bool descendants) const;
    void ForgetAnimationReferences(std::uint64_t target,bool forgetBoneBindings);
    std::set<std::pair<std::uint64_t,std::uint64_t>> _ScriptIdentities;

    RuntimeProjectSettings _ProjectSettings;
    mutable bool _PhysicsBackendReady = false;
    std::uint64_t _PhysicsBackendRevision = 0;
    std::map<std::uint64_t,std::string> _TagNames{{0,"Untagged"}};
    std::map<std::string,std::uint64_t> _TagIDs{{"Untagged",0}};
    std::map<std::uint64_t,std::set<std::uint64_t>> _TaggedObjects;
    std::map<IGameObject*,GameObjectState*> _ByPointer;
    std::set<std::uint64_t> _DetachedObjects;
    std::deque<Command> _Commands;
    std::deque<InitializationRecord> _PendingInitializations;
    std::deque<InitializationRecord> _ParkedInitializations;
    std::deque<EventRecord> _Events;
    std::vector<std::pair<std::uint64_t,RenderChangeEvent>> _RenderChangeEvents;
    bool _HasRenderPreparation=false;
    std::deque<AnimationRecord> _AnimationEvents;
    std::uint64_t _AnimationSequence=0;
    std::map<std::uint64_t,Listener> _Listeners;
    std::map<std::string,IRuntimeService*,std::less<>> _RuntimeServices;
    std::map<std::uint64_t,IFixedStepListener*> _FixedStepListeners;
    std::uint64_t _NextFixedStepListener=0;
    std::uint64_t _FixedStepSequence=0;
    bool _FixedStepFailed=false;
    const std::thread::id _OwnerThread = std::this_thread::get_id();
    std::map<std::uint64_t,IRuntimeLogListener*> _LogListeners;
    std::uint64_t _NextLogListener = 0;
    bool _DispatchingLog = false;
    void DispatchAnimatorOperation(const AnimatorOperation&);
    std::vector<IRuntimeAnimatorOperationObserver*> _AnimatorObservers;
    bool _DispatchingAnimatorOperation=false;
    const IGameObject* _RestoringAnimatorSettings=nullptr;
    struct ObjectPropertyObservation {
        std::uint64_t SceneID=0;
        std::map<IRuntimePropertyObserver*,std::uint64_t> Observers;
        std::map<std::uint64_t,std::map<std::string,ScriptValue>> ScriptFields;
        RuntimePropertyChange Pending=RuntimePropertyChange::None;
    };
    std::map<std::uint64_t,ObjectPropertyObservation> _PropertyObservations;
    std::uint64_t _NextPropertyObserver=0;
    std::uint64_t _TransformEpoch=1;
    std::uint64_t _PresentationEpoch=1;
    std::size_t _PresentationOverrideCount=0;
    bool _ReadingObservedProperties=false;
    bool _ObservedScriptFieldsDirty=false;
    std::uint64_t _NextID = 0;
    std::uint64_t _EventSequence = 0;
    std::uint64_t _NextListener = 0;
    std::size_t _Depth = 0;
    std::size_t _ConstructionDepth = 0;
    std::uint64_t _PrefabAssemblyBase = 0; // Highest pre-existing object ID.
    bool CanAssemblePrefab() const;
    bool OwnsConstructionScope() const;
    struct PendingPrefab {
        std::vector<PrefabObjectMapping> Nodes;
        bool Failed=false;
    };
    std::map<std::uint64_t,PendingPrefab> _PendingPrefabs;
    void FinishPrefabInitialization(bool complete);
    std::uint64_t _NextAuthoringBatch = 0;
    std::uint64_t _ConstructionAuthoringBatch = 0;
    std::uint64_t _CommandAuthoringBatch = 0;
    bool _Flushing = false;
    bool _Updating = false;
    void AdvanceShaderClock(float deltaSeconds);
    void PauseShaderClock();
    double _ShaderElapsedSeconds=0;
    float _ShaderDeltaSeconds=0;
    std::chrono::steady_clock::time_point _ShaderClockSample=std::chrono::steady_clock::now();
    bool _ShuttingDown = false;
    bool _ScriptExecutionEnabled = false;
    ScriptExecutionDomain _ScriptDomain = ScriptExecutionDomain::Standalone;
    bool _StartingScripts = false;
    bool _InitializingComponents = false;
    bool _EndingFrame = false;
    bool _InputEnabled = false;
    RuntimeInputState _Input;
    std::array<bool,static_cast<std::size_t>(InputKey::Count)> _InputHeldKeys{};
    struct InputOutputBinding { InputOutputHandler Handler=nullptr; void* Context=nullptr; };
    InputOutputBinding _InputWindowOutput, _InputDeviceOutput;
    std::set<std::uint64_t> _UICanvasObjects;
    std::set<ButtonComponent*> _UIButtons;
    struct UIPointerEdge { Vector2 Position; bool Down; bool Canceled; };
    std::vector<UIPointerEdge> _UIPointerEdges;
    UIInputPointer _UIPointerSource=UIInputPointer::None;
    InputDeviceId _UIPointerDevice=0;
    InputContactId _UIPointerContact=0;
    std::uint64_t _UIInputSceneID = 0;
    RuntimeInputViewportMetrics _InputViewport;
    std::map<std::uint64_t,IRuntimeInputViewportListener*> _InputViewportListeners;
    std::uint64_t _NextInputViewportListener=0;
    bool _NotifyingInputViewport=false;
    struct LiveInputPointer { RuntimePointerId Id; Vector2 Position; };
    struct InputPointerCapture { RuntimePointerId Id; std::uint64_t Owner; };
    std::vector<LiveInputPointer> _LiveInputPointers;
    std::vector<InputPointerCapture> _InputPointerCaptures;
    std::uint64_t _UIPressedObjectID = 0, _UIPressedComponentID = 0;
    std::map<std::string,ScriptTypeRegistration> _ScriptTypes;
    // Only the synchronous borrow lookup uses native addresses. Queued work
    // refers to an object, a component slot and a particular factory lifetime.
    struct PostedScript {
        std::uint64_t ObjectID,ComponentID,Lifetime;
        std::function<void(IScript&)> Invoke;
    };
    // Index by the public component base so a lookup can compare an unknown
    // borrow without dereferencing it or downcasting an expired address.
    std::map<const IComponent*,ScriptComponent*> _ScriptByNative;
    std::map<std::uint64_t,PostedScript> _ScriptPosts;
    std::uint64_t _NextScriptLifetime=0,_NextScriptPost=0;
    bool _DiscardingScriptPosts=false;
    std::map<std::string,GameModuleRegistration> _GameModuleTypes;
    struct ActiveGameModule {
        const GameModuleRegistration* Registration;
        IModule* Instance=nullptr;
        bool ReleaseNeeded=false,Faulted=false;
    };
    std::vector<ActiveGameModule> _ActiveGameModules;
    struct ObjectIdentity {std::uint64_t SceneID=0,FileID=0;};
    std::map<std::uint64_t,ObjectIdentity> _ObjectFileIDs;
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::uint64_t> _SceneObjectIDs;
    struct ComponentIdentity {std::uint64_t SceneID=0,FileID=0,ObjectID=0,InstanceID=0;};
    std::map<const IComponent*,ComponentIdentity> _ComponentFileIDs;
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::pair<std::uint64_t,std::uint64_t>> _SceneComponentIDs;
    AnimationResources _AnimationResources;
    std::shared_ptr<struct AppearanceResources> _AppearanceCache;
    GRHI::GRHIApi* _RenderApi=nullptr;
    GRHI::IDevice* _RenderDevice=nullptr;
    std::map<IRuntimeResourceProvider*,RenderResourceCache*> _RenderResourceCaches;
    void CancelRenderPreloads();
    std::uint64_t _LastSkinBoundsMeshIdentity=0;
    friend class RenderResourceLease;
    friend class Renderer;
    friend class TransformComponent;
    RuntimePhysicsSystem* _PhysicsSystem=nullptr;
    ScriptComponent* _InvokingScript=nullptr;
    std::string _LastPhysicsError;
    RuntimeRenderWorkers& GetRenderWorkers() noexcept {return _RenderWorkers;}
    RuntimeRenderWorkers _RenderWorkers;
};

// 所有回调与树/组件遍历共用一个屏障。退出最外层后再执行结构命令。
class RuntimeOperation {
public:
    explicit RuntimeOperation(Runtime& owner) : _Owner(owner) { _Owner.BeginOperation(); }
    ~RuntimeOperation() { _Owner.EndOperation(); }
    RuntimeOperation(const RuntimeOperation&) = delete;
    RuntimeOperation& operator=(const RuntimeOperation&) = delete;
private:
    Runtime& _Owner;
};
}
