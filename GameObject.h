#pragma once
#include "GRuntime.h"

namespace GRuntime {
class TransformComponent;

class GameObjectState {
public:
    struct ComponentEntry {
        IComponent* Pointer;
        std::uint64_t Serial;
        bool PendingRemove = false;
        bool Initialized = false;
        bool InitializationQueued = false;
        bool InitializationFailed = false;
        std::uint8_t TickMask = Runtime::AllTicks; // Unknown/custom implementations retain every hook.
        // Only the native built-in factory supplies a fixed interface type.
        const std::type_info* BuiltinType = nullptr;
    };
    GameObjectState(Runtime& owner, IGameObject* object, Scene* scene, std::string name, std::uint64_t id);
    ~GameObjectState();
    GameObjectState(const GameObjectState&) = delete;
    GameObjectState& operator=(const GameObjectState&) = delete;
    bool InitializeTransform();
    void SetName(const std::string& name);
    bool SetLayer(std::uint8_t layer);
    bool SetStaticFlags(StaticFlags flags);
    bool SetTagID(std::uint64_t tagID);
    bool SetTag(const std::string& name);
    void SetActive(bool active);
    bool IsActiveInHierarchy() const;
    IScene* GetScene() const;
    bool IsSceneRoot() const;
    IComponent* AddComponent(const std::type_info& type);
    IComponent* GetComponent(const std::type_info& type) const;
    bool RemoveComponent(const std::type_info& type);
    bool RemoveComponentInstance(std::uint64_t instanceID);
    bool RemoveComponentNow(IComponent* component, std::uint64_t serial);
    void ForeachChild(const IGameObject::fForeachChildCallback& callback) const;
    void ForeachComponent(const IGameObject::fForeachComponentCallback& callback) const;
    IGameObject* FindChild(const std::string& name) const;
    bool SetSiblingIndex(std::size_t index);
    bool SetComponentIndex(IComponent* component, std::size_t index);
    void ReleaseComponents() noexcept;

