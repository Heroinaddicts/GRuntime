#include "GRuntimeExport.h"
#include "AnimatorOperationProbe.h"
#include "RuntimePropertyObserver.h"
#include "RuntimeResourceApi.h"
#include "RuntimeSceneStateApi.h"
#include "Internal/RuntimeScriptBindings.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace GRuntime;
using ID=std::uint64_t;
const ResourceReference mesh{"11223344556677889900aabbccddeeff",431};
const ResourceReference firstAsset{mesh.Guid,432}, secondAsset{mesh.Guid,433};
constexpr std::string_view sentinel="LocalMeshContent_7c3518";
void Check(bool ok,const std::string& why) {if(!ok)throw std::runtime_error(why);}
struct Provider final : IRuntimeResourceProvider {
    unsigned Loads=0,Checks=0;
    bool Missing=false;
    std::uint64_t GetRevision() const override{return 1;}
    bool IsMissing(const ResourceReference& ref) override {++Checks;return Missing&&ref==mesh;}
    bool LoadMesh(const ResourceReference&,MeshRenderData& data,std::string&) override {
        ++Loads;data.Bytes.assign(sentinel.begin(),sentinel.end());return true;
    }
    bool LoadMaterial(const ResourceReference&,MaterialRenderData&,std::string&) override{return false;}
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override{return false;}
};
struct Observer final : IRuntimeDetailedPropertyObserver, IRuntimeListener {
    ID Target=0;
    unsigned Properties=0,Structure=0;
    void OnSceneNodeEvent(const SceneNodeEvent& event) override {
        if(event.ObjectID==Target&&event.Type==SceneNodeEventType::Reparent)++Structure;
    }
    void OnRuntimeObjectPropertiesChanged(ID,ID id,RuntimePropertyChange changes) override {
        if(id==Target&&HasRuntimePropertyChange(changes,RuntimePropertyChange::Authored))++Properties;
    }
};
void CheckWideScene(IGRuntime& runtime,std::size_t count) {
    auto& api=dynamic_cast<IRuntimeSceneState&>(runtime);
    auto* scene=runtime.CreateScene("Wide");
    std::string error;
    Check(runtime.BeginConstruction(error),error);
    for(std::size_t i=0;i<count;++i)Check(scene->CreateGameObject("Leaf"),"Cannot create leaf");
    Check(scene->GetChild(count-1)->SetSiblingIndex(0),"Rotate last sibling");
    Check(scene->DestroyGameObject(scene->GetChild(1)),"Erase sibling");
    const auto start=std::chrono::steady_clock::now();
    std::vector<SceneNodeState> output;
    for(std::size_t i=0;i<count-1;++i) {
        auto* node=scene->GetChild(i);
        const auto id=node->GetInstanceID();
        Check(api.ReadSceneNodes(scene,{&id,1},output,error)&&output.size()==1&&
              output[0].SiblingIndex==i&&node->SetSiblingIndex(i),"Stale sibling index");
    }
    const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start);
    std::cout<<"Single node capture + same-index writes: "<<count-1<<" siblings in "<<elapsed.count()<<" ms\n";
    Check(runtime.DestroyScene(scene)&&runtime.EndConstruction(error),error);
}
void CheckUnboundLookups(IGRuntime& runtime) {
    auto* scene=runtime.CreateScene("Unbound");
    std::string error;
    Check(runtime.BeginConstruction(error),error);
    constexpr std::size_t count=100000;
    std::vector<IComponent*> transforms;transforms.reserve(count);
    auto* parent=scene->CreateGameObject("Group");
    for(std::size_t i=0;i<count;++i) {
        if(i&&i%64==0)parent=scene->CreateGameObject("Group");
        transforms.push_back(scene->CreateGameObject("Dynamic",parent)->GetTransform());
    }
    const auto start=std::chrono::steady_clock::now();
    ID value=777;
    for(auto* transform:transforms)if(runtime.GetSceneComponentFileID(transform,value)||value!=777)
        throw std::runtime_error("Unbound transform acquired an authored identity");
    const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start);
    std::cout<<"Unbound Transform FileID misses: "<<count<<" grouped by 64 in "<<elapsed.count()<<" ms\n";
    Check(runtime.DestroyScene(scene)&&runtime.EndConstruction(error),error);
}
ScriptValue NestedResources() {
    ScriptValue resource;resource.Kind=ScriptValueKind::Resource;
    ScriptValue sequence;sequence.Kind=ScriptValueKind::Sequence;
    sequence.Elements.push_back(resource); // Empty resource slot.
    resource.Resource=secondAsset;sequence.Elements.push_back(resource);
    resource.Resource=firstAsset;sequence.Elements.push_back(resource);
    ScriptValue key;key.Kind=ScriptValueKind::Integer;key.Integer=17;
    ScriptValue dictionary;dictionary.Kind=ScriptValueKind::Dictionary;
    dictionary.Entries.emplace_back(key,sequence);
    ScriptValue structure;structure.Kind=ScriptValueKind::Structure;
    structure.Fields={{"nested",dictionary},{"duplicate",resource}};
    return structure;
}

