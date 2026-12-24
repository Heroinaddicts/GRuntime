#include "GRuntimeExport.h"
#include "AnimatorOperationProbe.h"
#include "RuntimeResourceApi.h"
#include "RuntimeSceneStateApi.h"
#include "RuntimePropertyObserver.h"
#include "RuntimeTerrainVegetationApi.h"
#include "Internal/RuntimeScriptBindings.h"
#include "PrefabDocument.h"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {
void Check(bool value,const std::string& error){if(!value)throw std::runtime_error(error);}
int Created=0,Initialized=0,Released=0;
bool FailInitialization=false;
const GRuntime::ResourceReference Source{"0123456789abcdef0123456789abcdef",1};
}
class PrefabProbe final:public GRuntime::ScriptBehaviour,public GRuntime::IScriptActivationGate {
public:
    static constexpr auto GameSproutScriptTarget=GRuntime::ScriptTarget::Client;
    explicit PrefabProbe(GRuntime::IGRuntime*) {}
    GRuntime::IGameObject* Target=nullptr;
    int InitialValue=0;
    mutable bool Ready=false;
    bool IsScriptActivationReady(const GRuntime::IGRuntime* runtime)const noexcept override {
        return runtime->GetScriptExecutionDomain()!=GRuntime::ScriptExecutionDomain::Client || Ready;
    }
    void OnCreate(GRuntime::IGRuntime* runtime)override {
        ++Created;
        if(_GameObject->GetTransform()->GetLocalPosition().X==17)
            Check(InitialValue==53,"Caller values not visible at activation");
        GRuntime::ResourceReference resource;
        std::uint64_t root=0,source=0;
        Check(runtime->GetPrefabOrigin(_GameObject,resource,root,source)&&root==_GameObject->GetInstanceID()&&source==10,
              "Missing prefab root identity during OnCreate");
        Check(runtime->GetPrefabOrigin(Target,resource,root,source)&&root==_GameObject->GetInstanceID()&&source==20,
              "Missing prefab child identity during OnCreate");
        Check(Target&&Target==_GameObject->FindChild("Target"),"Prefab OnCreate has an unresolved/cross-instance reference");
        Check(Target->GetTransform()->GetLocalPosition().X==3,"Prefab OnCreate ran before authored child properties");
        Check(_GameObject->GetComponent<GRuntime::IImageComponent>(),"Prefab OnCreate ran before all components existed");
        auto* animator=_GameObject->GetComponent<GRuntime::IAnimatorComponent>();
        Check(animator&&animator->SetSpeed(animator->GetSpeed()),"Explicit OnCreate operation failed");
    }
    void OnInitialized(GRuntime::IGRuntime*)override {
        ++Initialized;
        auto* animator=_GameObject->GetComponent<GRuntime::IAnimatorComponent>();
        auto* skin=Target->GetComponent<GRuntime::ISkinnedMeshRendererComponent>();
        Check(animator&&animator->GetNodeBindings().size()==1&&animator->GetNodeBindings()[0].ObjectID==Target->GetInstanceID(),"Prefab Animator binding was not remapped");
        Check(skin&&skin->GetAnimatorObjectID()==_GameObject->GetInstanceID(),"Prefab skin references another instance");
        if(FailInitialization)throw std::runtime_error("Intentional Prefab initialization failure");
    }
    void OnRelease(GRuntime::IGRuntime*)override {++Released;}
};
namespace {
Json::Value Component(const char* name,std::uint64_t id) {
    Json::Value result(Json::objectValue);result["Type"]=std::string("GRuntime.")+name;result["ID"]=Json::UInt64(id);return result;
}
Json::Value Template() {
    Json::Value data(Json::objectValue);data["Version"]=GRuntime::SceneDocumentVersion;data["Name"]="Prefab";data["NextObjectID"]=Json::UInt64(200);
    data["Objects"]=Json::Value(Json::arrayValue);
    Json::Value root(Json::objectValue);root["ID"]=Json::UInt64(10);root["ParentID"]=Json::UInt64(0);root["Name"]="Root";root["Components"]=Json::Value(Json::arrayValue);
    auto script=Component("ScriptComponent",100);script["InstanceID"]=Json::UInt64(7);script["ScriptTypeID"]="prefab-probe";
    script["Source"]["Guid"]=Source.Guid;script["Source"]["LocalID"]=Json::UInt64(Source.LocalID);script["Enabled"]=true;
    script["Fields"]["target"]["Kind"]="SceneObject";script["Fields"]["target"]["Value"]["ObjectFileID"]=Json::UInt64(20);
    root["Components"].append(script);root["Components"].append(Component("Image",101));
    auto animator=Component("Animator",102);animator["Speed"]=1;animator["PlayOnStart"]=false;animator["Loop"]=true;
    animator["Bindings"]=Json::Value(Json::arrayValue);Json::Value binding;binding["Path"]="Target";binding["ObjectFileID"]=Json::UInt64(20);animator["Bindings"].append(binding);
    root["Components"].append(animator);data["Objects"].append(root);
    Json::Value target(Json::objectValue);target["ID"]=Json::UInt64(20);target["ParentID"]=Json::UInt64(10);target["Name"]="Target";target["Components"]=Json::Value(Json::arrayValue);
    auto transform=Component("Transform",103);transform["Position"]=Json::Value(Json::arrayValue);transform["Position"].append(3);transform["Position"].append(0);transform["Position"].append(0);target["Components"].append(transform);
    auto skin=Component("SkinnedMeshRenderer",104);skin["AnimatorObjectFileID"]=Json::UInt64(10);target["Components"].append(skin);data["Objects"].append(target);
    return data;
}
void CheckPackedVegetation(GRuntime::IGRuntime& runtime) {
    using namespace GRuntime;
    auto document=Template();
    auto& objects=document["Objects"];
    objects.resize(1);
    auto& components=objects[0]["Components"];
    components.clear();
    auto vegetation=Component("TerrainVegetation",105);
    Json::Value resource;
    resource["Guid"]=Source.Guid;
    resource["LocalID"]=Json::UInt64(1);
    vegetation["Source"]=resource;
    for(bool far : {false,true}) {
        Json::Value part;
        part["Mesh"]=resource;
        part["MinDistance"]=far?95.25:0.;
        part["MaxDistance"]=far?0.:95.25;
        vegetation["Parts"].append(part);
    }
    for(unsigned i=0;i<2;++i) {
        Json::Value instance;
        instance["ID"]=Json::UInt64(9007199254740993ull+i);
        Mat4 matrix;
        matrix(0,3)=.125f+i;
        for(float component:matrix.Data)instance["LocalTransform"].append(double(component));
        vegetation["Instances"].append(instance);
    }
    components.append(vegetation);
    PrefabData prefab;
    std::string error;
    Check(PrefabDocument::Encode(document,prefab.Bytes,error),error);
    auto* scene=runtime.CreateScene("Packed vegetation");
    std::vector<PrefabObjectMapping> mapping;
    auto* node=runtime.InstantiatePrefabData(scene,prefab,nullptr,mapping,error);
    Check(node,error);
    const auto* group=node->GetComponent<ITerrainVegetationComponent>();
    Check(group,"Packed vegetation component missing");
    const auto& data=group->GetData();
    Check(data.Parts.size()==2&&data.Parts[0].MaxDistance==95.25f&&data.Parts[1].MinDistance==95.25f&&
          data.Parts[1].MaxDistance==0&&data.Instances.size()==2&&data.Instances[0].ID==9007199254740993ull&&
          data.Instances[1].LocalTransform(0,3)==1.125f,"Published vegetation ranges, IDs or transforms changed");
    Check(runtime.DestroyScene(scene),"Release packed vegetation");
    std::cout<<"PASS packed vegetation prefab: two authored ranges, exact 64-bit IDs and affine placements\n";
}
class Provider final:public GRuntime::IRuntimeResourceProvider {
public:
    GRuntime::PrefabData Data;
    std::uint64_t GetRevision()const override{return 1;}
    bool LoadMesh(const GRuntime::ResourceReference&,GRuntime::MeshRenderData&,std::string&)override{return false;}
    bool LoadTexture(const GRuntime::ResourceReference&,GRuntime::TextureRenderData&,std::string&)override{return false;}
    bool LoadMaterial(const GRuntime::ResourceReference&,GRuntime::MaterialRenderData&,std::string&)override{return false;}
    bool LoadPrefab(const GRuntime::ResourceReference&,GRuntime::PrefabData& output,std::string& error)override {output=Data;error.clear();return true;}
};
void CheckPaths(const Provider& provider) {
    using namespace GRuntime;
    std::string error;
    for(const auto path:{"", "/a.prefab", "a\\b.prefab", "D:/a.prefab", "../a.prefab",
        "a/../b.prefab", "a//b.prefab", "./a.prefab", "a.prefab/", "A.PREFAB", ".prefab"}) {
        auto result=Source;
        Check(!IsValidPrefabPath(path)&&!provider.ResolvePrefabPath(path,result,error)&&
              result==ResourceReference{}&&!error.empty(),"Invalid prefab path accepted");
    }
    auto result=Source;
    Check(IsValidPrefabPath("Prefabs/Character.prefab")&&
          !provider.ResolvePrefabPath("Prefabs/Character.prefab",result,error)&&
          result==ResourceReference{}&&!error.empty(),"Unsupported lookup kept a stale reference");
}
class AssemblyProbe final : public GRuntime::ScriptBehaviour {
public:
    explicit AssemblyProbe(GRuntime::IGRuntime*) {}
    int Runs=0;
    std::uint64_t Spawned=0;
    std::string Failure;
    void FixedUpdate(GRuntime::IGRuntime* runtime,float) override {
        if(Runs++)return;
        try {
            using namespace GRuntime;
            std::string error;
            auto* scene=_GameObject->GetScene();
            std::vector<PrefabObjectMapping> mapping;
            Check(runtime->BeginConstruction(error)&&runtime->BeginConstruction(error),error);
            auto* root=runtime->InstantiatePrefab(scene,Source,_GameObject,mapping,error);
            Check(root,error);
            Spawned=root->GetInstanceID();
            Check(root->Parent()==_GameObject&&root->FindChild("Target")&&root->GetScene()==scene&&
                  mapping.size()==2&&runtime->IsExecuting()&&!Created,"Missing synchronous prefab graph");
            root->GetTransform()->SetLocalPosition({17,0,0});
            auto* prepared=root->GetComponent<PrefabProbe>();
            Check(prepared&&prepared->Target==root->FindChild("Target"),"Typed prefab instance not ready");
            prepared->InitialValue=53;
            root->ForeachChild([&](IGameObject*) {
                Check(!runtime->InstantiatePrefab(scene,Source,root,mapping,error),"Nested traversal escaped the operation barrier");
            });
            auto* doomed=runtime->InstantiatePrefab(scene,Source,root,mapping,error);
            Check(doomed&&scene->DestroyGameObject(doomed),"Cannot destroy before activation");
            Check(!runtime->InstantiatePrefab(scene,Source,doomed,mapping,error)&&!error.empty(),
                  "Accepted a pending-destroy parent");
            Check(runtime->EndConstruction(error)&&runtime->EndConstruction(error)&&!Created,
                  "Activation escaped callback scope");
        }catch(const std::exception& e){Failure=e.what();}
    }
};
void CheckInStep(GRuntime::IGRuntime& runtime,Provider& provider) {
    using namespace GRuntime;
    std::string error;
    Internal::RegisterScriptClass<AssemblyProbe>("assembly-probe","AssemblyProbe","Assembly.hpp",Source,{});
    Check(runtime.RegisterScriptType(Internal::ScriptModuleTypes().back(),error),error);
    runtime.SetResourceProvider(&provider);
    auto* scene=runtime.CreateScene("Assembly");
    auto* owner=scene->CreateGameObject("Driver");
    Check(runtime.AddScriptComponent(owner,"assembly-probe",Source,1,error)&&runtime.BeginExecution(error),error);
    auto* script=owner->GetComponent<AssemblyProbe>();Check(script,"Driver not active");
    Test::AnimatorOperationProbe playback;
    Check(runtime.RegisterAnimatorOperationObserver(&playback),"Cannot observe prefab playback");
    runtime.FixedUpdate(.02f);
    Check(script->Runs==1&&script->Failure.empty()&&script->Spawned,script->Failure);
    auto* root=runtime.QueryGameObject(script->Spawned);
    Check(root&&root->GetTransform()->GetLocalPosition().X==17&&root->GetChildCount()==1&&
          Created==1&&Initialized==1,"Incorrect initial state or double activation");
    Check(playback.Calls.size()==1&&playback.Calls.front().Kind==AnimatorOperationKind::SetSpeed&&
          playback.Calls.front().ObjectID==root->GetInstanceID(),
          "Prefab settings generated commands or silenced the first explicit OnCreate operation");
    runtime.UnregisterAnimatorOperationObserver(&playback);
    bool rejected=false,observerRejected=false;
    std::thread foreign([&]{
        observerRejected=!runtime.RegisterAnimatorOperationObserver(&playback);
        std::vector<PrefabObjectMapping> mapping;std::string detail;
        rejected=!runtime.InstantiatePrefabData(scene,provider.Data,nullptr,mapping,detail)&&!detail.empty();
    });
    foreign.join();Check(rejected,"Cross-thread assembly accepted");
    Check(observerRejected,"Observer accepted registration off the world owner thread");
    std::vector<PrefabObjectMapping> mapping;
    scene->ForeachChild([&](IGameObject*) {
        Check(!runtime.InstantiatePrefabData(scene,provider.Data,nullptr,mapping,error),"Traversal allowed assembly");
    });
    FailInitialization=true;
    Check(runtime.BeginConstruction(error),"Cannot start batch");
    auto* failed=runtime.InstantiatePrefab(scene,Source,nullptr,mapping,error);
    Check(failed,error);const auto id=failed->GetInstanceID();
    Check(!runtime.EndConstruction(error)&&!error.empty()&&!runtime.QueryGameObject(id),
          "Failed deferred activation left a live prefab");
    FailInitialization=false;
    Check(runtime.EndExecution(error)&&runtime.DestroyScene(scene)&&Released==2,"Release imbalance");
    Created=Initialized=Released=0;
}
void CheckWaitingPrefab(GRuntime::IGRuntime& runtime,Provider& provider) {
    using namespace GRuntime;
    std::string error;
    // Give the root an explicit transform. Otherwise its implicit transform is
    // allocated after every child, hiding allocation collisions on detachment.
    auto data=Template();
    data["Objects"][0]["Components"].append(Component("Transform",105));
    Check(PrefabDocument::Encode(data,provider.Data.Bytes,error),error);
    auto* scene=runtime.CreateScene("Waiting prefab");
    runtime.SetResourceProvider(&provider);
    Check(runtime.SetScriptExecutionDomain(ScriptExecutionDomain::Client,error)&&runtime.BeginExecution(error),error);
    std::vector<PrefabObjectMapping> mapping;
    auto* root=runtime.InstantiatePrefab(scene,Source,nullptr,mapping,error);
    Check(root,error);
    auto* wrapper=root->GetComponent<IScriptComponent>();
    auto* activation=dynamic_cast<IScriptActivation*>(wrapper);
    const auto* instance=dynamic_cast<const PrefabProbe*>(wrapper->GetLiveScript());
    Check(activation&&activation->IsScriptActivationPending()&&instance&&instance->Target==root->FindChild("Target")&&
          !Created&&!Initialized,"Waiting prefab ran callbacks before fields were ready");
    const auto rootID=root->GetInstanceID();
    ResourceReference resource;
    std::uint64_t origin=0,source=0;
    Check(runtime.GetPrefabOrigin(instance->Target,resource,origin,source)&&resource==Source&&origin==rootID&&source==20,
          "Waiting prefab did not publish its resource and original child ID");
    instance->Ready=true;
    Check(activation->ResumeScriptActivation(error)&&Created==1&&Initialized==1,error);
    auto* moved=instance->Target;
    const auto childID=moved->GetInstanceID();
    auto* retention=dynamic_cast<IDetachedObjectRetention*>(&runtime);
    std::uint64_t childFile=0,transformFile=0;
    Check(retention&&runtime.GetSceneObjectFileID(moved,childFile)&&
          runtime.GetSceneComponentFileID(moved->GetTransform(),transformFile),
          "Prefab child lacks its FileIDs or detached retention extension");
    Check(moved->SetParent(nullptr,false)&&retention->HoldDetachedObject(moved,true,error)&&
          runtime.EndFrame(error)&&runtime.EndFrame(error),error);
    Check(runtime.QueryGameObject(childID)==moved&&!instance->Target&&
          !runtime.QuerySceneObjectByFileID(scene,childFile)&&!runtime.QuerySceneComponentByFileID(scene,transformFile)&&
          !runtime.GetPrefabOrigin(moved,resource,origin,source),"Hidden prefab child remained visible or was reclaimed");
    // The last member owns the highest FileIDs. A new prefab must allocate past
    // them even though neither the object nor its components can be enumerated.
    std::vector<PrefabObjectMapping> secondMapping;
    auto* second=runtime.InstantiatePrefab(scene,Source,nullptr,secondMapping,error);
    Check(second,"Cannot instantiate a second prefab while its sibling has a detached member: "+error);
    std::uint64_t secondFile=0;
    Check(runtime.GetSceneObjectFileID(second,secondFile)&&secondFile>transformFile,
          "New prefab allocation did not advance beyond reserved component IDs");
    Check(!instance->Target&&root->AddChild(moved,false)&&instance->Target==moved&&
          runtime.QuerySceneObjectByFileID(scene,childFile)==moved&&
          runtime.QuerySceneComponentByFileID(scene,transformFile)==moved->GetTransform()&&
          runtime.GetPrefabOrigin(moved,resource,origin,source)&&resource==Source&&origin==rootID&&source==20&&
          scene->DestroyGameObject(second),"Reattached member did not recover its original source and script reference");
    Check(scene->AddChild(moved,false)&&scene->DestroyGameObject(root)&&
          runtime.GetPrefabOrigin(moved,resource,origin,source)&&resource==Source&&origin==rootID&&source==20,
          "A moved child lost its original identity when its original parent was destroyed");
    auto* raw=runtime.InstantiatePrefabData(scene,provider.Data,nullptr,mapping,error);
    Check(raw&&runtime.GetPrefabOrigin(raw,resource,origin,source)&&resource==ResourceReference{}&&
          origin==raw->GetInstanceID()&&source==10,"Raw prefab inherited an unrelated resource");
    auto* last=scene->CreateGameObject("Last FileID");
    const auto lastID=last->GetInstanceID();
    Check(scene->BindObjectIdentity(last,std::numeric_limits<std::uint64_t>::max(),error)&&
          last->SetParent(nullptr,false)&&retention->HoldDetachedObject(last,true,error)&&runtime.EndFrame(error),error);
    const auto count=scene->GetChildCount();
    std::vector<PrefabObjectMapping> unchanged{{999,888}};
    Check(!runtime.InstantiatePrefab(scene,Source,nullptr,unchanged,error)&&
          error.find("identity space exhausted")!=std::string::npos&&scene->GetChildCount()==count&&
          unchanged.size()==1&&unchanged.front().ObjectID==888&&runtime.QueryGameObject(lastID)==last,
          "Detached maximum object ID wrapped or failed to roll back");
    auto* other=runtime.CreateScene("Separate FileID scope");
    Check(other&&runtime.InstantiatePrefab(other,Source,nullptr,mapping,error)&&runtime.DestroyScene(other),
          "A separate scene inherited the exhausted ID range");
    Check(retention->HoldDetachedObject(last,false,error)&&runtime.EndFrame(error)&&!runtime.QueryGameObject(lastID)&&
          runtime.InstantiatePrefab(scene,Source,nullptr,mapping,error),"Reclaimed FileID range remained reserved");
    Check(runtime.EndExecution(error)&&runtime.DestroyScene(scene)&&Created==1&&Initialized==1&&Released==1,
          "Never-activated prefab leaked a business callback");
    runtime.SetResourceProvider(nullptr);
    Created=Initialized=Released=0;
}
void CheckRigidbodyInterpolationDocument(GRuntime::IGRuntime& runtime) {
    using GRuntime::IRigidbodyComponent;
    auto* authored=runtime.CreateScene("Rigidbody interpolation document");
    auto* interpolated=authored->CreateGameObject("Interpolate")->AddComponent<IRigidbodyComponent>();
    auto* defaultBody=authored->CreateGameObject("Default")->AddComponent<IRigidbodyComponent>();
    Check(interpolated&&interpolated->SetInterpolate(true)&&defaultBody&&!defaultBody->GetInterpolate(),
          "Cannot configure document interpolation fixture");
    const auto defaultData=SceneDocument::SerializeComponent(*defaultBody,{});
    Check(!defaultData["Settings"].isMember("Interpolate"),"The default Rigidbody should keep the existing document format");
    SceneDocument::ObjectIDs ids;
    Json::Value document;
    std::string error;
    Check(SceneDocument::Serialize(*authored,ids,document,error),error);
    GRuntime::IScene* restored=nullptr;
    Check(SceneDocument::Instantiate(document,runtime,restored,error),error);
    Check(restored->FindChild("Interpolate")->GetComponent<IRigidbodyComponent>()->GetInterpolate()&&
          !restored->FindChild("Default")->GetComponent<IRigidbodyComponent>()->GetInterpolate(),
          "Document round trip did not preserve opted-in and older uncategorized Rigidbody settings");
    Check(runtime.DestroyScene(authored)&&runtime.DestroyScene(restored),"Cannot release interpolation fixture scenes");
}
}
int main(int argc,char** argv) {
    GRuntime::IGRuntime* runtime=nullptr;Provider provider,waiting;
    try {
        Check(argc==2,"Runtime directory required");runtime=Export(argv[1]);Check(runtime,"Cannot load Runtime");
        CheckRigidbodyInterpolationDocument(*runtime);
        CheckPackedVegetation(*runtime);
        GRuntime::Internal::RegisterScriptClass<PrefabProbe>("prefab-probe","PrefabProbe","PrefabProbe.hpp",Source,
            {GRuntime::Internal::MakeField<PrefabProbe>("target","Target",&PrefabProbe::Target,static_cast<GRuntime::IGameObject*>(nullptr))});
        std::string error;Check(runtime->RegisterScriptType(GRuntime::Internal::ScriptModuleTypes().back(),error),error);
        auto document=Template();Check(PrefabDocument::Encode(document,provider.Data.Bytes,error),error);
        CheckPaths(provider);
        CheckInStep(*runtime,provider);
        Json::Value decoded;Check(PrefabDocument::Decode(provider.Data.Bytes,decoded,error)&&decoded==document,"Prepared Prefab round trip changed data");
        GRuntime::IScene* authored=nullptr;SceneDocument::ObjectIDs authoredIDs;
        SceneDocument::PreparedScene prepared;
        Check(SceneDocument::Prepare(std::move(decoded),prepared,error)&&
              SceneDocument::Instantiate(prepared,*runtime,authored,authoredIDs,error),error);
        auto* authoredRoot=authored->FindChild("Root");auto* wrapper=authoredRoot->GetComponent<GRuntime::IScriptComponent>();
        std::uint64_t objectFile=0,componentFile=0;
        Check(wrapper&&!wrapper->GetLiveScript()&&wrapper->GetScriptInstanceID()==7&&
              runtime->GetSceneObjectFileID(authoredRoot,objectFile)&&objectFile==10&&
              runtime->GetSceneComponentFileID(wrapper,componentFile)&&componentFile==100&&
              runtime->QuerySceneObjectByFileID(authored,objectFile)==authoredRoot&&
              runtime->QuerySceneComponentByFileID(authored,componentFile)==wrapper,
              "Prepared scene lacks object or script identities before BeginExecution");
        auto untouched=Source;
        Check(!runtime->GetPrefabOrigin(authoredRoot,untouched,objectFile,componentFile)&&
              untouched==Source&&objectFile==10&&componentFile==100,"Authored scene reported dynamic prefab provenance");
        auto originalScript=document["Objects"][0]["Components"][0],emptyScript=originalScript;
        emptyScript["Fields"]=Json::Value(Json::objectValue);
        Check(SceneDocument::RestoreComponent(emptyScript,*authoredRoot,*runtime,error)&&wrapper==authoredRoot->GetComponent<GRuntime::IScriptComponent>()&&
              wrapper->GetFields().size()==1&&!wrapper->GetFields().at("target").SceneObject.Assigned,"Script document restoration did not use current missing-field defaults");
        Check(SceneDocument::RestoreComponent(originalScript,*authoredRoot,*runtime,error)&&wrapper->GetFields().size()==1,"Script document patch cannot restore removed fields");
        auto invalidScript=originalScript;invalidScript["Fields"]["unknown"]=invalidScript["Fields"]["target"];
        Check(SceneDocument::RestoreComponent(invalidScript,*authoredRoot,*runtime,error)&&wrapper->GetFields().size()==1&&wrapper->GetFields().count("target"),"Script document restoration did not discard removed fields");
        auto strictFields=wrapper->GetFields();strictFields.emplace("unknown",strictFields.at("target"));
        Check(!wrapper->ReplaceFields(strictFields,error)&&wrapper->GetFields().size()==1,"Strict script field replacement accepted an undeclared field");
        Json::Value saved;Check(SceneDocument::Serialize(*authored,authoredIDs,saved,error),error);
        Check(saved["Objects"][0]["Components"][1]["ID"]==Json::Value(Json::UInt64(100)),"Loaded component stable ID was not preserved");
        GRuntime::IScene* reopened=nullptr;SceneDocument::ObjectIDs reopenedIDs;
        Check(SceneDocument::Instantiate(saved,*runtime,reopened,reopenedIDs,error),error);
        Json::Value savedAgain;Check(SceneDocument::Serialize(*reopened,reopenedIDs,savedAgain,error)&&savedAgain==saved,"Component IDs changed on object-document round trip");
        Check(runtime->DestroyScene(authored)&&runtime->DestroyScene(reopened),"Cannot release authoring fixture scenes");
        CheckWaitingPrefab(*runtime,waiting);
        auto* filteredScene=runtime->CreateScene("Server prefab");
        Check(runtime->SetScriptExecutionDomain(GRuntime::ScriptExecutionDomain::Server,error)&&
              runtime->BeginExecution(error),error);
        std::vector<GRuntime::PrefabObjectMapping> filteredMap;
        auto* filtered=runtime->InstantiatePrefabData(filteredScene,provider.Data,nullptr,filteredMap,error);
        Check(filtered,error);
        auto* excluded=filtered->GetComponent<GRuntime::IScriptComponent>();
        Check(excluded&&excluded->IsEnabled()&&!excluded->GetLiveScript()&&excluded->GetScriptError().empty()&&
              !filtered->GetComponent<PrefabProbe>()&&!Created&&!Initialized,"Filtered prefab ran native code");
        Check(runtime->EndExecution(error)&&runtime->DestroyScene(filteredScene)&&!Released&&
              runtime->SetScriptExecutionDomain(GRuntime::ScriptExecutionDomain::Standalone,error),error);
        auto* scene=runtime->CreateScene("Target scene");auto* outside=scene->CreateGameObject("Outside");Check(scene->BindObjectIdentity(outside,20,error),error);
        auto* mainCamera=outside->AddComponent<GRuntime::ICameraComponent>();Check(scene->SetMainCamera(mainCamera),"Cannot configure existing scene camera");
        runtime->SetResourceProvider(&provider);Check(runtime->BeginExecution(error),error);
        std::vector<GRuntime::PrefabObjectMapping> firstMap,secondMap;
        auto* first=runtime->InstantiatePrefabData(scene,provider.Data,nullptr,firstMap,error);Check(first,error);
        auto* second=runtime->InstantiatePrefab(scene,Source,nullptr,secondMap,error);Check(second,error);
        Check(firstMap.size()==2&&secondMap.size()==2&&firstMap[0].SourceID==10&&firstMap[0].ObjectID==first->GetInstanceID(),"Prefab mapping lost source identities");
        auto* firstProbe=first->GetComponent<PrefabProbe>();auto* secondProbe=second->GetComponent<PrefabProbe>();
        Check(firstProbe&&secondProbe&&firstProbe->Target!=secondProbe->Target&&Created==2&&Initialized==2,"Multiple Prefabs share an internal reference/lifecycle");
        std::uint64_t firstScriptFile=0,secondScriptFile=0;
        Check(runtime->GetSceneComponentFileID(firstProbe,firstScriptFile)&&
              runtime->GetSceneComponentFileID(secondProbe,secondScriptFile)&&firstScriptFile!=secondScriptFile&&
              runtime->QuerySceneComponentByFileID(scene,firstScriptFile)==first->GetComponent<GRuntime::IScriptComponent>()&&
              runtime->QuerySceneComponentByFileID(scene,secondScriptFile)==second->GetComponent<GRuntime::IScriptComponent>(),
              "Dynamic prefab script identities did not resolve to their own authored wrappers");
        std::uint64_t firstFile=0,secondFile=0;Check(runtime->GetSceneObjectFileID(firstProbe->Target,firstFile)&&runtime->GetSceneObjectFileID(secondProbe->Target,secondFile)&&firstFile!=secondFile&&firstFile!=20&&secondFile!=20,"Prefab retained template FileIDs/collided with existing scene identities");
        const auto count=scene->GetChildCount();std::vector<GRuntime::PrefabObjectMapping> unchanged{{999,888}};
        FailInitialization=true;Check(!runtime->InstantiatePrefabData(scene,provider.Data,nullptr,unchanged,error),"Failing initialization succeeded");
        Check(scene->GetChildCount()==count&&scene->GetMainCamera()==mainCamera&&unchanged.size()==1&&unchanged[0].SourceID==999,"Failed Prefab leaked nodes, changed main camera or mutated mapping output");
        FailInitialization=false;
        auto broken=provider.Data;broken.Bytes.pop_back();Check(!runtime->InstantiatePrefabData(scene,broken,nullptr,unchanged,error)&&scene->GetChildCount()==count,"Truncated Prefab mutated scene");
        broken=provider.Data;broken.Bytes.push_back(0);Check(!runtime->InstantiatePrefabData(scene,broken,nullptr,unchanged,error),"Prefab accepted trailing bytes");
        auto duplicate=document;duplicate["Objects"][1]["Components"][0]["ID"]=Json::UInt64(10);
        Check(!PrefabDocument::Encode(duplicate,broken.Bytes,error),"Component and object IDs collided in one document");
        auto* otherScene=runtime->CreateScene("Other scene");
        Check(!runtime->InstantiatePrefabData(scene,provider.Data,otherScene,unchanged,error)&&scene->GetChildCount()==count,"Prefab accepted a parent from another scene");
        Check(runtime->DestroyScene(otherScene),"Cannot release parent validation fixture");
        document["Objects"][0]["Components"][0]["Fields"]["target"]["Value"]["ObjectFileID"]=Json::UInt64(999);
        Check(!PrefabDocument::Encode(document,broken.Bytes,error),"Prefab accepted external scene object reference");
        Check(scene->DestroyGameObject(first),"Cannot destroy first Prefab");
        Check(secondProbe->Target==second->FindChild("Target"),"Destroying one Prefab invalidated another instance");
        Check(runtime->EndExecution(error),error);runtime->SetResourceProvider(nullptr);delete runtime;runtime=nullptr;
        Check(Released==3,"Prefab script lifecycle did not release every created instance exactly once");
        std::cout<<"Prefab assembly, reference isolation, lifecycle and rollback checks passed\n";return 0;
    }catch(const std::exception& exception){std::cerr<<exception.what()<<'\n';delete runtime;return 1;}
}