    Runtime& Owner;
    IGameObject* const Object;
    Scene* SceneOwner;
    const std::uint64_t ID;
    struct PrefabOrigin {
        ResourceReference Resource;
        std::uint64_t RootID,SourceID;
    };
    std::unique_ptr<PrefabOrigin> Origin;
    std::string Name;
    std::uint8_t Layer = DefaultLayer;
    // Check against the current array before use. Other siblings need no
    // bookkeeping on rotations or removals.
    std::uint32_t SiblingHint = 0;
    std::uint64_t TagID = 0;
    StaticFlags Static = StaticFlags::None;
    GameObjectState* Parent = nullptr;
    std::vector<GameObjectState*> Children;
    std::vector<ComponentEntry> Components;
    TransformComponent* BuiltinTransform = nullptr;
    std::uint64_t NextComponentSerial = 0;
    std::uint64_t NextScriptID = 0;
    bool Active = true;
    bool PendingDestroy = false;
    bool PendingAttach = false;
    bool DetachedHeld = false;
    bool Destroying = false;
    bool Initializing = true;
    bool HasPropertyObservers = false;
};

class ObjectAccess {
public:
    virtual ~ObjectAccess() = default;
    virtual GameObjectState& State() const = 0;
};

// 共享实现与状态，不改变公开 IScene : IGameObject 的单继承结构。
// 普通对象只实现 IGameObject；只有 Scene 实现 IScene。
template<typename Interface>
class GameObjectBase : public Interface, public ObjectAccess {
public:
    GameObjectBase(Runtime& runtime, Scene* scene, const std::string& name, std::uint64_t id)
        : _State(runtime, this, scene, name, id) {}
    GameObjectState& State() const override { return _State; }
    std::uint64_t GetInstanceID() const override { return _State.ID; }
    const std::string& GetName() const override { return _State.Name; }
    void SetName(const std::string& name) override { _State.SetName(name); }
    std::uint8_t GetLayer() const override { return _State.Layer; }
    bool SetLayer(std::uint8_t layer) override { return _State.SetLayer(layer); }
    std::uint64_t GetTagID() const override { return _State.TagID; }
    const std::string& GetTag() const override { return _State.Owner.TagName(_State.TagID); }
    bool SetTagID(std::uint64_t tagID) override { return _State.SetTagID(tagID); }
    bool SetTag(const std::string& name) override { return _State.SetTag(name); }
    bool CompareTag(const std::string& name) const override { return GetTag()==name; }
    StaticFlags GetStaticFlags() const override { return _State.Static; }
    bool SetStaticFlags(StaticFlags flags) override { return _State.SetStaticFlags(flags); }
    IScene* GetScene() const override { return _State.GetScene(); }
    IGameObject* Parent() const override { return _State.Parent ? _State.Parent->Object : nullptr; }
    bool SetParent(IGameObject* parent,bool keepWorld) override {
        RuntimeOperation operation(_State.Owner);
        return (!parent || _State.Owner.Find(parent)) &&
            _State.Owner.RequestReparent(&_State,parent?_State.Owner.Find(parent):nullptr,keepWorld);
    }
    std::size_t GetChildCount() const override { return _State.Children.size(); }
    IGameObject* GetChild(std::size_t index) const override { return index < _State.Children.size() ? _State.Children[index]->Object : nullptr; }
    IGameObject* FindChild(const std::string& name) const override { return _State.FindChild(name); }
    void ForeachChild(const IGameObject::fForeachChildCallback& callback) const override { _State.ForeachChild(callback); }
    bool AddChild(IGameObject* child, bool keepWorld) override {
        RuntimeOperation operation(_State.Owner);
        return _State.Owner.RequestReparent(_State.Owner.Find(child), &_State, keepWorld);
    }
    bool RemoveChild(IGameObject* child, bool keepWorld) override {
        RuntimeOperation operation(_State.Owner);
        GameObjectState* node = _State.Owner.Find(child);
        return node && node->Parent == &_State && _State.Owner.RequestReparent(node, nullptr, keepWorld);
    }
    bool SetSiblingIndex(std::size_t index) override { return _State.SetSiblingIndex(index); }
    void SetActive(bool active) override { _State.SetActive(active); }
    bool IsActiveSelf() const override { return _State.Active; }
    bool IsActiveInHierarchy() const override { return _State.IsActiveInHierarchy(); }
    ITransformComponent* GetTransform() const override {
        // Initialization installs the intrinsic Transform first. It stays first
        // through component edits and is released last during object teardown.
        return _State.Components.empty()?nullptr:
            static_cast<ITransformComponent*>(_State.Components.data()->Pointer);
    }
    std::size_t GetComponentCount() const override { return _State.Components.size(); }
    IComponent* GetComponentAt(std::size_t index) const override { return index < _State.Components.size() ? _State.Components[index].Pointer : nullptr; }
    void ForeachComponent(const IGameObject::fForeachComponentCallback& callback) const override { _State.ForeachComponent(callback); }
    bool SetComponentIndex(IComponent* component, std::size_t index) override { return _State.SetComponentIndex(component,index); }
    bool RemoveComponentInstance(std::uint64_t instanceID) override {return _State.RemoveComponentInstance(instanceID);}
protected:
    IComponent* AddComponent(const std::type_info& type) override { return _State.AddComponent(type); }
    IComponent* GetComponent(const std::type_info& type) const override { return _State.GetComponent(type); }
    bool RemoveComponent(const std::type_info& type) override { return _State.RemoveComponent(type); }
private:
    mutable GameObjectState _State;
};

class GameObject final : public GameObjectBase<IGameObject> {
public:
    GameObject(Runtime& runtime, Scene* scene, const std::string& name, std::uint64_t id)
        : GameObjectBase<IGameObject>(runtime,scene,name,id) {}
};
}
