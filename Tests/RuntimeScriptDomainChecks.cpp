#include "GRuntimeExport.h"
#include "Internal/RuntimeScriptBindings.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace GRuntime;
using Domain = ScriptExecutionDomain;
using Target = ScriptTarget;
using Phase = ScriptLifecyclePhase;
using World = std::unique_ptr<IGRuntime>;

void Check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

template<Target T> class TargetedBase : public ScriptBehaviour {
public:
    static constexpr ScriptTarget GameSproutScriptTarget = T;
};
template<Target T> class Probe final : public TargetedBase<T> {
public:
    static inline int Constructed = 0;
    explicit Probe(IGRuntime*) { ++Constructed; }
};
using Server = Probe<Target::Server>;
using Client = Probe<Target::Client>;

template<Target T> class Service final : public IModule {
public:
    static constexpr ScriptTarget GameSproutScriptTarget = T;
    static inline int Constructed = 0;
    explicit Service(IGRuntime*) { ++Constructed; }
    bool Initialize(IGRuntime*) override { return true; }
    bool Launch(IGRuntime*) override { return true; }
    void Release(IGRuntime*) override {}
};

class Ordinary final : public ScriptBehaviour {
public:
    explicit Ordinary(IGRuntime*) {}
};

static_assert(Internal::GameplayTarget<Server>() == Target::Server);
static_assert(Internal::GameplayTarget<Client>() == Target::Client);
static_assert(Internal::GameplayTarget<Ordinary>() == Target::Any);
static_assert(std::is_same_v<decltype(std::declval<const IScriptComponent&>().GetLiveScript()), const IScript*>);

IScriptComponent* Attach(IGRuntime& runtime, IGameObject* object, const char* id) {
    std::string error;
    auto* script = runtime.AddScriptComponent(object, id, {id,1}, 0, error);
    Check(script != nullptr, error);
    Check(!script->GetLiveScript(), "Reading a dormant script started its factory");
    return script;
}

struct Scene {
    IGRuntime& Runtime;
    IScene* Root;
    IGameObject* Actor;
    IScriptComponent *S, *C, *Plain;
    explicit Scene(IGRuntime& runtime) : Runtime(runtime) {
        std::string error;
        Check(Runtime.ReplaceGameLogicTypes({}, Internal::ScriptModuleTypes(), Internal::GameModuleTypes(), error), error);
        Root = Runtime.CreateScene("World");
        Actor = Root->CreateGameObject("Actor");
        S = Attach(Runtime, Actor, "server");
        C = Attach(Runtime, Actor, "client");
        Plain = Attach(Runtime, Actor, "ordinary");
    }
    void Begin(Domain domain) {
        std::string error;
        Check(Runtime.GetScriptExecutionDomain() == domain && Runtime.BeginExecution(error), error);
        Check(!Runtime.SetScriptExecutionDomain(Domain::Standalone, error) && !error.empty() &&
              Runtime.GetScriptExecutionDomain() == domain, "Domain changed during execution");
        const bool allowServer = domain != Domain::Client, allowClient = domain != Domain::Server;
        Check((S->GetLiveScript() != nullptr) == allowServer && (C->GetLiveScript() != nullptr) == allowClient &&
              S->GetLiveScript() == Actor->GetComponent<Server>() && C->GetLiveScript() == Actor->GetComponent<Client>() &&
              Plain->GetLiveScript() && S->IsEnabled() && C->IsEnabled() && S->IsScriptTypeAvailable() &&
              C->IsScriptTypeAvailable() && S->GetScriptError().empty() && C->GetScriptError().empty(),
              "Wrong script selection or altered authoring flags");
        Check((Runtime.FindModule("ServerService") != nullptr) == allowServer &&
              (Runtime.FindModule("ClientService") != nullptr) == allowClient, "Wrong module selection");
    }
    void End() {
        std::string error;
        Check(Runtime.EndExecution(error), error);
        Check(!S->GetLiveScript() && !C->GetLiveScript() && !Plain->GetLiveScript(), "Dangling instance after End");
    }
};

