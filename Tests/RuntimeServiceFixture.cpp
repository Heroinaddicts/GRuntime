#include "RuntimeServiceFixture.h"
#include "Internal/RuntimeScriptBindings.h"

namespace {
using namespace GRuntime;
class ServiceConsumer final : public ScriptBehaviour {
    static void Observe(IGRuntime* runtime,char phase) {
        auto* registry=dynamic_cast<IRuntimeServiceRegistry*>(runtime);
        if(!registry)return;
        auto* service=dynamic_cast<IFixtureService*>(registry->FindRuntimeService("fixture"));
        if(service)service->Observe(runtime,phase);
    }
public:
    explicit ServiceConsumer(IGRuntime*) {}
    void OnCreate(IGRuntime* runtime) override {Observe(runtime,'C');}
    void FixedUpdate(IGRuntime* runtime,float) override {Observe(runtime,'F');}
    void OnRelease(IGRuntime* runtime) override {Observe(runtime,'R');}
};
const bool Registered=Internal::RegisterScriptClass<ServiceConsumer>(
    "80000000000000000000000000000001","ServiceConsumer",__FILE__,{"80000000000000000000000000000001",1});
}
GAMESPROUT_GAME_MODULE()
