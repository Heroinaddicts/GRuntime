#pragma once
#include "../Api/RuntimeBuiltinResources.h"
#include "../Api/RuntimeRenderPreload.h"
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <vector>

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

    // A prepared multi-part change waits only on its own dependencies.
    // Destroying the scene or cancelling a ticket releases the receipt.
    struct Receipt {
        std::map<Key,bool> Pending;
        std::string Failure;
        bool Closed=false;
    };
    std::vector<std::weak_ptr<Receipt>> Receipts;
    // A fire-and-forget prefetch always wins. A ticket-only dependency
    // stops consuming decode/upload work when its last requester cancels.
    std::set<Key> Conditional;
    bool Requested(const Key& key) const {
        if (!Conditional.contains(key)) return true;
        for (const auto& weak : Receipts)
            if (auto receipt=weak.lock();receipt && receipt->Pending.contains(key)) return true;
        return false;
    }
    ~RenderPreloadQueue() {
        for (const auto& weak : Receipts) if (auto item=weak.lock()) item->Closed=true;
    }
    void Complete(const Key& key,bool ok) const {
        for (const auto& weak : Receipts) if (auto item=weak.lock()) {
            if (item->Pending.erase(key) && !ok && item->Failure.empty())
                item->Failure="GPU preparation failed: "+key.Resource.Guid+"/"+std::to_string(key.Resource.LocalID);
        }
    }

    static bool Enqueue(std::unique_ptr<RenderPreloadQueue>& pending,
        std::span<const RenderPreloadItem> items,std::string& error,const std::shared_ptr<Receipt>& receipt={}) {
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
        if (receipt) {
            receipt->Pending=batch->Items;
            for (const auto& [key,unused] : batch->Items) {
                if (!pending) batch->Conditional.insert(key);
                else if (!pending->Items.contains(key)) pending->Conditional.insert(key);
            }
        } else if (pending && !pending->Conditional.empty()) {
            for (const auto& [key,unused] : batch->Items) pending->Conditional.erase(key);
        }
        if(!pending)pending=std::move(batch);
        else {
            pending->Items.merge(batch->Items);
            for(const auto& [key,vegetation]:batch->Items)
                if(vegetation)pending->Items.find(key)->second=true;
        }
        if (receipt) {
            std::erase_if(pending->Receipts,[](const auto& r){return r.expired();});
            pending->Receipts.push_back(receipt);
        }
        return true;
    }
};
}