void Domains(const char* sdk) {
    World a(Export(sdk)), b(Export(sdk));
    Check(a && b, "Cannot load Runtime");
    std::string error;
    Check(a->GetScriptExecutionDomain() == Domain::Standalone &&
          !a->SetScriptExecutionDomain(static_cast<Domain>(255), error) && !error.empty(),
          "Invalid domain accepted");
    auto invalid = Internal::ScriptModuleTypes().front();
    invalid.Info.Target = static_cast<Target>(255);
    Check(!a->RegisterScriptType(invalid, error) && a->GetScriptTypes().empty(), "Invalid target published");
    auto module = Internal::GameModuleTypes().front();
    module.Target = static_cast<Target>(255);
    Check(!a->ReplaceGameLogicTypes({}, {}, {module}, error), "Invalid module target published");
    Check(a->SetScriptExecutionDomain(Domain::Server, error) && b->SetScriptExecutionDomain(Domain::Client, error), error);
    Scene server(*a), client(*b);
    server.Begin(Domain::Server);
    Check(!Client::Constructed && !Service<Target::Client>::Constructed, "Client constructed on server");
    client.Begin(Domain::Client);
    Check(Server::Constructed == 1 && Client::Constructed == 1 && Service<Target::Server>::Constructed == 1 &&
          Service<Target::Client>::Constructed == 1, "Domain leaked across concurrent worlds");

    auto* dynamic = server.Root->CreateGameObject("Dynamic");
    const auto before = dynamic->GetComponentCount();
    Check(!dynamic->AddComponent<Client>() && dynamic->GetComponentCount() == before, "Typed add left a wrapper");
    auto* dormant = Attach(*a, dynamic, "client");
    Check(dynamic->AddComponent<Server>() != nullptr, "Matching dynamic add failed");
    dormant->SetEnabled(false);
    dormant->SetEnabled(true);
    server.C->SetEnabled(false);
    server.C->SetEnabled(true);
    server.S->SetEnabled(false);
    server.S->SetEnabled(true);
    Check(!server.S->GetLiveScript(), "GetLiveScript caused a synchronous restart");
    server.Actor->SetActive(false);
    a->Update(.01f);
    server.Actor->SetActive(true);
    a->AdvanceFrame(.02f, 2, .01f);
    Check(server.S->GetLiveScript() && !server.C->GetLiveScript() && !dormant->GetLiveScript() &&
          Client::Constructed == 1 && Server::Constructed == 3, "Reactivation bypassed domain policy");
    server.End();
    server.Begin(Domain::Server);
    Check(Client::Constructed == 1, "Restart lost domain");
    server.End();
    const int previous = Server::Constructed;
    Check(a->SetScriptExecutionDomain(Domain::Client, error), error);
    server.Begin(Domain::Client);
    Check(dormant->GetLiveScript() && Server::Constructed == previous, "Dormant wrapper failed to switch domains");
    server.End();
    client.End();
    Check(a->SetScriptExecutionDomain(Domain::Standalone, error), error);
    server.Begin(Domain::Standalone);
    server.End();

    // The script-only execution entry also has to honor manually registered metadata.
    World manual(Export(sdk));
    auto type = Internal::ScriptModuleTypes().front();
    type.Info.Target = Target::Client;
    Check(manual && manual->RegisterScriptType(type, error) &&
          manual->SetScriptExecutionDomain(Domain::Server, error), error);
    auto* script = Attach(*manual, manual->CreateScene("Manual")->CreateGameObject("Actor"), "server");
    Check(manual->SetScriptExecutionEnabled(true, error), error);
    manual->Update(.01f);
    Check(!script->GetLiveScript() && script->GetScriptError().empty(), "Manual target ignored");
    Check(manual->SetScriptExecutionEnabled(false, error), error);
}

