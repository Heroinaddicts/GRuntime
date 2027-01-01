#include "GRuntime.h"
#include "Scene.h"
#include "SceneDocument.h"
#include "SceneAnimationDocument.h"
#include "ScenePhysicsDocument.h"
#include "ScriptReferenceDocument.h"
#include "ScriptValueDocument.h"
#include "Api/RuntimeResourceApi.h"
#include "ValueBinary.h"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace GRuntime {
namespace {
using ID=std::uint64_t;

Json::Value ReadComponent(const SceneComponentState& value) {
    Json::Value data;
    if(!ObjectDocumentBinary::Decode(value.Data,data)||!data.isObject()||data.isMember("ID")||
       !data["Type"].isString()||data["Type"].asString()!=value.Type)
        throw std::runtime_error("Invalid component payload or Type mismatch: "+value.Type);
    return data;
}

// Use the current document validator even for values containing no references.
// No caller-controlled Type can select a different decoder from the payload.
Json::Value ValidatedComponents(std::span<const SceneComponentState> values,const std::string& name) {
    Json::Value node(Json::objectValue);
    node["Name"]=name;node["ID"]=Json::UInt64(1);
    auto& components=node["Components"]=Json::Value(Json::arrayValue);
    for(const auto& value:values)components.append(ReadComponent(value));
    std::string error;
    if(!SceneDocument::ValidateProperties(node,false,error))throw std::runtime_error(error);
    return std::move(components);
}

void VisitAnimationTargets(Json::Value& data,const auto& visit) {
    if(data["Type"]=="GRuntime.Animator") {
        for(auto& binding:data["Bindings"])visit(binding["ObjectFileID"]);
        if(data.isMember("MorphBindings"))
            for(auto& binding:data["MorphBindings"])visit(binding["ObjectFileID"]);
    } else if(data["Type"]=="GRuntime.MeshRenderer") {
        if(data.isMember("SurfaceBinding"))visit(data["SurfaceBinding"]["SourceObjectFileID"]);
        if(data.isMember("MorphDrivers"))visit(data["MorphDrivers"]["AnimatorObjectFileID"]);
    } else if(data["Type"]=="GRuntime.SkinnedMeshRenderer")visit(data["AnimatorObjectFileID"]);
}

void VisitComponentResources(const SceneComponentState& state,const auto& visit) {
    const auto components=ValidatedComponents({&state,1},"Component");
    const auto& data=components[0];
    const auto walk=[&](auto&& self,const Json::Value& value)->void {
        if(!value.isArray()&&!value.isObject())return;
        if(value.isObject()&&value.size()==2&&value["Guid"].isString()&&value["LocalID"].isUInt64()) {
            ResourceReference reference{value["Guid"].asString(),value["LocalID"].asUInt64()};
            // Match the document reader's canonical hexadecimal GUID spelling.
            for(char& c:reference.Guid)if(c>='A'&&c<='F')c=static_cast<char>(c-'A'+'a');
            visit(std::move(reference));
            return;
        }
        for(const auto& child:value)self(self,child);
    };
    // Only the script declaration's Source is code. Other component types
    // can have an asset named Source, and a script can have a field named Source.
    walk(walk,state.Type=="GRuntime.ScriptComponent"?data["Fields"]:data);
}

void CaptureComponent(IComponent& component,SceneComponentState& output) {
    // Animation bindings are runtime IDs, including dynamically created bones
    // with no FileID. Only populate the identity entries this record uses.
    SceneDocument::ObjectIDs ids;
    if(auto* animator=dynamic_cast<IAnimatorComponent*>(&component)) {
        for(const auto& binding:animator->GetNodeBindings())
            ids.RuntimeToFile.emplace(binding.ObjectID,binding.ObjectID);
        for(const auto& binding:animator->GetMorphBindings())
            if(binding.ObjectID)ids.RuntimeToFile.emplace(binding.ObjectID,binding.ObjectID);
    } else if(auto* mesh=dynamic_cast<IMeshRendererComponent*>(&component)) {
        if(const auto* link=mesh->GetSurfaceBinding())
            ids.RuntimeToFile.emplace(link->SourceObjectID,link->SourceObjectID);
        if(const auto* drivers=mesh->GetMorphDrivers();drivers && drivers->AnimatorObjectID)
            ids.RuntimeToFile.emplace(drivers->AnimatorObjectID,drivers->AnimatorObjectID);
    } else if(auto* skin=dynamic_cast<ISkinnedMeshRendererComponent*>(&component)) {
        const auto id=skin->GetAnimatorObjectID();ids.RuntimeToFile.emplace(id,id);
    }
    output.Type=component.GetTypeName();
    const auto data=SceneDocument::SerializeComponent(component,ids);
    if(data["Type"]!=output.Type||!ObjectDocumentBinary::Encode(data,output.Data))
        throw std::runtime_error("Cannot encode scene component "+output.Type);
}
}