void CheckRemap(IRuntimeSceneState& api,const std::vector<SceneComponentState>& items,
                const SceneComponentState& skin) {
    std::string error;
    unsigned calls=0;
    const SceneReferenceMapper identity=[&](SceneReferenceKind,ID id){++calls;return id;};
    const auto unchanged=[&](const SceneComponentState& original,bool valid) {
        auto value=original;
        error="stale";
        const bool ok=api.RemapSceneComponentReferences(value,identity,error);
        Check(ok==valid&&error.empty()==valid&&!calls&&value.Type==original.Type&&
              value.FileID==original.FileID&&value.Data==original.Data,
              "Unexpected reference-free remap result for "+original.Type+": "+error);
    };
    // The script contains a root FileID of zero, a cleared slot and nested
    // resources. None of these, or the component's own FileID, require mapping.
    for(const auto index:{0,1,3,4})unchanged(items.at(index),true);
    auto invalid=items[1];
    Check(!api.RemapSceneComponentReferences(invalid,{},error)&&!error.empty()&&invalid.Data==items[1].Data,
          "A component without targets still requires a mapper");
    invalid.Data.pop_back();unchanged(invalid,false);
    invalid=items[1];invalid.Data.push_back(0);unchanged(invalid,false);
    invalid=items[1];invalid.Type=items[0].Type;unchanged(invalid,false);

    // Mutate only the named fields in these captured BinaryValueLE1 fixtures.
    const auto after=[](const SceneComponentState& value,std::string_view field) {
        const auto& data=value.Data;
        const auto start=std::search(data.begin(),data.end(),field.begin(),field.end());
        Check(start!=data.end(),"Missing field in captured "+value.Type);
        return static_cast<std::size_t>(start-data.begin())+field.size();
    };
    constexpr std::uint8_t signedTag=3,unsignedTag=4,realTag=5;
    const auto meshKey=after(items[1],"Mesh")-4;
    invalid=items[1];invalid.Data.at(meshKey)='X';unchanged(invalid,false);
    invalid=items[1];std::copy_n("Type",4,invalid.Data.begin()+meshKey);unchanged(invalid,false);
    const auto local=after(items[1],"LocalID");
    Check(local+9<items[1].Data.size()&&items[1].Data[local]==unsignedTag,"Unexpected mesh LocalID encoding");
    invalid=items[1];invalid.Data[local]=realTag;unchanged(invalid,false);
    invalid=items[1];std::fill_n(invalid.Data.begin()+local+1,8,0);unchanged(invalid,false);
    invalid=items[1];invalid.Data.at(after(invalid,mesh.Guid)-1)='g';unchanged(invalid,false);
    auto signedMesh=items[1];
    signedMesh.Data[local]=signedTag;
    unchanged(signedMesh,true);
    // The top-level object starts with a tag and a four-byte count. Move
    // Type before Mesh. Re-encoding must restore order and retain signed LocalID.
    auto unordered=signedMesh;
    std::rotate(unordered.Data.begin()+5,unordered.Data.begin()+local+9,unordered.Data.end());
    Check(api.RemapSceneComponentReferences(unordered,identity,error)&&error.empty()&&!calls&&
          unordered.Data==signedMesh.Data,"Remap lost canonical object order or numeric type");

    auto target=skin;
    const auto animator=after(target,"AnimatorObjectFileID");
    Check(target.Data.at(animator)==unsignedTag,"Unexpected skin target encoding");
    target.Data[animator]=signedTag;
    Check(api.RemapSceneComponentReferences(target,identity,error)&&calls==1&&target.Data==skin.Data,
          "Identity remap skipped the target write");
    auto bindings=items[2];
    calls=0;
    Check(!api.RemapSceneComponentReferences(bindings,[&](SceneReferenceKind,ID)->ID{++calls;return 99;},error)&&
          calls==2&&!error.empty()&&bindings.Data==items[2].Data,"Collapsed Animator targets were not rejected atomically");
    calls=0;
    Check(!api.RemapSceneComponentReferences(bindings,[&](SceneReferenceKind,ID)->ID{
        if(++calls==2)throw std::runtime_error("mapper failure");
        return 99;
    },error)&&calls==2&&error=="mapper failure"&&bindings.Data==items[2].Data,"Throwing mapper leaked a partial write");
}

