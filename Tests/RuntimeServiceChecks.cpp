#include "GRuntimeExport.h"
#include "RuntimeServiceFixture.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

extern "C" const GRuntime::ScriptModuleAPI* GetGameSproutGameLogic() noexcept;

namespace {
using namespace GRuntime;
void Check(bool value,const std::string& reason) {if(!value)throw std::runtime_error(reason);}
struct Service final : IFixtureService {
    IGRuntime* Owner=nullptr;
    std::string Calls;
    void Observe(IGRuntime* runtime,char phase) override {
        Calls+=Owner==runtime&&runtime->IsExecuting()?phase:'!';
    }
};
void Attach(IGRuntime& runtime) {
    auto* api=GetGameSproutGameLogic();
    Check(api&&api->Version==ScriptModuleABIVersion&&api->Count==1,"Invalid service script fixture");
    const auto& type=api->Types[0];
    std::string error;
    auto* scene=runtime.CreateScene("Service");
    Check(scene&&runtime.RegisterScriptType(type,error)&&
          runtime.AddScriptComponent(scene->CreateGameObject("Consumer"),type.Info.TypeID,type.Source,0,error)&&
          runtime.BeginExecution(error),error);
}
void Exercise(const char* directory) {
    Service first,second,replacement;
    std::unique_ptr<IGRuntime> a(Export(directory)),b(Export(directory));
    auto* left=dynamic_cast<IRuntimeServiceRegistry*>(a.get());
    auto* right=dynamic_cast<IRuntimeServiceRegistry*>(b.get());
    Check(left&&right,"Runtime service extension unavailable");
    first.Owner=replacement.Owner=a.get();second.Owner=b.get();
    std::string name="fixture";
    Check(!left->RegisterRuntimeService({},&first)&&!left->RegisterRuntimeService(name,nullptr)&&
          left->RegisterRuntimeService(name,&first)&&!left->RegisterRuntimeService(name,&first)&&
          !left->RegisterRuntimeService(name,&replacement)&&!right->FindRuntimeService(name)&&
          right->RegisterRuntimeService(name,&second),"Service was overwritten or shared across worlds");
    name.front()='F';
    left->UnregisterRuntimeService("fixture",&second);
    left->UnregisterRuntimeService(name,&first);
    Check(!left->FindRuntimeService(name)&&left->FindRuntimeService("fixture")==&first,"Wrong name or owner removed a binding");
    bool rejected=false;
    std::thread worker([&]{
        rejected=!left->FindRuntimeService("fixture")&&!left->RegisterRuntimeService("worker",&replacement);
        left->UnregisterRuntimeService("fixture",&first);
    });
    worker.join();
    Check(rejected&&!left->FindRuntimeService("worker")&&left->FindRuntimeService("fixture")==&first,
          "Non-owner thread accessed or modified services");
    Attach(*a);Attach(*b);
    a->FixedUpdate(.02f);b->AdvanceFrame(.04f,2,.02f);
    Check(first.Calls=="CF"&&second.Calls=="CFF","GameLogic DLL failed to query the correct world's service");
    left->UnregisterRuntimeService("fixture",&first);
    a->FixedUpdate(.02f);
    Check(!left->FindRuntimeService("fixture")&&first.Calls=="CF","Consumer retained a removed service");
    Check(left->RegisterRuntimeService("fixture",&replacement),"Cannot replace a released name");
    left->UnregisterRuntimeService("fixture",&first);
    a->FixedUpdate(.02f);
    std::string error;
    Check(a->EndExecution(error)&&b->EndExecution(error),error);
    Check(replacement.Calls=="FR"&&second.Calls=="CFFR","Late unregister or release crossed worlds");
    left->UnregisterRuntimeService("fixture",&replacement);
    Check(!left->FindRuntimeService("fixture")&&right->FindRuntimeService("fixture")==&second,
          "Reset affected another registry");
    b.reset(); // Service storage remains owned by the host.
    std::unique_ptr<IGRuntime> fresh(Export(directory));
    auto* registry=dynamic_cast<IRuntimeServiceRegistry*>(fresh.get());
    Check(registry&&!registry->FindRuntimeService("fixture")&&second.Calls=="CFFR",
          "A new Runtime inherited a destroyed registry");
}
}
int main(int argc,char** argv) {
    try {
        Check(argc==2,"Runtime directory required");
        Exercise(argv[1]);
        std::cout<<"PASS per-Runtime service lookup through a separate GameLogic DLL\n";
        return 0;
    }catch(const std::exception& failure){std::cerr<<"FAIL "<<failure.what()<<'\n';return 1;}
}
