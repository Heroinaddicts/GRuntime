#include "GRuntimeExport.h"
#include "Internal/RuntimeScriptBindings.h"
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
using namespace GRuntime;
void Check(bool ok,const std::string& message) {
    if(!ok)throw std::runtime_error(message);
}
constexpr char Type[]="ac4148eea5284a64b80ce41dfe49ca55";
unsigned scalarReads=0,objectReads=0,componentReads=0;
class Observer final : public ScriptBehaviour {
public:
    explicit Observer(IGRuntime*) {}
    int Value=7;
    IGameObject* Target=nullptr;
    std::vector<ITransformComponent*> Links;
    Observer* Peer=nullptr;
    IScriptComponent* Wrapper=nullptr;
    // Unserialized test controls. The first release redirects a live reference
    // to the next sibling before the next destruction step.
    Observer* Receiver=nullptr;
    IGameObject* Redirect=nullptr;
    bool* Cleared=nullptr;
    void OnRelease(IGRuntime*) override {
        if(!Receiver)return;
        *Cleared=!Receiver->Peer&&!Receiver->Wrapper&&!Receiver->Target;
        Receiver->Target=Redirect;
        Receiver->Links[0]=Redirect->GetTransform();
    }
};
ScriptFieldInfo Reference(const char* type) {
    ScriptFieldInfo schema;
    schema.ID="element";schema.Name="Element";
    schema.Default.Kind=ScriptValueKind::Component;
    schema.ComponentType=type;
    return schema;
}
ScriptFieldRegistration CountReads(ScriptFieldRegistration field,unsigned& count) {
    field.Read=[read=field.Read,&count](const IScript& script,ScriptValue& value,
                                        const ScriptReferenceContext& context,std::string& error) {
        ++count;
        return read(script,value,context,error);
    };
    return field;
}
ScriptTypeRegistration Registration() {
    ScriptFieldInfo links;
    links.Default.Kind=ScriptValueKind::Sequence;
    links.Children={Reference("GRuntime.Transform")};
    using Internal::MakeField;
    Internal::RegisterScriptClass<Observer>(Type,"Observer","Observer.hpp",{"0123456789abcdef0123456789abcdef",1},{
        CountReads(MakeField<Observer>("value","Value",&Observer::Value,7),scalarReads),
        CountReads(MakeField<Observer>("target","Target",&Observer::Target,static_cast<IGameObject*>(nullptr)),objectReads),
        CountReads(MakeField<Observer>("links","Links",&Observer::Links,links),componentReads),
        MakeField<Observer>("peer","Peer",&Observer::Peer,Reference(Type)),
        MakeField<Observer>("wrapper","Wrapper",&Observer::Wrapper,Reference("GRuntime.ScriptComponent"))
    });
    return Internal::ScriptModuleTypes().back();
}

void CheckReleaseOrder(IGRuntime& runtime,IScene& scene,Observer& observer) {
    auto* parent=scene.CreateGameObject("Batch");
    auto* next=scene.CreateGameObject("Next",parent);
    auto* first=scene.CreateGameObject("First",parent);
    auto* peer=first->AddComponent<Observer>();
    auto* wrapper=first->GetComponent<IScriptComponent>();
    Check(peer&&wrapper&&runtime.IsComponentType(peer,Type)&&runtime.IsComponentType(wrapper,Type),
          "Native alias or wrapper lookup failed");
    observer.Target=first;
    observer.Peer=peer;
    observer.Wrapper=wrapper;
    observer.Links={nullptr};
    bool cleared=false;
    peer->Receiver=&observer;
    peer->Redirect=next;
    peer->Cleared=&cleared;
    const IComponent* dead=next->GetTransform();
    Check(scene.DestroyGameObject(parent),"Cannot destroy subtree");
    Check(cleared&&!observer.Target&&!observer.Links.at(0),"Release order or direct assignment invalidation changed");
    Check(!runtime.IsComponentType(dead,"GRuntime.Component")&&!runtime.IsComponentType(peer,Type)&&
          !runtime.IsComponentType(wrapper,Type),"Removed addresses still resolve");
}