void CheckReferences(IGRuntime& runtime,IRuntimeSceneState& api,const std::vector<SceneComponentState>& items) {
    std::string error;
    std::vector<ResourceReference> result{mesh};
    Check(!runtime.GetSceneCount()&&!runtime.IsScriptExecutionEnabled(),"Unexpected active scene");
    Check(api.CollectSceneComponentResources(items[0],result,error)&&result.empty(),"Transform retained stale output");
    Check(api.CollectSceneComponentResources(items[1],result,error)&&result==std::vector{mesh},error);
    const auto expected=std::vector{firstAsset,secondAsset};
    Check(api.CollectSceneComponentResources(items[3],result,error)&&result==expected,
          "Nested resources, deduplication or script Source exclusion failed: "+error);
    Check(api.CollectSceneComponentResources(items.at(4),result,error)&&result==expected,
          "Missing collider mesh or physics material: "+error);
    auto invalid=items[1];invalid.Type=items[0].Type;
    Check(!api.CollectSceneComponentResources(invalid,result,error)&&!error.empty()&&result==expected,
          "Type mismatch changed the resource output");
    invalid=items[3];invalid.Data.pop_back();
    Check(!api.CollectSceneComponentResources(invalid,result,error)&&!error.empty()&&result==expected,
          "Truncated component changed the resource output");
    bool accepted=true;
    std::thread worker([&]{accepted=api.CollectSceneComponentResources(items[1],result,error);});
    worker.join();
    Check(!accepted&&!error.empty()&&result==expected,"Resource enumeration escaped the owner thread");
    Check(!runtime.GetSceneCount()&&!runtime.IsScriptExecutionEnabled(),"Collection activated the world");
}