class RemovesChild final : public ScriptBehaviour {
public:
    static inline int Live=0, Created=0, Released=0;
    static inline bool RemoveDuringCreate=true;
    IGameObject* Child=nullptr;
    explicit RemovesChild(IGRuntime*) { ++Live; }
    ~RemovesChild() override { --Live; }
    void Remove() {
        Check(Child && Child->Parent()==_GameObject && _GameObject->GetScene()->DestroyGameObject(Child),
              "Cannot delete child during startup");
    }
    void OnCreate(IGRuntime*) override {
        ++Created;
        if (RemoveDuringCreate) Remove();
    }
    void OnInitialized(IGRuntime*) override { if (!RemoveDuringCreate) Remove(); }
    void OnRelease(IGRuntime*) override { ++Released; }
};

struct PreparationListener final : IRuntimeListener, IScriptPreparationListener {
    IGRuntime& Runtime;
    int Calls=0;
    std::function<bool(std::string&)> Inspect;
    explicit PreparationListener(IGRuntime& runtime):Runtime(runtime) {}
    ~PreparationListener() override { Runtime.UnregisterListener(this); }
    void OnSceneNodeEvent(const SceneNodeEvent&) override {}
    bool OnScriptsPrepared(std::string& error) override {
        ++Calls;
        return !Inspect || Inspect(error);
    }
};

void Preparation(const char* sdk) {
    World world(Export(sdk));
    std::string error;
    Check(world && world->ReplaceGameLogicTypes({},Internal::ScriptModuleTypes(),{},error),error);
    auto* scene=world->CreateScene("Prepared");
    auto* root=scene->CreateGameObject("Parent");
    auto* target=scene->CreateGameObject("Authored child",root);
    Check(scene->BindObjectIdentity(target,17,error),error);
    auto* owner=Attach(*world,root,"remover");
    auto* peer=Attach(*world,root,"ordinary");
    ScriptValue field;
    field.Kind=ScriptValueKind::SceneObject;
    field.SceneObject={true,17};
    Check(owner->SetField("child",field,error),error);
    const auto thread=std::this_thread::get_id();
    PreparationListener observer(*world),removed(*world),late(*world);
    Check(world->RegisterListener(&observer) && world->RegisterListener(&removed),"Cannot register preparation listeners");
    observer.Inspect=[&](std::string& why) {
        const auto* script=dynamic_cast<const RemovesChild*>(owner->GetLiveScript());
        Check(std::this_thread::get_id()==thread && world->IsExecuting() && !RemovesChild::Created &&
              script && peer->GetLiveScript() && script->Child==target && root->GetChildCount()==1 &&
              world->QuerySceneObjectByFileID(scene,17)==target && !world->IsInvokingScript(script),
              "Observer missed a live peer, restored field or initial child");
        if (observer.Calls==1) { why="Rejected initial graph";return false; }
        if (observer.Calls==2) throw std::runtime_error("Preparation exception");
        if (observer.Calls==3) return false;
        world->UnregisterListener(&observer);
        world->UnregisterListener(&removed);
        Check(world->RegisterListener(&late),"Cannot register a later observer");
        return true;
    };
    for (int pass=1;pass<=3;++pass) {
        Check(!world->BeginExecution(error) && !error.empty() && observer.Calls==pass && !removed.Calls &&
              !RemovesChild::Created && !RemovesChild::Live && RemovesChild::Released==pass &&
              !world->IsExecuting() && !world->IsScriptExecutionEnabled() &&
              !owner->GetLiveScript() && !peer->GetLiveScript() && world->QuerySceneObjectByFileID(scene,17)==target,
              "Rejected start failed to unwind instances or requeue the initial cohort");
        if (pass==1) Check(error=="Rejected initial graph","Lost rejection detail");
        if (pass==2) Check(error.find("Preparation exception")!=std::string::npos,"Lost exception detail");
    }
    Check(world->BeginExecution(error),error);
    Check(observer.Calls==4 && !removed.Calls && !late.Calls && RemovesChild::Created==1 &&
          !world->QuerySceneObjectByFileID(scene,17),"Observer order or OnCreate deletion");
    auto* extra=Attach(*world,scene->CreateGameObject("Runtime addition"),"ordinary");
    world->Update(.01f);
    Check(extra->GetLiveScript() && !late.Calls && world->EndExecution(error),"Repeated observer on frame addition");
    RemovesChild::RemoveDuringCreate=false;
    target=scene->CreateGameObject("Replacement",root);
    Check(scene->BindObjectIdentity(target,17,error),error);
    late.Inspect=[&](std::string&) {
        return RemovesChild::Created==1 && world->QuerySceneObjectByFileID(scene,17)==target;
    };
    Check(world->BeginExecution(error) && late.Calls==1 && !removed.Calls &&
          !world->QuerySceneObjectByFileID(scene,17) && world->EndExecution(error),error);
    world->UnregisterListener(&late);
    target=scene->CreateGameObject("No listener",root);
    Check(scene->BindObjectIdentity(target,17,error) && world->BeginExecution(error) &&
          !world->QuerySceneObjectByFileID(scene,17) && world->EndExecution(error) &&
          late.Calls==1 && !RemovesChild::Live && RemovesChild::Released==6,"No-listener startup or cleanup");
    Check(world->DestroyScene(scene),"Cannot clear prepared scene");
    PreparationListener empty(*world);
    Check(world->RegisterListener(&empty),"Cannot observe an empty startup");
    bool rejected=false;
    std::thread worker([&] {
        std::string why;
        rejected=!world->BeginExecution(why) && !why.empty();
    });
    worker.join();
    Check(rejected && !empty.Calls && world->BeginExecution(error) && empty.Calls==1 &&
          world->EndExecution(error),"Empty session or owner-thread preparation");
}