bool Runtime::ReadSceneNodes(IScene* scene,std::span<const ID> objectIDs,
    std::vector<SceneNodeState>& output,std::string& error) const {
    error.clear();
    if(!IsOwnerThread()||!IsInScene(Find(scene))) {error="Read nodes in a live scene on its owner thread";return false;}
    try {
        std::vector<SceneNodeState> values;
        values.reserve(objectIDs.size());
        for(const auto id:objectIDs) {
            auto* node=Find(id);
            if(!IsInScene(node)||node->SceneOwner!=scene)
                throw std::runtime_error("Scene node is unavailable: "+std::to_string(id));
            auto& value=values.emplace_back();
            value.ObjectID=id;value.Name=node->Name;value.Active=node->Active;
            value.Layer=node->Layer;value.TagID=node->TagID;value.Static=node->Static;
            GetSceneObjectFileID(node->Object,value.FileID);
            if(auto* parent=node->Parent) {
                value.ParentID=parent->ID;
                const auto& children=parent->Children;
                auto index=node->SiblingHint;
                if(index>=children.size()||children[index]!=node) {
                    // Repair once after an erase/rotation, including for
                    // consumers requesting the siblings one call at a time.
                    if(children.empty()||children.size()-1>std::numeric_limits<std::uint32_t>::max())
                        throw std::runtime_error("Invalid sibling count");
                    for(std::size_t i=0;i<children.size();++i)children[i]->SiblingHint=static_cast<std::uint32_t>(i);
                    index=node->SiblingHint;
                    if(index>=children.size()||children[index]!=node)throw std::runtime_error("Scene child missing from its parent");
                }
                value.SiblingIndex=index;
            }
            value.Components.reserve(node->Components.size());
            for(const auto& entry:node->Components) {
                if(entry.PendingRemove)throw std::runtime_error("Component removal pending on node "+std::to_string(id));
                auto& component=value.Components.emplace_back();
                if(auto it=_ComponentFileIDs.find(entry.Pointer);it!=_ComponentFileIDs.end())
                    component.FileID=it->second.FileID;
                CaptureComponent(*entry.Pointer,component);
            }
        }
        output.swap(values);return true;
    }catch(const std::exception& e){error=e.what();}
    catch(...){error="Cannot read scene nodes";}
    return false;
}

bool Runtime::CollectSceneComponentResources(const SceneComponentState& state,
    std::vector<ResourceReference>& output,std::string& error) const {
    error.clear();
    if(!IsOwnerThread()){error="Resource collection requires the owner thread";return false;}
    try {
        std::vector<ResourceReference> references;
        VisitComponentResources(state,[&](ResourceReference ref){references.push_back(std::move(ref));});
        std::sort(references.begin(),references.end(),[](const auto& a,const auto& b) {
            return a.Guid==b.Guid?a.LocalID<b.LocalID:a.Guid<b.Guid;
        });
        references.erase(std::unique(references.begin(),references.end()),references.end());
        output.swap(references);
        return true;
    }catch(const std::exception& e){error=e.what();}
    catch(...){error="Cannot collect scene component resources";}
    return false;
}

bool Runtime::ValidateSceneComponentResources(const SceneComponentState& state,std::string& error) const {
    error.clear();
    if(!IsOwnerThread()){error="Resource validation requires the owner thread";return false;}
    try {
        auto* provider=GetResourceProvider();
        VisitComponentResources(state,[&](const ResourceReference& reference){
            if(!provider||provider->IsMissing(reference))
                throw std::runtime_error(state.Type+" missing resource "+reference.Guid+" / "+std::to_string(reference.LocalID));
        });
        return true;
    }catch(const std::exception& e){error=e.what();}
    catch(...){error="Cannot validate scene component resources";}
    return false;
}

bool Runtime::GetSceneComponentScriptType(const SceneComponentState& state,std::string& typeID,std::string& error) const {
    error.clear();
    if(!IsOwnerThread()||state.Type!="GRuntime.ScriptComponent"){error="Expected a script on the owner thread";return false;}
    try {
        const auto data=ValidatedComponents({&state,1},"Script");
        typeID=data[0]["ScriptTypeID"].asString();
        return true;
    }catch(const std::exception& e){error=e.what();}
    catch(...){error="Cannot read script declaration";}
    return false;
}