void RunBatch(IScene& scene,Observer& observer,unsigned background,unsigned count,bool benchmark) {
    auto* branch=scene.CreateGameObject("Transient");
    auto* stable=observer.GetGameObject()->GetTransform();
    for(unsigned i=0;i<count;++i) {
        auto* child=scene.CreateGameObject("Node",branch);
        Check(child&&child->AddComponent<IMeshComponent>()&&child->AddComponent<IMeshRendererComponent>(),
              "Cannot populate transient subtree");
        if(!i)observer.Target=child;
    }
    observer.Links={stable,observer.Target->GetTransform(),stable};
    scalarReads=objectReads=componentReads=0;
    const auto start=std::chrono::steady_clock::now();
    const bool destroyed=scene.DestroyGameObject(branch);
    const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start);
    Check(destroyed&&!observer.Target&&observer.Links.size()==3&&observer.Links[0]==stable&&
          !observer.Links[1]&&observer.Links[2]==stable&&observer.Value==7,"Wrong reference cleared");
    std::cout<<"background="<<background<<" nodes="<<count+1<<" components="<<3*count+1
             <<" destroy_ms="<<elapsed.count()<<" scalar_reads="<<scalarReads
             <<" object_reads="<<objectReads<<" link_reads="<<componentReads<<'\n';
    if(!benchmark) {
        Check(!scalarReads,"Invalidation read a scalar-only field");
        Check(objectReads<=count+1&&componentReads<=3*count+1,"Invalidation read unrelated field kinds");
    }
}

void BenchmarkPlainSubtree(IScene& scene) {
    for(unsigned sample=0;sample<5;++sample) {
        auto* branch=scene.CreateGameObject("Unobserved");
        for(unsigned i=0;i<2048;++i)Check(scene.CreateGameObject("Leaf",branch),"Cannot create leaf");
        const auto start=std::chrono::steady_clock::now();
        const bool destroyed=scene.DestroyGameObject(branch);
        const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start);
        Check(destroyed,"Plain subtree destruction failed");
        std::cout<<"plain_nodes=2049 destroy_ms="<<elapsed.count()<<'\n';
    }
}
}

int main(int argc,char** argv) {
    try {
        Check(argc>=2,"Expected Runtime directory and optional --benchmark");
        const bool benchmark=argc>2&&std::string_view(argv[2])=="--benchmark";
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime),"Cannot load Runtime");
        const auto registration=Registration();
        std::string error;
        Check(runtime->RegisterScriptType(registration,error),error);
        auto* scene=runtime->CreateScene("References");
        if(benchmark)BenchmarkPlainSubtree(*scene);
        auto* owner=scene->CreateGameObject("Observer");
        Check(runtime->AddScriptComponent(owner,Type,registration.Source,0,error),error);
        const unsigned background=benchmark?20000:32;
        for(unsigned i=0;i<background;++i)Check(scene->CreateGameObject("Other"),"Cannot populate scene");
        Check(runtime->BeginExecution(error),error);
        auto* observer=owner->GetComponent<Observer>();
        Check(observer,"Missing observer");
        if(benchmark) {
            std::cout<<"First batch including any lazy address indexing\n";
            RunBatch(*scene,*observer,background,96,true);
            std::cout<<"Repeated batches\n";
        }
        CheckReleaseOrder(*runtime,*scene,*observer);
        for(unsigned i=0;i<(benchmark?5u:1u);++i)RunBatch(*scene,*observer,background,benchmark?96:8,benchmark);
        Check(runtime->EndExecution(error),error);
        auto* transform=owner->GetTransform();
        Check(runtime->ParkAuthoringScenes({scene->GetInstanceID()},error),error);
        Check(!runtime->IsComponentType(transform,"GRuntime.Component"),"Parked component remained reachable");
        Check(runtime->RestoreAuthoringScenes(error),error);
        Check(runtime->IsComponentType(transform,"GRuntime.Component"),"Restored component did not resolve");
        Check(runtime->DestroyScene(scene),"Cannot destroy test scene");
        Check(!runtime->IsComponentType(transform,"GRuntime.Component"),"Retired scene component still resolves");
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