class Waiting final : public TargetedBase<Target::Client>, public IScriptActivationGate {
public:
    static inline int Alive = 0, Released = 0, Frames = 0;
    static inline std::vector<int> Order;
    mutable int Value = 0, Queries = 0;
    explicit Waiting(IGRuntime*) { ++Alive; }
    ~Waiting() override { --Alive; }
    bool IsScriptActivationReady(const IGRuntime*) const noexcept override {
        ++Queries;
        return Value != 0;
    }
    void OnCreate(IGRuntime*) override {
        Order.push_back(Value);
        if (Value < 0) throw std::runtime_error("intentional activation failure");
    }
    void OnInitialized(IGRuntime*) override { Order.push_back(100 + Value); }
    void EarlyUpdate(IGRuntime*,float) override { ++Frames; }
    void FixedUpdate(IGRuntime*,float) override { ++Frames; }
    void Update(IGRuntime*,float) override { ++Frames; }
    void LateUpdate(IGRuntime*,float) override { ++Frames; }
    void OnRelease(IGRuntime*) override { ++Released; }
};

void Activation(const char* sdk) {
    World world(Export(sdk));
    std::string error;
    Check(world && world->SetScriptExecutionDomain(Domain::Client, error) &&
          world->ReplaceGameLogicTypes({}, Internal::ScriptModuleTypes(), {}, error), error);
    auto* scene = world->CreateScene("Activation");
    auto* actor = scene->CreateGameObject("Authored");
    auto* first = Attach(*world, actor, "waiting");
    auto* normal = Attach(*world, actor, "client");
    Check(world->BeginExecution(error), error);
    auto* one = dynamic_cast<IScriptActivation*>(first);
    auto* a = dynamic_cast<const Waiting*>(first->GetLiveScript());
    Check(one && a && one->IsScriptActivationPending() && normal->GetLiveScript() && Waiting::Alive == 1 &&
          !one->ResumeScriptActivation(error) && !error.empty() && one->IsScriptActivationPending(),
          "Unready script bypassed its gate or blocked an unrelated client");
    auto* dynamic = scene->CreateGameObject("Dynamic");
    auto* b = dynamic->AddComponent<Waiting>();
    auto* two = dynamic_cast<IScriptActivation*>(dynamic->GetComponent<IScriptComponent>());
    Check(b && two && two->IsScriptActivationPending(), "Typed addition ignored activation");
    const auto queries = a->Queries + b->Queries;
    world->AdvanceFrame(.02f, 2, .01f);
    world->FixedUpdate(.01f);
    Check(Waiting::Order.empty() && !Waiting::Frames && a->Queries + b->Queries == queries,
          "Waiting scripts were polled or dispatched");
    a->Value = 1;
    b->Value = 2;
    bool rejected = false;
    std::thread worker([&] {
        std::string why;
        rejected = !one->ResumeScriptActivation(why) && !why.empty();
    });
    worker.join();
    Check(rejected && one->IsScriptActivationPending() && Waiting::Order.empty(),
          "Worker activated a script outside its Runtime thread");
    Check(world->BeginConstruction(error) && one->ResumeScriptActivation(error) &&
          two->ResumeScriptActivation(error) && Waiting::Order.empty() && world->EndConstruction(error), error);
    Check(Waiting::Order == std::vector<int>{1,2,101,102} && !one->IsScriptActivationPending() &&
          !one->ResumeScriptActivation(error) && !error.empty(), "Cohort order or duplicate activation");
    world->AdvanceFrame(.01f, 1, .01f);
    Check(Waiting::Frames == 8, "Activated scripts missed a phase");
    first->SetEnabled(false);
    first->SetEnabled(true);
    world->Update(.01f);
    auto* fresh = dynamic_cast<const Waiting*>(first->GetLiveScript());
    Check(fresh && !fresh->Value && one->IsScriptActivationPending() && Waiting::Released == 1,
          "Re-enabled instance reused the previous activation");
    fresh->Value = -1;
    Check(!one->ResumeScriptActivation(error) && !error.empty() && !first->GetLiveScript() &&
          !first->GetScriptError().empty() && Waiting::Released == 2, "Failed activation was not isolated");
    auto* untouched = Attach(*world, scene->CreateGameObject("Pending"), "waiting");
    world->Update(.01f);
    Check(untouched->GetLiveScript() && Waiting::Alive == 2, "Missing a waiting runtime addition");
    Check(world->EndExecution(error) && Waiting::Released == 3 && Waiting::Alive == 0, "Waiting teardown");
    Check(world->BeginExecution(error) && Waiting::Alive == 3 && one->IsScriptActivationPending() &&
          two->IsScriptActivationPending(), "Activation leaked across sessions");
    Check(world->EndExecution(error) && Waiting::Released == 3 && Waiting::Alive == 0, "Restart teardown");
}