bool Runtime::RemapSceneComponentReferences(SceneComponentState& state,const SceneReferenceMapper& mapper,
    std::string& error) const {
    error.clear();
    if(!IsOwnerThread()||!mapper){error="A synchronous owner-thread reference mapper is required";return false;}
    try {
        auto components=ValidatedComponents({&state,1},"Component");
        auto& data=components[0];
        bool mapperCalled=false;
        VisitAnimationTargets(data,[&](Json::Value& field){
            const auto id=field.asUInt64();if(!id)return;
            mapperCalled=true;
            const auto mapped=mapper(SceneReferenceKind::ObjectID,id);
            if(!mapped)throw std::runtime_error("Missing required component target "+std::to_string(id));
            field=Json::UInt64(mapped);
        });
        ScriptReferenceDocument::Fields(data,[&](Json::Value& field,bool component){
            const auto key=component?"ComponentFileID":"ObjectFileID";
            auto& slot=field["Value"];
            // Assigned scene root is the reserved FileID 0, distinct from null.
            if(!component&&!slot[key].asUInt64())return;
            mapperCalled=true;
            const auto mapped=mapper(component?SceneReferenceKind::ComponentFileID:SceneReferenceKind::ObjectFileID,
                                     slot[key].asUInt64());
            if(mapped)slot[key]=Json::UInt64(mapped);
            else slot=Json::Value();
        });
        SceneComponentState next{state.Type,state.FileID};
        if(!ObjectDocumentBinary::Encode(data,next.Data))throw std::runtime_error("Cannot encode remapped component");
        // Decode accepts unsorted object members. Only identical encoded bytes
        // carry the first validation through without changing order or number tags.
        if(!mapperCalled&&next.Data==state.Data)return true;
        // Remapping may have collapsed two unique targets into one.
        ValidatedComponents({&next,1},"Component");
        state.Data.swap(next.Data);
        return true;
    }catch(const std::exception& e){error=e.what();}
    catch(...){error="Scene component reference mapping failed";}
    return false;
}

