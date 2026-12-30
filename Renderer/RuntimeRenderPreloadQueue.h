#pragma once
#include "../Api/RuntimeBuiltinResources.h"
#include "../Api/RuntimeRenderPreload.h"
#include <map>
#include <memory>
#include <tuple>

namespace GRuntime {
// Provider and device identity are implicit in the owning RenderResourceCache.
// Build the entire addition before mutating an existing queue. No provider
// calls, borrowed strings or GPU objects are needed during a script callback.
struct RenderPreloadQueue {
    using Kind=RenderPreloadKind;
    struct Key {
        Kind Type;
        ResourceReference Resource;
        bool operator<(const Key& other) const noexcept {
            return std::tie(Type,Resource.Guid,Resource.LocalID)<
                std::tie(other.Type,other.Resource.Guid,other.Resource.LocalID);
        }
    };
    std::map<Key,bool> Items; // Mesh and VegetationMesh share the same original.

    static bool Enqueue(std::unique_ptr<RenderPreloadQueue>& pending,
        std::span<const RenderPreloadItem> items,std::string& error) {
        if(items.empty()){error="Render preload requires at least one resource";return false;}
        auto batch=std::make_unique<RenderPreloadQueue>();
        for(const auto& [kind,resource]:items) {
            const auto type=kind==Kind::VegetationMesh?Kind::Mesh:kind;
            if(type!=Kind::Mesh&&type!=Kind::Material&&type!=Kind::Texture) {
                error="Unknown render preload kind";return false;
            }
            if(resource.Guid.empty()||!resource.LocalID||
                (IsBuiltinResource(resource)&&(type!=Kind::Mesh||!GetBuiltinMeshName(resource)))) {
                error="Invalid render preload resource "+resource.Guid+"_"+std::to_string(resource.LocalID);
                return false;
            }
            batch->Items[{type,resource}]|=kind==Kind::VegetationMesh;
        }
        if(!pending)pending=std::move(batch);
        else {
            pending->Items.merge(batch->Items);
            for(const auto& [key,vegetation]:batch->Items)
                if(vegetation)pending->Items.find(key)->second=true;
        }
        return true;
    }
};
}