struct Nesting {
    IGRuntime* OuterWorld = nullptr;
    IGameObject* OtherActor = nullptr;
    const IScript* OuterScript = nullptr;
    int Constructed = 0, Called = 0, Released = 0, Destroyed = 0, Restored = 0;
    bool Correct = true;
    bool InOuter() const { return OuterWorld->IsInvokingScript(OuterScript); }
} nesting;

class Inner final : public ScriptBehaviour {
    IGRuntime* World;
public:
    explicit Inner(IGRuntime* world) : World(world) {
        ++nesting.Constructed;
        nesting.Correct &= !nesting.InOuter() && !World->IsInvokingScript(this);
    }
    void OnCreate(IGRuntime*) override {
        ++nesting.Called;
        nesting.Correct &= !nesting.InOuter() && World->IsInvokingScript(this);
        throw std::runtime_error("nested create");
    }
    void OnRelease(IGRuntime*) override {
        ++nesting.Released;
        nesting.Correct &= !nesting.InOuter() && World->IsInvokingScript(this);
        throw std::runtime_error("nested release");
    }
    ~Inner() override {
        ++nesting.Destroyed;
        nesting.Correct &= !nesting.InOuter() && !World->IsInvokingScript(this);
    }
};

class Outer final : public ScriptBehaviour {
public:
    explicit Outer(IGRuntime*) {}
    void Update(IGRuntime* world,float) override {
        nesting.OuterWorld = world;
        nesting.OuterScript = this;
        for (auto* actor : {_GameObject, nesting.OtherActor}) {
            nesting.Correct &= nesting.InOuter() && !world->IsInvokingScript(nullptr);
            nesting.Correct &= !actor->AddComponent<Inner>();
            if (nesting.InOuter()) ++nesting.Restored;
        }
        nesting.OuterScript = nullptr;
    }
};