bool Runtime::WriteSceneNodes(IScene* scene,std::span<const SceneNodeState> nodes,
    const std::map<ID,ID>& objectIDs,std::size_t& completed,std::string& error) {
    completed=0;error.clear();
    if(!IsOwnerThread()||IsExecuting()||!IsConstructing()||!IsInScene(Find(scene))) {
        error="Write nodes in an idle owner-thread construction scope on a live scene";return false;
    }
    const auto resolve=[&](ID source)->IGameObject* {
        const auto it=objectIDs.find(source);
        auto* node=it==objectIDs.end()?nullptr:Find(it->second);
        if(!source||!IsInScene(node)||node->SceneOwner!=scene)
            throw std::runtime_error("Missing target for object "+std::to_string(source));
        return node->Object;
    };
    std::size_t processing=0;
    try {
        // Renderer links can refer to a later node in the same batch. Resolve
        // them after all of the meshes and skeletons have been restored.
        struct DeferredRenderer {std::size_t Index;Json::Value Component;};
        std::vector<DeferredRenderer> rendererLinks;
        for(const auto& value:nodes) {
            auto* object=resolve(value.ObjectID);
            if((object==scene)!=(value.ParentID==0)||value.Layer>=32||!IsValidStaticFlags(value.Static))
                throw std::runtime_error("Invalid scene root, layer or static flags");
            auto components=ValidatedComponents(value.Components,value.Name);
            std::set<ID> targetIDs;
            for(auto& data:components)VisitAnimationTargets(data,[&](Json::Value& field) {
                const auto id=field.asUInt64();
                if(id){resolve(id);targetIDs.insert(id);}
            });
            if(object!=scene) {
                auto* parent=resolve(value.ParentID);
                if((object->Parent()!=parent&&!object->SetParent(parent,false))||
                   !object->SetSiblingIndex(value.SiblingIndex))throw std::runtime_error("Invalid parent or sibling order");
            }
            object->SetName(value.Name);
            if(!object->SetLayer(value.Layer)||!object->SetTagID(value.TagID)||!object->SetStaticFlags(value.Static))
                throw std::runtime_error("Invalid scene node metadata or unknown tag");
            object->SetActive(value.Active);
            std::vector<SceneObjectIdentity> identities;
            std::vector<SceneComponentBinding> bindings;
            if(value.FileID||object==scene)identities.push_back({object->GetInstanceID(),value.FileID});
            std::set<ID> used;
            for(Json::ArrayIndex index=0;index<components.size();++index) {
                const auto& record=value.Components[index];
                auto& data=components[index];
                const bool collider=ScenePhysicsDocument::IsCollider(record.Type);
                const auto find=[&]()->IComponent* {
                    for(std::size_t i=0;i<object->GetComponentCount();++i) {
                        auto* item=object->GetComponentAt(i);
                        if(record.Type!=item->GetTypeName()||used.contains(item->GetComponentInstanceID()))continue;
                        if(auto* script=dynamic_cast<IScriptComponent*>(item);
                           script&&script->GetScriptTypeID()!=data["ScriptTypeID"].asString())continue;
                        const auto identity=_ComponentFileIDs.find(item);
                        if(collider&&record.FileID&&identity!=_ComponentFileIDs.end()&&
                           identity->second.FileID!=record.FileID)continue;
                        return item;
                    }
                    return nullptr;
                };
                auto* item=find();
                auto* script=dynamic_cast<IScriptComponent*>(item);
                if(script) {
                    // InstanceID is local to this owner. Match a declaration
                    // by type and source, retaining its native lifetime.
                    const auto source=script->GetScriptSource();
                    if(source.Guid!=data["Source"]["Guid"].asString()||source.LocalID!=data["Source"]["LocalID"].asUInt64())
                        throw std::runtime_error("Script source mismatch: "+script->GetScriptTypeID());
                    data["InstanceID"]=Json::UInt64(script->GetScriptInstanceID());
                }
                if(script&&script->GetLiveScript()) {
                    const auto instance=script->GetComponentInstanceID();
                    const auto checkLive=[&] {
                        // Field hooks and OnRelease can remove the owner or
                        // replace a component, even at the same address.
                        object=resolve(value.ObjectID);
                        item=find();
                        if(!item||item->GetComponentInstanceID()!=instance)
                            throw std::runtime_error("Script disappeared while restoring fields");
                        script=static_cast<IScriptComponent*>(item);
                    };
                    for(const auto& key:data["Fields"].getMemberNames()) {
                        auto field=ScriptValueDocument::Parse(data["Fields"][key]);
                        const auto& fields=script->GetFields();
                        if(auto it=fields.find(key);it!=fields.end()&&it->second==field)continue;
                        if(!script->SetField(key,field,error))throw std::runtime_error(error);
                        checkLive();
                    }
                    script->SetEnabled(data["Enabled"].asBool());
                    checkLive();
                } else if(collider&&item)ScenePhysicsDocument::Apply(data,*item);
                else {
                    // Document restoration writes authored speed and loop via
                    // their public setters. Do not suppress a script's own calls.
                    struct RestoreScope {
                        const IGameObject*& Slot;
                        const IGameObject* Prior;
                        ~RestoreScope(){Slot=Prior;}
                    } scope{_RestoringAnimatorSettings,_RestoringAnimatorSettings};
                    if(record.Type=="GRuntime.Animator")_RestoringAnimatorSettings=object;
                    if(!SceneDocument::RestoreComponent(data,*object,*this,error))throw std::runtime_error(record.Type+" "+error);
                    item=find();
                }
                if(!item)throw std::runtime_error("Cannot resolve restored "+record.Type);
                used.insert(item->GetComponentInstanceID());
                if(record.FileID)bindings.push_back({object->GetInstanceID(),item->GetComponentInstanceID(),record.FileID});
            }
            std::map<ID,IGameObject*> targets;
            for(const auto id:targetIDs)targets.emplace(id,resolve(id));
            for(const auto& data:components)
                if(data["Type"]=="GRuntime.Animator")SceneAnimationDocument::BindAnimator(data,*object,targets);
            for(const auto& data:components)
                if(data["Type"]=="GRuntime.SkinnedMeshRenderer")SceneAnimationDocument::BindSkinnedRenderer(data,*object,targets);
            for(auto& data:components) if(data["Type"]=="GRuntime.MeshRenderer") {
                auto* renderer=object->GetComponent<IMeshRendererComponent>();
                if(!renderer)throw std::runtime_error("Missing restored renderer");
                if(data.isMember("SurfaceBinding") || data.isMember("MorphDrivers") ||
                   renderer->GetSurfaceBinding() || renderer->GetMorphDrivers())
                    rendererLinks.push_back({processing,std::move(data)});
            }
            if((!identities.empty()||!bindings.empty())&&!BindAuthoringIdentities(scene,identities,bindings,error))
                throw std::runtime_error(error);
            ++processing;
            if(rendererLinks.empty())completed=processing;
        }
        for(auto& [index,data]:rendererLinks) {
            processing=completed=index;
            std::map<ID,IGameObject*> targets;
            VisitAnimationTargets(data,[&](const Json::Value& field) {
                if (const auto source=field.asUInt64()) targets.emplace(source,resolve(source));
            });
            SceneAnimationDocument::BindRenderer(data,*resolve(nodes[index].ObjectID),targets);
        }
        completed=nodes.size();
        return true;
    }catch(const std::exception& e){error="Scene node "+std::to_string(processing)+": "+e.what();}
    catch(...){error="Cannot write scene node "+std::to_string(processing);}
    return false;
}
}
