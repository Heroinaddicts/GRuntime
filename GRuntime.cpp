#include "GRuntime.h"
#include "Scene.h"
#include "Api/GRuntimeExport.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace GRuntime {
Runtime::~Runtime() {
    _AnimatorObservers.clear();
    if(!_ActiveGameModules.empty()) {
        try {
            std::string error;
            EndExecution(error);
        } catch(...) {}
    }
    ResetPhysics(true);
    _ShuttingDown=true;
    DiscardScriptPosts();
    _FixedStepListeners.clear();
    _RuntimeServices.clear();
    _Listeners.clear(); _Commands.clear(); _Events.clear(); _PendingInitializations.clear();
    _LightningListeners.clear();_LightningEvents.clear();
    _EnvironmentListeners.clear();_EnvironmentEvents.clear();
    _PropertyObservations.clear();
    while (!_Scenes.empty()) DestroyNow(_Scenes.back()->State());
    while (!_ParkedScenes.empty()) {
        auto* scene=_ParkedScenes.back();_ParkedScenes.pop_back();
        DestroyNow(scene->State());
    }
    // 包括尚未挂载的创建请求，保证异常/关闭时没有遗留对象。
    while (!_Nodes.empty()) DestroyNow(*_Nodes.begin()->second);
    StopGameModules();
    ReleaseGraphics();
}
std::uint64_t Runtime::NextID() {
    if (_NextID==std::numeric_limits<std::uint64_t>::max()) return 0;
    return ++_NextID;
}
bool Runtime::RegisterNode(GameObjectState& state) {
    _Nodes.emplace(state.ID,&state);
    try { _ByPointer.emplace(state.Object,&state);_TaggedObjects[state.TagID].insert(state.ID); }
    catch (...) { ForgetObjectTag(state);_ByPointer.erase(state.Object);_Nodes.erase(state.ID); throw; }
    return true;
}
GameObjectState* Runtime::Find(std::uint64_t id) const {
    const auto found=_Nodes.find(id);return found==_Nodes.end()?nullptr:found->second;
}
GameObjectState* Runtime::Find(IGameObject* object) const {
    const auto found=_ByPointer.find(object);return found==_ByPointer.end()?nullptr:found->second;
}
IGameObject* Runtime::QueryGameObject(std::uint64_t id) const {
    GameObjectState* state=Find(id);return state&&!IsParked(state)?state->Object:nullptr;
}
IScene* Runtime::GetScene(std::size_t index) const { return index<_Scenes.size()?_Scenes[index]:nullptr; }
bool Runtime::IsParked(const GameObjectState* object) const {
    return object&&object->SceneOwner&&object->SceneOwner->IsParkedForPlay();
}
bool Runtime::IsUsable(const GameObjectState* object) const {
    if (_ShuttingDown || !object || object->Destroying || IsParked(object)) return false;
    for (const GameObjectState* node=object;node;node=node->Parent) if(node->PendingDestroy) return false;
    return !object->SceneOwner || !object->SceneOwner->State().PendingDestroy;
}
bool Runtime::IsInScene(const GameObjectState* object) const {
    if(_ShuttingDown||!object||&object->Owner!=this||!object->SceneOwner||IsParked(object))return false;
    const GameObjectState* root=object;
    for(;;) {
        if(root->PendingAttach || root->Destroying || root->PendingDestroy) return false;
        if(!root->Parent) break;
        root=root->Parent;
    }
    // State and SceneOwner are Runtime-owned and updated atomically when a
    // subtree moves. A second pointer-map lookup of this live root is redundant.
    return root==&object->SceneOwner->State();
}
IScene* Runtime::CreateScene(const std::string& name) {
    if (_ShuttingDown) return nullptr;
    RuntimeOperation operation(*this);
    const auto id=NextID(); if(!id) return nullptr;
    Scene* scene=nullptr;
    bool registered=false;
    try {
        scene=new Scene(*this,name,id);
        RegisterNode(scene->State());registered=true;
        if(!scene->State().InitializeTransform()) throw std::runtime_error("Cannot create scene Transform");
        _Scenes.push_back(scene);
        scene->State().Initializing=false;
        Notify(scene->State(),SceneNodeEventType::Create);
        return scene;
    } catch (...) {
        if (registered) { ForgetObjectTag(scene->State());_Nodes.erase(id);_ByPointer.erase(scene); }
        delete scene;
        return nullptr;
    }
}
IGameObject* Runtime::CreateGameObject(const std::string& name,IGameObject* parent) {
    if(!parent) return CreateObject(nullptr,name,nullptr);
    GameObjectState* parentState=Find(parent);
    return IsUsable(parentState)?CreateObject(parentState->SceneOwner,name,parent):nullptr;
}
IGameObject* Runtime::CreateObject(Scene* scene,const std::string& name,IGameObject* parent) {
    GameObjectState* parentState=Find(parent);
    if(_ShuttingDown || (parent && !IsUsable(parentState)) ||
       (scene && (!IsUsable(Find(scene)) || !parentState || parentState->SceneOwner!=scene))) return nullptr;
    const bool deferred=(_Depth!=0 || _Flushing) && !_PrefabAssemblyBase;
    RuntimeOperation operation(*this);
    const auto id=NextID();if(!id)return nullptr;
    GameObject* object=nullptr;
    bool registered=false;
    try {
        object=new GameObject(*this,scene,name,id);
        RegisterNode(object->State());registered=true;
        _DetachedObjects.insert(id);
        if(!object->State().InitializeTransform()) throw std::runtime_error("Cannot create object Transform");
        object->State().Initializing=false;
        if(parent && deferred) {
            object->State().PendingAttach=true;
            _Commands.push_back({CommandType::Attach,id,parentState->ID,false});
        } else if(parent && !ReparentNow(object->State(),parentState,false))
            throw std::runtime_error("Cannot attach created object");
        return object;
    } catch (...) {
        if(registered) { ForgetObjectTag(object->State());_DetachedObjects.erase(id);_Nodes.erase(id);_ByPointer.erase(object); }
        delete object;
        return nullptr;
    }
}
bool Runtime::DestroyScene(IScene* scene) {
    RuntimeOperation operation(*this);
    GameObjectState* node=Find(scene);
    return node && node->SceneOwner==scene && RequestDestroy(node,true);
}
void Runtime::Render() {
    if (_ShuttingDown || _Depth || _ConstructionDepth || _InitializingComponents) return;
    RuntimeOperation operation(*this);
    RenderWorld();
}
void Runtime::RenderWorld() {
    // 显式 View 的 3D 绘制已由 CreateRenderer/IRuntimeRenderer::Render 提供。
    // 此旧入口没有目标或相机，不能自行替换 Editor 观察相机或推测 Surface。
}
}
#if !defined(GRUNTIME_STATIC_LINK)
extern "C" GRUNTIME_API unsigned
GRUNTIME_CALL GetGRuntimeAbiVersion() noexcept {
    return GRuntime::RuntimeABIVersion;
}
#endif

#if defined(_WIN32) && defined(_MSC_VER) && !defined(GRUNTIME_STATIC_LINK)
extern "C" GRUNTIME_API unsigned
GRUNTIME_CALL GetGRuntimeMsvcAbi() noexcept {
    return GRuntime::RuntimeMsvcAbi;
}
#endif

extern "C" GRUNTIME_API GRuntime::IGRuntime*
GRUNTIME_CALL CreateGRuntime() noexcept {
    try { return new GRuntime::Runtime(); }
    catch (...) { return nullptr; }
}