void NestedDispatch(const char* sdk) {
    World a(Export(sdk)), b(Export(sdk));
    std::string error;
    for (auto* runtime : {a.get(), b.get()})
        Check(runtime && runtime->ReplaceGameLogicTypes({}, Internal::ScriptModuleTypes(), {}, error), error);
    auto* wrapper = Attach(*a, a->CreateScene("First")->CreateGameObject("Parent"), "outer");
    nesting.OtherActor = b->CreateScene("Second")->CreateGameObject("Peer");
    Check(a->BeginExecution(error) && b->BeginExecution(error), error);
    a->Update(.01f);
    Check(nesting.Correct && nesting.Constructed == 2 && nesting.Called == 2 &&
          nesting.Released == 2 && nesting.Destroyed == 2 && nesting.Restored == 2 &&
          wrapper->GetLiveScript() && !a->IsInvokingScript(wrapper->GetLiveScript()) &&
          !b->IsInvokingScript(wrapper->GetLiveScript()), "Nested dispatch leaked or lost its caller");
    Check(a->EndExecution(error) && b->EndExecution(error), error);
    nesting = {};
}

enum class Fault { None, Create, Update, Skip, Repeat, ReleaseHook, ReleaseBody, Restart };
struct Trace {
    Fault Mode = Fault::None;
    int Created = 0, Released = 0, Destroyed = 0, Updated = 0, Exceptions = 0;
    bool Correct = true;
    std::vector<Phase> Wrapped, Actual;
} trace;

class Wrapped final : public ScriptBehaviour {
public:
    explicit Wrapped(IGRuntime*) { ++trace.Created; }
    ~Wrapped() override { ++trace.Destroyed; }
    void DispatchScriptLifecycle(IGRuntime* runtime, Phase phase,
                                 const std::function<void()>& invoke) override {
        trace.Wrapped.push_back(phase);
        trace.Correct &= runtime && runtime->IsExecuting() && runtime->IsInvokingScript(this);
        if (phase == Phase::OnRelease && trace.Mode == Fault::ReleaseHook) throw std::runtime_error("release hook");
        if (phase == Phase::Update && trace.Mode == Fault::Skip) return;
        try {
            invoke();
            if (phase == Phase::Update && trace.Mode == Fault::Repeat) invoke();
        } catch (...) {
            trace.Correct &= runtime->IsInvokingScript(this);
            ++trace.Exceptions;
            throw;
        }
        trace.Correct &= runtime->IsInvokingScript(this) && !trace.Actual.empty() && trace.Actual.back() == phase;
    }
    void OnCreate(IGRuntime*) override {
        trace.Actual.push_back(Phase::OnCreate);
        if (trace.Mode == Fault::Create) throw std::runtime_error("create");
    }
    void OnInitialized(IGRuntime*) override { trace.Actual.push_back(Phase::OnInitialized); }
    void EarlyUpdate(IGRuntime*,float) override { trace.Actual.push_back(Phase::EarlyUpdate); }
    void FixedUpdate(IGRuntime*,float) override { trace.Actual.push_back(Phase::FixedUpdate); }
    void Update(IGRuntime*,float) override {
        trace.Actual.push_back(Phase::Update);
        ++trace.Updated;
        if (trace.Mode == Fault::Update) throw std::runtime_error("update");
        if (trace.Mode == Fault::Restart) {
            auto* self = _GameObject->GetComponent<IScriptComponent>();
            self->SetEnabled(false);
            self->SetEnabled(true);
            trace.Correct &= !self->GetLiveScript() && trace.Destroyed == 0;
        }
    }
    void LateUpdate(IGRuntime*,float) override { trace.Actual.push_back(Phase::LateUpdate); }
    void OnRelease(IGRuntime* runtime) override {
        trace.Correct &= runtime->IsInvokingScript(this);
        trace.Actual.push_back(Phase::OnRelease);
        ++trace.Released;
        if (trace.Mode == Fault::ReleaseBody) throw std::runtime_error("release");
    }
};

