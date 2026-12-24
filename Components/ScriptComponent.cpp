#include "ScriptComponent.h"
#include "../GameObject.h"
#include "../Api/RuntimeScriptFieldValues.h"
#include <algorithm>
#include <cmath>
#include <exception>
#include <stdexcept>

namespace GRuntime {
namespace {
// A callback can synchronously drive another Runtime on the same thread.
thread_local const ScriptDispatchScope* CurrentDispatch=nullptr;
}
ScriptDispatchScope::ScriptDispatchScope(const Runtime* runtime,const IScript* script) noexcept
    :World(runtime),Script(script),Previous(CurrentDispatch) {CurrentDispatch=this;}
ScriptDispatchScope::~ScriptDispatchScope() {CurrentDispatch=Previous;}
bool Runtime::IsInvokingScript(const IScript* script) const {
    return script && CurrentDispatch && CurrentDispatch->World==this && CurrentDispatch->Script==script;
}
bool Runtime::CanAssemblePrefab() const {
    if(!IsOwnerThread()||_ShuttingDown||_Flushing||_EndingFrame||_PrefabAssemblyBase)return false;
    if(!IsExecuting())return true;
    return _InvokingScript && IsInvokingScript(_InvokingScript->GetNativeInstance()) &&
           CurrentDispatch->Depth==_Depth;
}
bool Runtime::OwnsConstructionScope() const {
    return !CurrentDispatch || CurrentDispatch->World!=this ||
           _ConstructionDepth>CurrentDispatch->ConstructionFloor;
}

ScriptComponent::ScriptComponent(Runtime& runtime,IGameObject* owner,std::string type,ResourceReference source,std::uint64_t id)
    :IScriptComponent(owner),_Runtime(runtime),_TypeID(std::move(type)),_Source(std::move(source)),_InstanceID(id) {BindDefaults();}
ScriptComponent::~ScriptComponent() {Stop();}
ScriptComponent::InvocationScope::InvocationScope(ScriptComponent& owner,bool captureChanges)
    :Owner(owner),Previous(owner._Runtime.ExchangeInvokingScript(&owner)),CaptureChanges(captureChanges) {++Owner._InvocationDepth;}
ScriptComponent::InvocationScope::~InvocationScope() {
    Owner._Runtime.ExchangeInvokingScript(Previous);
    if(--Owner._InvocationDepth==0) {
        if(Owner._StopRequested||!Owner._Enabled||!Owner.IsAttached())Owner.Stop();
        if(CaptureChanges)Owner._Runtime.MarkNativeScriptPropertiesChanged();
    }
}
bool ScriptComponent::IsScriptTypeAvailable() const {return _Runtime.FindScriptType(_TypeID)!=nullptr;}
bool ScriptComponent::IsDomainAllowed() const {
    // Unknown types still have to fail normal startup validation.
    const auto* type=_Runtime.FindScriptType(_TypeID);
    return !type || AllowsScriptTarget(_Runtime.GetScriptExecutionDomain(),type->Info.Target);
}
void ScriptComponent::BindDefaults() {
    if(!_Runtime.IsScriptExecutionEnabled()) {
        const auto clearTransient=[](auto&& self,ScriptValue& value)->void {
            if(value.Kind==ScriptValueKind::SceneObject&&value.SceneObject.RuntimeObjectID)value.SceneObject={};
            if(value.Kind==ScriptValueKind::Component&&value.Component.RuntimeComponentID)value.Component={};
            for(auto& [id,child]:value.Fields)self(self,child);
            for(auto& child:value.Elements)self(self,child);
            for(auto& item:value.Entries){self(self,item.first);self(self,item.second);}
        };
        for(auto& [id,value]:_Fields)clearTransient(clearTransient,value);
    }
    if(const auto* type=_Runtime.FindScriptType(_TypeID))
        for(const auto& field:type->Info.Fields) _Fields.try_emplace(field.ID,field.Default);
    _Failed=false;_Error.clear();
}
void ScriptComponent::ReplaceAuthoredFields(std::map<std::string,ScriptValue>& fields) noexcept {
    _Fields.swap(fields);_Failed=false;_Error.clear();
}
bool ScriptComponent::IsAttached() const {
    const auto* node=_Runtime.Find(_GameObject);
    if(!_Runtime.IsUsable(node)) return false;
    for(const auto& entry:node->Components) if(entry.Pointer==this) return !entry.PendingRemove;
    return false;
}
template<class Callback>
void ScriptComponent::Dispatch(IScript& instance, ScriptLifecyclePhase phase, Callback&& callback) {
    ScriptDispatchScope active(&_Runtime,&instance);
    active.Depth=_Runtime._Depth;
    active.ConstructionFloor=_Runtime._ConstructionDepth;
    // Keep the guard active across both the actual callback and the project's
    // surrounding work. A wrapper must neither skip nor replay a callback.
    enum class Result { Pending, Entered, Completed, Repeated };
    Result result=Result::Pending;
    try {
        instance.DispatchScriptLifecycle(&_Runtime,phase,[&] {
            if(result!=Result::Pending) {
                result=Result::Repeated;
                throw std::logic_error("Script lifecycle callback invoked more than once");
            }
            result=Result::Entered;
            callback();
            result=Result::Completed;
        });
        if(result!=Result::Completed)
            throw std::logic_error("Script lifecycle callback did not complete");
    } catch(...) {
        // A failed wrapper cannot suppress teardown or cause a second release.
        if(phase==ScriptLifecyclePhase::OnRelease && result==Result::Pending)callback();
        throw;
    }
}
void ScriptComponent::Stop() noexcept {
    // Disabling oneself from Update must not delete the user object while its
    // method is still on the stack. Finish the callback, then release it.
    if(_Stopping)return;
    if(_InvocationDepth) {_StopRequested=true;return;}
    ScriptDispatchScope suspendOuter;
    _Stopping=true;
    struct StopScope {bool& Value;~StopScope(){Value=false;}} stopping{_Stopping};
    if(_Lifetime) {
        _Runtime.EndScriptLifetime(_Instance,_Lifetime);
        _Lifetime=0;
    }
    try {_Runtime.InvalidateNativeScriptReferences(this);}catch(...) {}
    // A gated instance which never entered OnCreate has no business
    // lifecycle to close. Its destructor and subscription cleanup still run.
    const bool release=_Created || !dynamic_cast<const IScriptActivationGate*>(_Instance);
    _AwaitingActivation=false;
    _StopRequested=false;
    _Created=false;_Initialized=false;_FieldsApplied=false;
    _MissingReferences.clear();
    IScript* instance=_Instance;
    auto destroy=_Destroy;
    if(instance)_Runtime.ForgetComponentAddress(instance);
    _Instance=nullptr;_Destroy=nullptr;
    if(!instance) {
        _Runtime.DropPhysicsSubscriptions(_GameObject->GetInstanceID(),GetComponentInstanceID());
        _Runtime.DropUISubscriptions(_GameObject->GetInstanceID(),GetComponentInstanceID());
        return;
    }
    if(release) {
        ScriptComponent* previous=_Runtime.ExchangeInvokingScript(this);
        try {Dispatch(*instance,ScriptLifecyclePhase::OnRelease,[&]{instance->OnRelease(&_Runtime);});}
        catch(...) {
            try {_Runtime.NotifyScriptError(_GameObject,"Native script release failed: "+_TypeID);}catch(...) {}
        }
        _Runtime.ExchangeInvokingScript(previous);
    }
    _Runtime.DropPhysicsSubscriptions(_GameObject->GetInstanceID(),GetComponentInstanceID());
    _Runtime.DropUISubscriptions(_GameObject->GetInstanceID(),GetComponentInstanceID());
    try {destroy(instance);} catch(...) {}
    _Runtime.MarkNativeScriptPropertiesChanged();
}
bool ScriptComponent::InvokeExternal(const std::function<void()>& callback,std::string* error) {
    if(!callback || !IsInitialized() || !_Enabled || !IsAttached()) {
        if(error)*error="Script is unavailable for external dispatch";
        return false;
    }
    RuntimeOperation operation(_Runtime);
    InvocationScope invocation(*this);
    const auto depth=_Runtime._ConstructionDepth;
    try {
        Dispatch(*_Instance,ScriptLifecyclePhase::External,callback);
        if(_Runtime._ConstructionDepth!=depth)
            throw std::logic_error("External callback left an unbalanced object construction scope");
        return true;
    }catch(const std::exception& exception) {Fail(exception.what());}
     catch(...) {Fail("Native event callback threw an exception");}
    _Runtime._ConstructionDepth=depth;
    if(error)*error=_Error;
    return false;
}
void ScriptComponent::Fail(const std::string& message) {
    Stop();_Failed=true;_Error=message;
    _Runtime.NotifyScriptError(_GameObject,message);
}
void ScriptComponent::ReportInitializationFailure(const std::string& message) {
    RuntimeOperation operation(_Runtime);
    InvocationScope invocation(*this);
    Fail(message);
}
void ScriptComponent::SetEnabled(bool enabled) {
    if(_Enabled==enabled) return;
    RuntimeOperation operation(_Runtime);
    _Enabled=enabled;_Failed=false;_Error.clear();
    if(!enabled) Stop();
    else _Runtime.QueueScriptInitialization(*this);
    if(auto* node=_Runtime.Find(_GameObject)) _Runtime.Notify(*node,SceneNodeEventType::ComponentChanged,GetTypeName());
}
bool ScriptComponent::SetField(const std::string& id,const ScriptValue& value,std::string& error) {
    if(id.empty()||!ValidateScriptValue(value,error)) {error="Invalid script field value";return false;}
    const ScriptFieldRegistration* bridge=nullptr;
    if(const auto* type=_Runtime.FindScriptType(_TypeID)) {
        for(const auto& field:type->Fields) if(field.Info.ID==id) {bridge=&field;break;}
        if(!bridge||bridge->Info.Default.Kind!=value.Kind) {error="Unknown script field or mismatched value kind: "+id;return false;}
        if(!ValidateScriptFieldValue(bridge->Info,value,error)||!ValidateReferences(bridge->Info,value,error)||!bridge->Validate(value,ReferenceContext(),error))return false;
    }
    RuntimeOperation operation(_Runtime);
    InvocationScope invocation(*this);
    try {if(_Instance&&bridge&&!ApplyNativeField(*bridge,value,error)) return false;}
    catch(const std::exception& exception) {error=exception.what();return false;}
    catch(...) {error="Script field setter threw an exception";return false;}
    _Fields[id]=value;_Failed=false;_Error.clear();error.clear();
    if(!IsInitialized()) _Runtime.QueueScriptInitialization(*this);
    if(auto* node=_Runtime.Find(_GameObject)) _Runtime.Notify(*node,SceneNodeEventType::ComponentChanged,GetTypeName());
    return true;
}
IScript* ScriptComponent::GetNativeInstance() const {
    return _Instance && _Runtime.IsScriptExecutionEnabled() && _Enabled && !_Failed &&
           !_StopRequested && !_Stopping && IsAttached() ? _Instance : nullptr;
}
bool ScriptComponent::ReplaceFields(const std::map<std::string,ScriptValue>& values,std::string& error) {
    error.clear();
    if(_Instance||_InvocationDepth) {error="Replace authored script fields before native execution starts";return false;}
    const auto* type=_Runtime.FindScriptType(_TypeID);
    for(const auto& value:values) {
        if(value.first.empty()||!ValidateScriptValue(value.second,error,true)){error="Invalid authored script field";return false;}
        if(type) {
            const auto bridge=std::find_if(type->Fields.begin(),type->Fields.end(),[&](const auto& field){return field.Info.ID==value.first;});
            if(bridge==type->Fields.end()||bridge->Info.Default.Kind!=value.second.Kind) {
                error="Unknown script field or mismatched value kind: "+value.first;return false;
            }
            if(!ValidateScriptFieldValue(bridge->Info,value.second,error)||!ValidateReferences(bridge->Info,value.second,error)||!bridge->Validate(value.second,ReferenceContext(),error))return false;
        }
    }
    try {
        auto next=values;
        RuntimeOperation operation(_Runtime);
        _Runtime.QueueScriptInitialization(*this);
        if(auto* node=_Runtime.Find(_GameObject))_Runtime.Notify(*node,SceneNodeEventType::ComponentChanged,GetTypeName());
        _Fields.swap(next);_MissingReferences.clear();_Failed=false;_Error.clear();
        return true;
    }catch(const std::exception& exception){error=exception.what();return false;}
}
IScript* ScriptComponent::PrepareInstance() {
    if(!_Enabled||!_Runtime.IsScriptExecutionEnabled()||_Failed||!IsAttached()) return nullptr;
    if(_Starting) return nullptr;
    if(_Instance) return _StopRequested?nullptr:_Instance;
    const auto* type=_Runtime.FindScriptType(_TypeID);
    if(!type||!AllowsScriptTarget(_Runtime.GetScriptExecutionDomain(),type->Info.Target))return nullptr;
    InvocationScope invocation(*this);
    _Starting=true;
    struct StartingScope {
        bool& Starting;
        ~StartingScope() {Starting=false;}
    } starting{_Starting};
    try {
        _Instance=type->Create(_GameObject,&_Runtime);_Destroy=type->Destroy;
        if(!_Instance) {Fail("Native script factory returned null: "+_TypeID);return nullptr;}
        if(_Instance->GetGameObject()!=_GameObject) {Fail("Native script factory returned an instance for another object");return nullptr;}
        if(!type->CppType||typeid(*_Instance)!=*type->CppType) {Fail("Native script factory returned a different C++ type");return nullptr;}
        _Instance->_ComponentInstanceID=GetComponentInstanceID();
        _Runtime.TrackComponentAddress(_Instance,_GameObject->GetInstanceID());
        if(!IsAttached()||!_Enabled||_StopRequested) return nullptr;
        _Lifetime=_Runtime.RegisterScriptLifetime(_Instance,*this);
        return IsAttached()&&_Enabled&&!_StopRequested?_Instance:nullptr;
    } catch(const std::exception& exception) {Fail(exception.what());}
    catch(...) {Fail("Native script callback threw an exception: "+_TypeID);}
    return nullptr;
}
bool ScriptComponent::ApplyPreparedFields() {
    if(_FieldsApplied)return !_Failed;
    if(!_Instance||_Failed||_StopRequested)return false;
    const auto* type=_Runtime.FindScriptType(_TypeID);if(!type)return false;
    InvocationScope invocation(*this);
    try {
        for(const auto& value:_Fields) {
            const auto bridge=std::find_if(type->Fields.begin(),type->Fields.end(),[&](const auto& field){return field.Info.ID==value.first;});
            std::string error;
            if(bridge==type->Fields.end()||!ApplyNativeField(*bridge,value.second,error)) {
                Fail("Cannot restore script field "+value.first+": "+error);return false;
            }
        }
        _FieldsApplied=true;return true;
    }catch(const std::exception& exception){Fail(exception.what());}
    catch(...){Fail("Cannot restore native script fields");}
    return false;
}
bool ScriptComponent::InvokeCreate() {
    if(!_Instance||_Created||!_Enabled||!IsAttached()) return !_Failed;
    InvocationScope invocation(*this);
    if(_AwaitingActivation)return true;
    if(auto* gate=dynamic_cast<const IScriptActivationGate*>(_Instance);
       gate && !gate->IsScriptActivationReady(&_Runtime)) {
        _AwaitingActivation=true;
        return true;
    }
    _Created=true;
    try {Dispatch(*_Instance,ScriptLifecyclePhase::OnCreate,[&]{_Instance->OnCreate(&_Runtime);});return !_Failed;}
    catch(const std::exception& exception) {Fail(exception.what());}
    catch(...) {Fail("Native script OnCreate threw an exception: "+_TypeID);}
    return false;
}
bool ScriptComponent::ResumeScriptActivation(std::string& error) {
    error.clear();
    if(!_Runtime.IsOwnerThread()) {
        error="Resume script activation on the Runtime owner thread";return false;
    }
    if(_Runtime.IsExecuting() || !_Runtime.IsInScene(_Runtime.Find(_GameObject)) || !IsScriptActivationPending()) {
        error="Resume a waiting script outside Runtime callbacks on a live scene object";return false;
    }
    const auto* gate=dynamic_cast<const IScriptActivationGate*>(_Instance);
    if(!gate || !gate->IsScriptActivationReady(&_Runtime)) {
        error="Script activation is not ready: "+_TypeID;return false;
    }
    try {_Runtime.QueueScriptInitialization(*this);}
    catch(const std::exception& exception) {error=exception.what();return false;}
    _AwaitingActivation=false;
    // An open construction scope batches the request. An immediate commit
    // can destroy this component, so never access it again after dispatch.
    return _Runtime.CommitScriptActivations(error);
}
bool ScriptComponent::InvokeInitialized() {
    if(!_Instance||_Initialized||!_Created||!_Enabled||!IsAttached()||
       !_Runtime.IsInScene(_Runtime.Find(_GameObject))) return !_Failed;
    InvocationScope invocation(*this);
    _Initialized=true;
    try {Dispatch(*_Instance,ScriptLifecyclePhase::OnInitialized,[&]{_Instance->OnInitialized(&_Runtime);});return !_Failed;}
    catch(const std::exception& exception) {Fail(exception.what());}
    catch(...) {Fail("Native script OnInitialized threw an exception: "+_TypeID);}
    return false;
}
IScript* ScriptComponent::EnsureStarted() {
    if(!PrepareInstance()) return nullptr;
    // During session startup Get/AddComponent may retrieve a prepared peer, but
    // cannot recursively run its callbacks ahead of the global startup phases.
    if(_Runtime.IsStartingScripts()) return _Instance;
    if(!ApplyPreparedFields())return nullptr;
    // Return a configurable native instance. Initialization belongs to the
    // assembly scheduler, never to an individual Add/GetComponent call.
    const auto* node=_Runtime.Find(_GameObject);
    if(node&&node->PendingAttach) return _Instance;
    if(!InvokeCreate()||!_Instance||!_Enabled||!IsAttached()) return nullptr;
    return _StopRequested?nullptr:_Instance;
}
void ScriptComponent::EarlyUpdate(IGRuntime*,float delta) {
    if(delta<=0) return;
    auto* instance=IsInitialized()&&_Enabled&&IsAttached()&&_Runtime.IsInScene(_Runtime.Find(_GameObject))?_Instance:nullptr;
    if(!instance) return;
    InvocationScope invocation(*this);
    try {Dispatch(*instance,ScriptLifecyclePhase::EarlyUpdate,[&]{instance->EarlyUpdate(&_Runtime,delta);});}
    catch(const std::exception& exception) {Fail(exception.what());}
    catch(...) {Fail("Native script EarlyUpdate threw an exception: "+_TypeID);}
}
void ScriptComponent::LateUpdate(IGRuntime*,float delta) {
    if(delta<=0) return;
    auto* instance=IsInitialized()&&_Enabled&&IsAttached()&&_Runtime.IsInScene(_Runtime.Find(_GameObject))?_Instance:nullptr;
    if(!instance) return;
    InvocationScope invocation(*this);
    try {Dispatch(*instance,ScriptLifecyclePhase::LateUpdate,[&]{instance->LateUpdate(&_Runtime,delta);});}
    catch(const std::exception& exception) {Fail(exception.what());}
    catch(...) {Fail("Native script LateUpdate threw an exception: "+_TypeID);}
}
void ScriptComponent::Update(IGRuntime*,float delta) {
    if(delta<=0) return;
    auto* instance=IsInitialized()&&_Enabled&&IsAttached()&&_Runtime.IsInScene(_Runtime.Find(_GameObject))?_Instance:nullptr;
    if(!instance) return;
    InvocationScope invocation(*this);
    try {Dispatch(*instance,ScriptLifecyclePhase::Update,[&]{instance->Update(&_Runtime,delta);});}
    catch(const std::exception& exception) {Fail(exception.what());}
    catch(...) {Fail("Native script Update threw an exception: "+_TypeID);}
}
void ScriptComponent::FixedUpdate(IGRuntime*,float delta) {
    if(delta<=0) return;
    auto* instance=IsInitialized()&&_Enabled&&IsAttached()&&_Runtime.IsInScene(_Runtime.Find(_GameObject))?_Instance:nullptr;
    if(!instance) return;
    InvocationScope invocation(*this);
    try {Dispatch(*instance,ScriptLifecyclePhase::FixedUpdate,[&]{instance->FixedUpdate(&_Runtime,delta);});}
    catch(const std::exception& exception) {Fail(exception.what());}
    catch(...) {Fail("Native script FixedUpdate threw an exception: "+_TypeID);}
}
}