struct StartupProbe final : ScriptBehaviour,IScriptActivationGate {
    explicit StartupProbe(IGRuntime*) {++Constructed;}
    static inline unsigned Constructed=0,Created=0;
    int Initial=0;
    ResourceReference Asset;
    IGameObject* Peer=nullptr;
    mutable int Extra=0;
    bool IsScriptActivationReady(const IGRuntime*) const noexcept override {return Initial==41||Extra!=0;}
    void OnCreate(IGRuntime*) override {
        Check((Initial==41|| (Initial==42&&Extra==29)) && Asset==firstAsset &&
              Peer && Peer->GetName()=="Peer","First OnCreate saw incomplete fields");
        ++Created;
    }
};
void CheckDelayedStartup(IGRuntime& runtime) {
    std::string error;
    const std::string type="startup-probe";
    Internal::RegisterScriptClass<StartupProbe>(type.c_str(),"StartupProbe","StartupProbe.hpp",mesh,{
        Internal::MakeField<StartupProbe>("initial","Initial",&StartupProbe::Initial,0),
        Internal::MakeField<StartupProbe>("asset","Asset",&StartupProbe::Asset,ResourceReference{}),
        Internal::MakeField<StartupProbe>("peer","Peer",&StartupProbe::Peer,static_cast<IGameObject*>(nullptr))});
    Check(runtime.RegisterScriptType(Internal::ScriptModuleTypes().back(),error),error);
    auto& api=dynamic_cast<IRuntimeSceneState&>(runtime);
    auto* source=runtime.CreateScene("Source");
    auto* immediate=source->CreateGameObject("Immediate");
    auto* gated=source->CreateGameObject("Gated");
    auto* peer=source->CreateGameObject("Peer");
    const ID ids[]{immediate->GetInstanceID(),gated->GetInstanceID(),peer->GetInstanceID()};
    const auto root=source->GetInstanceID();
    Check(source->BindAuthoringIdentities({{ids[2],81}},{},error),error);
    ScriptValue target;target.Kind=ScriptValueKind::SceneObject;target.SceneObject={true,81};
    ScriptValue asset;asset.Kind=ScriptValueKind::Resource;asset.Resource=firstAsset;
    for(auto* node:{immediate,gated}) {
        auto* script=runtime.AddScriptComponent(node,type,mesh,7,error);
        ScriptValue number;number.Kind=ScriptValueKind::Integer;number.Integer=node==immediate?41:42;
        Check(script&&script->ReplaceFields({{"initial",number},{"asset",asset},{"peer",target}},error),error);
    }
    std::vector<SceneNodeState> values;
    Check(api.ReadSceneNodes(source,ids,values,error)&&runtime.DestroyScene(source),error);
    auto* scene=runtime.CreateScene("Delayed");
    std::map<ID,ID> map{{root,scene->GetInstanceID()}};
    Check(runtime.BeginConstruction(error),error);
    for(auto id:ids)map[id]=scene->CreateGameObject("Shell")->GetInstanceID();
    for(const auto& node:values) {
        std::size_t completed=0;
        Check(api.WriteSceneNodes(scene,{&node,1},map,completed,error)&&completed==1,error);
    }
    Check(runtime.EndConstruction(error),error);
    auto* restored=scene->FindChild("Gated");
    Check(restored,"Missing gated script owner");
    auto* wrapper=restored->GetComponent<IScriptComponent>();
    Check(wrapper&&!wrapper->GetLiveScript()&&!StartupProbe::Constructed&&!StartupProbe::Created,
          "Native code ran during assembly");
    Check(runtime.BeginExecution(error),error);
    const auto* instance=dynamic_cast<const StartupProbe*>(wrapper->GetLiveScript());
    auto* activation=dynamic_cast<IScriptActivation*>(wrapper);
    Check(StartupProbe::Constructed==2&&StartupProbe::Created==1&&instance&&instance->Initial==42&&
          instance->Peer==scene->FindChild("Peer")&&activation&&activation->IsScriptActivationPending(),
          "Pending activation lost its authored state");
    Check(runtime.BeginConstruction(error),error);
    instance->Extra=29;
    Check(activation->ResumeScriptActivation(error)&&runtime.EndConstruction(error),error);
    Check(StartupProbe::Created==2&&!activation->IsScriptActivationPending(),"Activation did not run once");
    Check(runtime.EndExecution(error)&&runtime.DestroyScene(scene),error);
}
void Run(IGRuntime& runtime,Provider& provider) {
    auto& api=dynamic_cast<IRuntimeSceneState&>(runtime);
    std::string error;
    auto* source=runtime.CreateScene("Source");
    auto* root=source->CreateGameObject("Root");
    auto* bone=source->CreateGameObject("Bone",root);
    auto* model=root->AddComponent<IMeshComponent>();model->SetMesh(mesh);
    auto* animator=root->AddComponent<IAnimatorComponent>();
    Check(animator->SetNodeBindings({{"Joint",bone->GetInstanceID()},{"Owner",root->GetInstanceID()}}),
          "Cannot create Animator bindings");
    auto* skin=bone->AddComponent<ISkinnedMeshRendererComponent>();
    Check(skin->SetAnimatorObjectID(root->GetInstanceID()),"Cannot bind skin");
    auto* script=runtime.AddScriptComponent(root,"probe",mesh,7,error);
    ScriptValue reference;reference.Kind=ScriptValueKind::SceneObject;reference.SceneObject={true,0};
    ScriptValue optional=reference;optional.SceneObject.ObjectFileID=202;
    Check(script&&script->ReplaceFields({{"root",reference},{"other",optional},{"Source",NestedResources()}},error),error);
    auto* collider=root->AddComponent<IMeshColliderComponent>();
    ColliderSettings settings;settings.Material=secondAsset;
    Check(collider&&collider->SetShape({firstAsset,false})&&collider->SetColliderSettings(settings),
          "Cannot configure collider resources");
    root->GetTransform()->SetLocalPosition({1.25,2,3});
    const ID rootID=root->GetInstanceID(),boneID=bone->GetInstanceID();
    const ID ids[]{source->GetInstanceID(),rootID,boneID};
    Check(source->BindAuthoringIdentities({{ids[0],0},{rootID,201},{boneID,202}},
          {{rootID,root->GetTransform()->GetComponentInstanceID(),301}},error),error);

    Observer observer;observer.Target=boneID;
    Check(runtime.RegisterListener(&observer)&&runtime.RegisterObjectPropertyObserver(boneID,&observer),"Registration failed");
    Check(bone->SetParent(source,false)&&bone->SetParent(root,false),"Hierarchy mutation failed");
    bone->SetName("Joint");runtime.ProcessPendingEvents();
    Check(observer.Structure==2&&observer.Properties==1,"Structure and coalesced properties were not observable");
    runtime.UnregisterListener(&observer);runtime.UnregisterObjectPropertyObserver(boneID,&observer);
    bone->SetName("Joint2");runtime.ProcessPendingEvents();Check(observer.Properties==1,"Late notification");

    std::vector<SceneNodeState> nodes;
    Check(api.ReadSceneNodes(source,ids,nodes,error)&&nodes.size()==3,error);
    const ID invalid[]{rootID,0};
    Check(!api.ReadSceneNodes(source,invalid,nodes,error)&&nodes.size()==3&&nodes.front().ObjectID==ids[0],
          "Partial read escaped after invalid ID");
    Check(nodes[1].Components.size()==root->GetComponentCount(),"Lost components");
    for(std::size_t i=0;i<nodes[1].Components.size();++i) {
        const auto& item=nodes[1].Components[i];
        Check(item.Type==root->GetComponentAt(i)->GetTypeName(),"Component order changed");
        Check(std::search(item.Data.begin(),item.Data.end(),sentinel.begin(),sentinel.end())==item.Data.end(),
              "Component contained local asset data");
    }
    auto& components=nodes[1].Components;
    Check(!provider.Loads&&!provider.Checks,"Capture queried assets");
    provider.Missing=true;
    Check(!api.ValidateSceneComponentResources(components[1],error)&&error.find(mesh.Guid)!=std::string::npos&&
          error.find("431")!=std::string::npos,"Missing resource was not identified");
    provider.Missing=false;
    Check(api.ValidateSceneComponentResources(components[1],error)&&provider.Checks==2&&!provider.Loads,error);
    const auto clear=[](SceneReferenceKind,ID)->ID{return 0;};
    auto invalidType=components[1];invalidType.Type="GRuntime.ScriptComponent";
    std::string type="unchanged";
    Check(!api.RemapSceneComponentReferences(invalidType,clear,error)&&invalidType.Data==components[1].Data&&
          !api.GetSceneComponentScriptType(invalidType,type,error)&&type=="unchanged","Accepted mismatched type");
    auto invalidTarget=components[2];
    Check(!api.RemapSceneComponentReferences(invalidTarget,clear,error)&&invalidTarget.Data==components[2].Data,
          "Missing required bone was silently cleared");
    Check(api.GetSceneComponentScriptType(components[3],type,error)&&type=="probe"&&
          api.RemapSceneComponentReferences(components[3],clear,error),error);
    CheckRemap(api,components,nodes[2].Components.at(1));
    Check(runtime.DestroyScene(source),"Cannot release source");
    CheckReferences(runtime,api,components);
    Check(provider.Checks==2&&!provider.Loads,"Collection consulted the provider");
    runtime.SetResourceProvider(nullptr);
    CheckReferences(runtime,api,components);
    runtime.SetResourceProvider(&provider);
    auto* scene=runtime.CreateScene("Candidate");
    auto* owner=scene->CreateGameObject("Shell");
    auto* child=scene->CreateGameObject("Child");
    auto* reused=runtime.AddScriptComponent(owner,"probe",mesh,91,error);
    Check(reused,error);
    std::map<ID,ID> map{{ids[0],scene->GetInstanceID()},{rootID,owner->GetInstanceID()},{boneID,child->GetInstanceID()}};
    std::size_t completed=7;
    Check(!api.WriteSceneNodes(scene,nodes,map,completed,error)&&!completed,"Write escaped construction");
    Test::AnimatorOperationProbe playback;
    Check(runtime.RegisterAnimatorOperationObserver(&playback),"Cannot observe scene restoration");
    Check(runtime.BeginConstruction(error),error);
    const auto values=std::span<const SceneNodeState>(nodes);
    Check(api.WriteSceneNodes(scene,values.first(2),map,completed,error)&&completed==2,error);
    Check(api.WriteSceneNodes(scene,values.last(1),map,completed,error)&&completed==1,error);
    Check(api.WriteSceneNodes(scene,values.subspan(1,1),map,completed,error)&&completed==1,error);
    Check(playback.Calls.empty()&&owner->GetComponent<IAnimatorComponent>()->SetSpeed(1)&&
          playback.Calls.size()==1&&playback.Calls.front().Kind==AnimatorOperationKind::SetSpeed,
          "Scene restoration emitted operations or muted explicit calls inside construction");
    runtime.UnregisterAnimatorOperationObserver(&playback);
    Check(runtime.EndConstruction(error),error);
    Check(owner->GetName()=="Root"&&child->Parent()==owner&&owner->GetTransform()->GetLocalPosition().X==1.25&&
          runtime.QuerySceneComponentByFileID(scene,301)==owner->GetTransform()&&
          owner->GetComponent<IMeshComponent>()->GetMesh()==mesh&&
          owner->GetComponent<IAnimatorComponent>()->GetNodeBindings()[0].ObjectID==child->GetInstanceID()&&
          child->GetComponent<ISkinnedMeshRendererComponent>()->GetAnimatorObjectID()==owner->GetInstanceID(),
          "Empty world rebuild lost hierarchy, Transform FileID, resource or binding");
    Check(owner->GetComponent<IScriptComponent>()==reused&&reused->GetScriptInstanceID()==91&&
          reused->GetFields().at("root").SceneObject==reference.SceneObject&&
          !reused->GetFields().at("other").SceneObject.Assigned,"Script slot or nullable reference lost");
    owner->GetTransform()->SetLocalPosition({7,0,0});
    nodes[1].Components.erase(nodes[1].Components.begin());
    nodes[2].Components[0].Data.pop_back();
    Check(runtime.BeginConstruction(error)&&!api.WriteSceneNodes(scene,values.subspan(1),map,completed,error)&&
          completed==1&&!error.empty()&&owner->GetTransform()->GetLocalPosition().X==7,"Bad prefix count or TRS overwrite");
    Check(runtime.DestroyScene(scene)&&runtime.EndConstruction(error)&&runtime.GetSceneCount()==0&&
          provider.Loads==0&&provider.Checks==2,"Partial candidate or unexpected resource access");
}
}
int main(int argc,char** argv) {
    try {
        Check(argc==2,"Runtime directory required");
        Provider provider;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));Check(bool(runtime),"Cannot load Runtime");
        runtime->SetResourceProvider(&provider);
        Run(*runtime,provider);
        CheckWideScene(*runtime,2048);
        CheckWideScene(*runtime,16384);
        CheckUnboundLookups(*runtime);
        CheckDelayedStartup(*runtime);
        std::cout<<"PASS scene state, identity mapping, event subscriptions and reference-only resources\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
