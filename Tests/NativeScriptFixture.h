#pragma once
#include "RuntimeScriptModule.h"
#include <stdexcept>

extern int NativeScriptCounts[13];
class NativeObserver final : public GRuntime::ScriptBehaviour {
public:
    explicit NativeObserver(GRuntime::IGRuntime*) {}
    void OnCreate(GRuntime::IGRuntime*) override;
    void OnInitialized(GRuntime::IGRuntime*) override {}
    void Update(GRuntime::IGRuntime*,float) override {}
    void FixedUpdate(GRuntime::IGRuntime*,float) override {}
    void OnRelease(GRuntime::IGRuntime*) override {}
};
GAMESPROUT_SCRIPT(NativeObserver)

// The authored class has no constructor forwarding or registration metadata.
class NativeMover final : public GRuntime::ScriptBehaviour {
public:
    explicit NativeMover(GRuntime::IGRuntime*) {}
    ~NativeMover() override {++NativeScriptCounts[3];}
    float Speed=1;
    bool Throw=false;
    bool DisableOnCreate=false;
    bool AddObserver=false;
    bool RemoveSelf=false;
    void OnCreate(GRuntime::IGRuntime*) override {
        ++NativeScriptCounts[0];
        if(_GameObject->AddComponent<NativeMover>()==nullptr)++NativeScriptCounts[4];
        if(_GameObject->GetComponent<NativeMover>()==this)++NativeScriptCounts[5];
        if(AddObserver && NativeScriptCounts[0]==1) {
            auto* observer=_GameObject->AddComponent<NativeObserver>();
            if(!observer || _GameObject->GetComponent<NativeMover>()!=this || _GameObject->GetComponent<NativeObserver>()!=observer)
                throw std::runtime_error("Nested script creation broke typed component lookup");
        }
        if(!DisableOnCreate) return;
        const auto destroyed=NativeScriptCounts[3];
        for(std::size_t i=0;i<_GameObject->GetComponentCount();++i) {
            auto* script=dynamic_cast<GRuntime::IScriptComponent*>(_GameObject->GetComponentAt(i));
            if(script&&script->GetFields().contains("DisableOnCreate")&&script->GetFields().at("DisableOnCreate").Boolean)script->SetEnabled(false);
        }
        if(NativeScriptCounts[3]!=destroyed)throw std::runtime_error("Self-disable destroyed this inside OnCreate");
        Speed=123;++NativeScriptCounts[10];
    }
    void OnInitialized(GRuntime::IGRuntime*) override {
        ++NativeScriptCounts[1];
        auto position=_GameObject->GetTransform()->GetLocalPosition();position.Y=Speed;
        _GameObject->GetTransform()->SetLocalPosition(position);
    }
    void Update(GRuntime::IGRuntime*,float delta) override {
        if(RemoveSelf) {
            const auto destroyed=NativeScriptCounts[3];
            if(_GameObject->RemoveComponent<NativeMover>())++NativeScriptCounts[8];
            if(NativeScriptCounts[3]!=destroyed)throw std::runtime_error("RemoveComponent destroyed this inside Update");
            ++NativeScriptCounts[9];return;
        }
        if(Throw) throw std::runtime_error("Fixture script error");
        auto position=_GameObject->GetTransform()->GetLocalPosition();position.X+=Speed*delta;
        _GameObject->GetTransform()->SetLocalPosition(position);
    }
    void FixedUpdate(GRuntime::IGRuntime*,float delta) override {
        ++NativeScriptCounts[7];
        auto position=_GameObject->GetTransform()->GetLocalPosition();position.Z+=Speed*delta;
        _GameObject->GetTransform()->SetLocalPosition(position);
    }
    void OnRelease(GRuntime::IGRuntime*) override {++NativeScriptCounts[2];}
};
GAMESPROUT_SCRIPT(NativeMover)
inline void NativeObserver::OnCreate(GRuntime::IGRuntime*) {
    if(!NativeScriptCounts[6]&&!_GameObject->GetComponent<NativeMover>())throw std::runtime_error("Nested observer cannot find creating mover");
    ++NativeScriptCounts[6];
}

class CascadeB final : public GRuntime::ScriptBehaviour {
public:
    explicit CascadeB(GRuntime::IGRuntime*) {}
    void OnRelease(GRuntime::IGRuntime*) override;
};
class CascadeA final : public GRuntime::ScriptBehaviour {
public:
    explicit CascadeA(GRuntime::IGRuntime*) {}
    void OnCreate(GRuntime::IGRuntime*) override {_GameObject->RemoveComponent<CascadeB>();}
    void OnRelease(GRuntime::IGRuntime*) override {++NativeScriptCounts[11];}
};
inline void CascadeB::OnRelease(GRuntime::IGRuntime*) {
    ++NativeScriptCounts[12];_GameObject->RemoveComponent<CascadeA>();
}
GAMESPROUT_SCRIPT(CascadeA)
GAMESPROUT_SCRIPT(CascadeB)
