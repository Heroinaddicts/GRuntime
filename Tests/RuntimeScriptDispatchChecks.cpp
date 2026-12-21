#include "GRuntimeExport.h"
#include "Internal/RuntimeScriptBindings.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace GRuntime;
void Check(bool ok,const std::string& reason) {if(!ok)throw std::runtime_error(reason);}
const ResourceReference Source{"f1111111111111111111111111111111",1};
struct Probe final : ScriptBehaviour,IScriptActivationGate {
    static constexpr ScriptTarget GameSproutScriptTarget=ScriptTarget::Client;
    static inline int Constructed=0,Released=0,Destroyed=0;
    static inline bool Ready=true,Wrapped=true,Skip=false,LeakOnRelease=false;
    static inline bool QueueOnCreate=false;
    static inline std::string Trace;
    explicit Probe(IGRuntime*) {++Constructed;}
    ~Probe() override {++Destroyed;}
    bool IsScriptActivationReady(const IGRuntime*) const noexcept override {return Ready;}
    void DispatchScriptLifecycle(IGRuntime* world,ScriptLifecyclePhase phase,
                                 const std::function<void()>& invoke) override {
        Wrapped&=world->IsExecuting()&&world->IsInvokingScript(this);
        if(phase==ScriptLifecyclePhase::External) {
            Trace+='[';
            if(!Skip)invoke();
            Trace+=']';
        }else invoke();
        Wrapped&=world->IsInvokingScript(this);
    }
    void OnCreate(IGRuntime* world) override {
        if(!QueueOnCreate)return;
        auto* dispatch=dynamic_cast<IScriptDispatcher*>(world);
        std::string error;
        const auto mark=[](IScript&){Trace+='C';};
        Check(dispatch&&!dispatch->InvokeScript(this,mark,error)&&dispatch->PostScript(this,mark,error),
              "OnCreate must defer delivery until initialization");
    }
    void EarlyUpdate(IGRuntime*,float) override {Trace+='E';}
    void OnRelease(IGRuntime* world) override {
        ++Released;
        if(LeakOnRelease) {
            std::string error;
            world->BeginConstruction(error);
        }
    }
};
struct Fixture {
    std::unique_ptr<IGRuntime> World;
    IScriptDispatcher* Dispatch;
    IScene* Scene;
    IScriptComponent* A;
    IScriptComponent* B;
    explicit Fixture(const char* directory):World(Export(directory)),Dispatch(dynamic_cast<IScriptDispatcher*>(World.get())) {
        Check(Dispatch,"Missing dispatcher");
        std::string error;
        Check(World->RegisterScriptType(Internal::ScriptModuleTypes().front(),error),error);
        Scene=World->CreateScene("Dispatch");
        A=World->AddScriptComponent(Scene->CreateGameObject("A"),"probe",Source,0,error);
        B=World->AddScriptComponent(Scene->CreateGameObject("B"),"probe",Source,0,error);
        Check(A&&B,error);
    }
};
void CheckEligibility(const char* sdk) {
    Fixture f(sdk),foreign(sdk);
    auto& world=*f.World;auto& dispatch=*f.Dispatch;
    std::string error;
    int called=0;
    const auto count=[&](IScript&){++called;};
    const auto reject=[&](const IScript* target){
        Check(!dispatch.InvokeScript(target,count,error)&&!error.empty()&&
              !dispatch.PostScript(target,count,error)&&!error.empty(),"Ineligible script was invoked or queued");
    };
    reject(f.A->GetLiveScript());
    Check(world.SetScriptExecutionDomain(ScriptExecutionDomain::Server,error)&&world.BeginExecution(error),error);
    reject(f.A->GetLiveScript());
    Check(!Probe::Constructed&&world.EndExecution(error)&&
          world.SetScriptExecutionDomain(ScriptExecutionDomain::Client,error),error);
    Probe::Ready=false;
    Check(world.BeginExecution(error)&&f.A->GetLiveScript(),"Missing gated instance");
    reject(f.A->GetLiveScript());
    Probe::Ready=true;
    auto* gate=dynamic_cast<IScriptActivation*>(f.A);
    Check(gate&&gate->ResumeScriptActivation(error)&&foreign.World->BeginExecution(error),error);
    reject(foreign.A->GetLiveScript());
    auto* owner=f.A->GetGameObject();
    owner->SetActive(false);reject(f.A->GetLiveScript());owner->SetActive(true);
    f.Scene->SetSimulationEnabled(false);reject(f.A->GetLiveScript());f.Scene->SetSimulationEnabled(true);
    Check(owner->SetParent(nullptr,false),"Cannot detach");
    reject(f.A->GetLiveScript());
    Check(f.Scene->AddChild(owner,false),"Cannot reattach");
    const auto* target=f.A->GetLiveScript();
    Check(!dispatch.InvokeScript(target,{},error)&&!dispatch.PostScript(target,{},error),"Empty callback accepted");
    bool blocked=false;
    std::thread worker([&]{
        std::string message;
        blocked=!dispatch.InvokeScript(target,count,message)&&!dispatch.PostScript(target,count,message);
    });
    worker.join();
    Check(blocked&&!called&&Probe::Constructed==4,"Rejected dispatch started a script or ran user code");
    Check(world.EndExecution(error)&&foreign.World->EndExecution(error),error);
}
void CheckCalls(const char* sdk) {
    Fixture f(sdk);auto& world=*f.World;auto& dispatch=*f.Dispatch;
    std::string error;
    Check(world.BeginExecution(error),error);
    Probe::Trace.clear();
    Check(dispatch.InvokeScript(f.A->GetLiveScript(),[&](IScript& a){
        Check(world.IsInvokingScript(&a) && &a==f.A->GetLiveScript(),"Wrong outer context");
        Probe::Trace+='a';
        Check(dispatch.InvokeScript(f.B->GetLiveScript(),[&](IScript& b){
            Check(world.IsInvokingScript(&b)&&!world.IsInvokingScript(&a),"Wrong nested context");
            Probe::Trace+='b';
        },error),error);
        Check(world.IsInvokingScript(&a),"Outer context not restored");
    },error),error);
    Check(Probe::Trace=="[a[b]]"&&!world.IsInvokingScript(f.A->GetLiveScript()),"Missing lifecycle envelope");
    Probe::Trace.clear();
    Check(dispatch.PostScript(f.A->GetLiveScript(),[&](IScript& a){
        Check(world.IsInvokingScript(&a),"Post bypassed script context");
        Probe::Trace+='1';
        Check(dispatch.PostScript(&a,[](IScript&){Probe::Trace+='3';},error),error);
    },error)&&dispatch.PostScript(f.B->GetLiveScript(),[](IScript&){Probe::Trace+='2';},error),error);
    world.ProcessPendingEvents();world.Update(0);
    Check(world.EndFrame(error)&&Probe::Trace.empty(),"Paused frame ran queued callbacks");
    world.AdvanceFrame(.04f,2,.02f);
    Check(Probe::Trace=="[1][2]EE","Wrong FIFO order or nested Post ran in the same frame");
    world.FixedUpdate(.02f);
    Check(Probe::Trace=="[1][2]EE[3]","Explicit step did not deliver the next snapshot");
    int unexpected=0;
    const auto stale=[&](IScript&){++unexpected;};
    auto token=std::make_shared<int>(123);
    std::weak_ptr<int> lifetime=token;
    Check(dispatch.PostScript(f.A->GetLiveScript(),[token,stale](IScript& i){stale(i);},error),error);
    token.reset();
    f.A->SetEnabled(false);
    Check(lifetime.expired(),"Disable kept a captured callback alive");
    f.A->SetEnabled(true);world.Update(.01f);
    Check(f.A->GetLiveScript()&&!unexpected,"Restart inherited a previous native instance's work");
    Check(dispatch.PostScript(f.A->GetLiveScript(),stale,error)&&world.EndExecution(error)&&world.BeginExecution(error),error);
    world.Update(.01f);
    Check(!unexpected,"New execution session inherited a queued call");
    const auto id=f.B->GetGameObject()->GetInstanceID();
    Check(dispatch.PostScript(f.B->GetLiveScript(),[&](IScript& current){
        const auto destroyed=Probe::Destroyed;
        Check(f.Scene->DestroyGameObject(current.GetGameObject()),"Cannot destroy receiver");
        Check(!dispatch.PostScript(&current,stale,error)&&destroyed==Probe::Destroyed,"Destroy bypassed the barrier");
    },error)&&dispatch.PostScript(f.B->GetLiveScript(),stale,error),error);
    world.Update(.01f);
    Check(!world.QueryGameObject(id)&&!unexpected,"Deleted target received a later item from the same batch");
    Check(!dispatch.InvokeScript(f.A->GetLiveScript(),[](IScript&){throw std::runtime_error("delivery failed");},error)&&
          error=="delivery failed"&&!f.A->GetLiveScript()&&f.A->GetScriptError()==error,
          "Synchronous callback error escaped or failed to stop the target");
    f.A->SetEnabled(false);f.A->SetEnabled(true);world.Update(.01f);
    Probe::Skip=true;
    Check(!dispatch.InvokeScript(f.A->GetLiveScript(),stale,error)&&!error.empty()&&!unexpected,
          "Skipped lifecycle was accepted");
    Probe::Skip=false;
    Check(world.EndExecution(error),error);
}
void CheckFrameBoundary(const char* sdk) {
    Fixture f(sdk);auto& world=*f.World;
    std::string error;
    Probe::Trace.clear();Probe::QueueOnCreate=true;
    Check(world.BeginExecution(error)&&Probe::Trace.empty(),"Startup delivered queued work synchronously");
    f.B->GetGameObject()->SetActive(false);
    world.AdvanceFrame(0,1,.02f);
    Check(Probe::Trace=="[C]","Inactive receiver did not drop a pending callback or fixed frame skipped delivery");
    f.B->GetGameObject()->SetActive(true);
    f.A->SetEnabled(false);f.A->SetEnabled(true);
    world.Update(.01f);
    Check(Probe::Trace=="[C]EE","New OnCreate post ran in the frame that initialized its sender");
    world.Update(.01f);
    Check(Probe::Trace=="[C]EE[C]EE","Post from frame initialization missed the next snapshot");
    Probe::QueueOnCreate=false;
    Check(world.EndExecution(error),error);
}
void CheckFailureRecovery(const char* sdk) {
    Fixture f(sdk);auto& world=*f.World;auto& dispatch=*f.Dispatch;
    std::string error;
    Check(world.BeginExecution(error),error);
    int delivered=0;
    const auto count=[&](IScript&){++delivered;};
    Check(dispatch.PostScript(f.A->GetLiveScript(),[](IScript&){throw std::runtime_error("async failure");},error)&&
          dispatch.PostScript(f.A->GetLiveScript(),count,error)&&dispatch.PostScript(f.B->GetLiveScript(),count,error),error);
    world.Update(.01f);
    Check(!f.A->GetLiveScript()&&f.A->GetScriptError()=="async failure"&&delivered==1,
          "Failed script kept queued work or interrupted a healthy peer");
    f.A->SetEnabled(false);f.A->SetEnabled(true);world.Update(.01f);
    Check(f.A->GetLiveScript()&&!dispatch.InvokeScript(f.A->GetLiveScript(),[&](IScript&){
        Check(world.BeginConstruction(error),error);
    },error)&&!error.empty()&&!world.EndConstruction(error),"External callback leaked a construction scope");
    Probe::LeakOnRelease=true;
    Check(f.B->GetLiveScript()&&!dispatch.InvokeScript(f.B->GetLiveScript(),[&](IScript&){
        f.B->SetEnabled(false);
    },error)&&!error.empty()&&!world.EndConstruction(error),"Release leaked a construction scope");
    Probe::LeakOnRelease=false;
    Check(world.EndExecution(error),error);
}
void CheckBoundAndUnload(const char* sdk,const char* path) {
    Fixture f(sdk);auto& world=*f.World;auto& dispatch=*f.Dispatch;
    using Post=bool(*)(IGRuntime*,const IScript*,int*);
#if defined(_WIN32)
    auto module=LoadLibraryW(std::filesystem::path(path).c_str());
    Check(module,"Cannot load fixture DLL");
    auto entry=reinterpret_cast<fGetScriptModule>(GetProcAddress(module,ScriptModuleEntryName));
    auto post=reinterpret_cast<Post>(GetProcAddress(module,"PostFromFixture"));
#else
    auto module=dlopen(path,RTLD_NOW|RTLD_LOCAL);
    Check(module,"Cannot load fixture module");
    auto entry=reinterpret_cast<fGetScriptModule>(dlsym(module,ScriptModuleEntryName));
    auto post=reinterpret_cast<Post>(dlsym(module,"PostFromFixture"));
#endif
    std::string error;
    Check(entry&&post&&entry()->Count==1&&world.RegisterScriptType(entry()->Types[0],error)&&world.BeginExecution(error),error);
    int state=0;
    Check(post(&world,f.A->GetLiveScript(),&state)&&!state,"Cannot enqueue DLL-owned callable");
    Check(world.UnregisterScriptType(entry()->Types[0].Info.TypeID,error)&&state==1,"Unregister retained DLL code");
#if defined(_WIN32)
    Check(FreeLibrary(module)!=0,"Cannot unload fixture DLL");
#else
    Check(dlclose(module)==0,"Cannot unload fixture module");
#endif
    world.Update(.01f);
    Check(state==1,"Invoked a callback from unloaded code");
    const auto* target=f.A->GetLiveScript();
    const auto increment=[&](IScript&){++state;};
    for(int i=0;i<4096;++i)Check(dispatch.PostScript(target,increment,error),error);
    Check(!dispatch.PostScript(target,increment,error)&&!error.empty(),"Queue was not bounded");
    world.Update(.01f);
    Check(state==4097&&world.EndExecution(error),"Queue overflow lost or duplicated accepted work");
}
}
int main(int argc,char** argv) {
    try {
        Check(argc==3,"Runtime directory and fixture required");
        GRuntime::Internal::RegisterScriptClass<Probe>("probe","Probe",__FILE__,Source);
        CheckEligibility(argv[1]);CheckCalls(argv[1]);CheckFrameBoundary(argv[1]);
        CheckFailureRecovery(argv[1]);CheckBoundAndUnload(argv[1],argv[2]);
        Check(Probe::Wrapped&&Probe::Constructed==Probe::Destroyed,"Dispatch context leaked or native lifetime imbalance");
        std::cout<<"PASS live script invocation, queued generations, callback safety and DLL unload\n";
        return 0;
    }catch(const std::exception& exception){std::cerr<<"FAIL "<<exception.what()<<'\n';return 1;}
}
