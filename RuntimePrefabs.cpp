#include "GRuntime.h"
#include "GameObject.h"
#include "Api/RuntimeResourceApi.h"
#include "PrefabDocument.h"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace GRuntime {
bool Runtime::GetPrefabOrigin(const IGameObject* object,ResourceReference& resource,
    std::uint64_t& rootRuntimeId,std::uint64_t& sourceId) const {
    if(!IsOwnerThread())return false;
    const auto* node=Find(const_cast<IGameObject*>(object));
    if(!IsInScene(node)||!node->Origin)return false;
    resource=node->Origin->Resource;
    rootRuntimeId=node->Origin->RootID;
    sourceId=node->Origin->SourceID;
    return true;
}
IGameObject* Runtime::InstantiatePrefabData(IScene* scene,const PrefabData& data,IGameObject* parent,
    std::vector<PrefabObjectMapping>& mappings,std::string& error) {
    return AssemblePrefab(scene,data,{},parent,mappings,error);
}
IGameObject* Runtime::AssemblePrefab(IScene* scene,const PrefabData& data,const ResourceReference& resource,
    IGameObject* parent,std::vector<PrefabObjectMapping>& mappings,std::string& error) {
    error.clear();
    if(IsExecuting()||!scene||QueryGameObject(scene->GetInstanceID())!=scene) {
        error="Prefab requires a live scene outside Runtime callbacks";return nullptr;
    }
    if(!parent)parent=scene;
    if(QueryGameObject(parent->GetInstanceID())!=parent||parent->GetScene()!=scene) {
        error="Prefab parent must belong to the target scene";return nullptr;
    }
    std::vector<PrefabObjectMapping> created;
    bool open=false;
    try {
        Json::Value document;
        if(!PrefabDocument::Decode(data.Bytes,document,error))return nullptr;
        // Hold the outer assembly barrier until every node has its source
        // identity. OnCreate may read these identities or reparent a child.
        if(!BeginConstruction(error))return nullptr;
        open=true;
        IGameObject* output=nullptr;
        // Scene traversal cannot see detached objects. Both indexes reserve
        // FileIDs for the lifetime of their owners, including held subtrees.
        const auto lastFileID=[sceneID=scene->GetInstanceID()](const auto& index)->std::uint64_t {
            auto it=index.upper_bound({sceneID,std::numeric_limits<std::uint64_t>::max()});
            if(it==index.begin())return 0;
            --it;
            return it->first.first==sceneID?it->first.second:0;
        };
        const auto reserved=std::max(lastFileID(_SceneObjectIDs),lastFileID(_SceneComponentIDs));
        if(SceneDocument::InstantiatePrefab(document,*this,*scene,*parent,output,created,error,reserved)) {
            const auto rootID=output->GetInstanceID();
            for(const auto& mapping:created) {
                auto* node=Find(mapping.ObjectID);
                if(!IsInScene(node))throw std::runtime_error("Prefab node missing before initialization");
                node->Origin=std::make_unique<GameObjectState::PrefabOrigin>(resource,rootID,mapping.SourceID);
            }
            open=false;
            if(EndConstruction(error)) {
                for(const auto& mapping:created)
                    if(!IsInScene(Find(mapping.ObjectID)))throw std::runtime_error("Prefab node removed during initialization");
                mappings.swap(created);
                return output;
            }
        }
    }catch(const std::exception& exception){error=exception.what();}
    catch(...){error="Prefab assembly failed";}
    // The document layer rolls back decoding/assembly failures. If the outer
    // commit failed, recover by ID even if a callback moved or destroyed nodes.
    for(const auto& mapping:created) {
        if(auto* node=Find(mapping.ObjectID);IsUsable(node)) {
            RuntimeOperation operation(*this);
            if(!RequestDestroy(node,false))error+="; prefab rollback rejected";
        }
    }
    if(open) {
        std::string cleanup;
        if(!EndConstruction(cleanup))error+="; prefab rollback failed: "+cleanup;
    }
    return nullptr;
}
IGameObject* Runtime::InstantiatePrefab(IScene* scene,const ResourceReference& reference,IGameObject* parent,
    std::vector<PrefabObjectMapping>& mappings,std::string& error) {
    if(IsExecuting()){error="Cannot load a Prefab inside a Runtime callback";return nullptr;}
    auto* provider=GetResourceProvider();
    if(!provider){error="Prefab requires a Runtime resource provider";return nullptr;}
    PrefabData data;
    try {
        if(!provider->LoadPrefab(reference,data,error)) {
            if(error.empty())error="Runtime resource provider could not load the Prefab";
            return nullptr;
        }
        return AssemblePrefab(scene,data,reference,parent,mappings,error);
    }catch(const std::exception& exception){error=exception.what();}
    catch(...){error="Prefab resource provider failed";}
    return nullptr;
}
}