void Lifecycle(const char* sdk) {
    World world(Export(sdk));
    std::string error;
    Check(world && world->RegisterScriptType(Internal::ScriptModuleTypes().back(), error), error);
    auto* wrapper = Attach(*world, world->CreateScene("Hooks")->CreateGameObject("Subject"), "wrapped");
    for (const auto fault : {Fault::None, Fault::Create, Fault::Update, Fault::Skip, Fault::Repeat,
                             Fault::ReleaseHook, Fault::ReleaseBody, Fault::Restart}) {
        trace = {};
        trace.Mode = fault;
        const bool began = world->BeginExecution(error);
        Check(began == (fault != Fault::Create), "Hook changed initialization result");
        if (began) {
            world->AdvanceFrame(.02f, 2, .01f);
            if (fault == Fault::Update || fault == Fault::Skip || fault == Fault::Repeat)
                Check(!wrapper->GetLiveScript() && !wrapper->GetScriptError().empty(), "Hook failure not isolated");
            if (fault == Fault::Restart)
                Check(trace.Created == 2 && trace.Released == 1 && wrapper->GetLiveScript(), "Restart not deferred");
            Check(world->EndExecution(error), error);
        }
        Check(trace.Correct && trace.Created == trace.Destroyed && trace.Created == trace.Released &&
              !wrapper->GetLiveScript(), "Hook order or teardown mismatch");
        if (fault == Fault::None)
            Check(trace.Wrapped == trace.Actual && trace.Actual == std::vector<Phase>{
                    Phase::OnCreate, Phase::OnInitialized, Phase::EarlyUpdate, Phase::FixedUpdate,
                    Phase::FixedUpdate, Phase::Update, Phase::LateUpdate, Phase::OnRelease}, "Wrong hook sequence");
        if (fault == Fault::Create || fault == Fault::Update || fault == Fault::ReleaseBody)
            Check(trace.Exceptions == 1, "Wrapper could not observe lifecycle exception");
        if (fault == Fault::Repeat) Check(trace.Updated == 1, "Callback body ran twice");
        if (fault == Fault::Skip) Check(trace.Updated == 0, "Skipped body was replayed");
    }
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        Internal::RegisterScriptClass<Server>("server", "Server", __FILE__, {"server",1});
        Internal::RegisterScriptClass<Client>("client", "Client", __FILE__, {"client",1});
        Internal::RegisterScriptClass<Ordinary>("ordinary", "Ordinary", __FILE__, {"ordinary",1});
        Internal::RegisterGameModuleClass<Service<Target::Server>>("ServerService", "srv", __FILE__);
        Internal::RegisterGameModuleClass<Service<Target::Client>>("ClientService", "cli", __FILE__);
        Domains(argv[1]);
        Internal::RegisterScriptClass<Wrapped>("wrapped", "Wrapped", __FILE__, {"wrapped",1});
        Lifecycle(argv[1]);
        Internal::RegisterScriptClass<Outer>("outer", "Outer", __FILE__, {"outer",1});
        Internal::RegisterScriptClass<Inner>("inner", "Inner", __FILE__, {"inner",1});
        NestedDispatch(argv[1]);
        Internal::RegisterScriptClass<Waiting>("waiting", "Waiting", __FILE__, {"waiting",1});
        Activation(argv[1]);
        Internal::RegisterScriptClass<RemovesChild>("remover","RemovesChild",__FILE__,{"remover",1},
            {Internal::MakeField<RemovesChild>("child","Child",&RemovesChild::Child,static_cast<IGameObject*>(nullptr))});
        Preparation(argv[1]);
        std::cout << "Script domains, pre-construction filtering and protected lifecycle dispatch passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
