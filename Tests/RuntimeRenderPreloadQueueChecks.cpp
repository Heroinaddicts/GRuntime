#include "../Renderer/RuntimeRenderPreloadQueue.h"
#include <array>
#include <iostream>
#include <stdexcept>

using namespace GRuntime;
namespace {
void Check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
}

int main() {
    try {
        using K=RenderPreloadKind;
        using Item=RenderPreloadItem;
        using Queue=RenderPreloadQueue;
        std::unique_ptr<Queue> pending;
        const ResourceReference mesh{"aabbccddeeff00112233445566778899",1},second{mesh.Guid,2};
        const ResourceReference other{"ffeeccddeeff00112233445566778899",1};
        std::string error;
        const auto enqueue=[&](std::span<const Item> batch) {
            error.clear();
            return Queue::Enqueue(pending,batch,error);
        };
        Check(!enqueue({})&&!error.empty()&&!pending,"Empty request created a queue");
        std::array first{Item{K::Mesh,mesh},Item{K::Mesh,mesh},Item{K::Mesh,second},Item{K::Mesh,other}};
        Check(enqueue(first)&&pending->Items.size()==3,"Resource identities were merged incorrectly");
        first={};
        Check(!pending->Items.at({K::Mesh,mesh}),"Request retained a borrowed reference");
        for(const Item& bad:{Item{K::Texture,{}},Item{K::Mesh,{mesh.Guid,0}},
            Item{K::Mesh,{"",2}},Item{K::Material,GetBuiltinMeshReference(PrimitiveType::Cube)},
            Item{K::Mesh,{BuiltinMeshGuid,100}},Item{static_cast<K>(-1),mesh}}) {
            const std::array invalid{Item{K::VegetationMesh,mesh},Item{K::Material,second},bad};
            Check(!enqueue(invalid)&&!error.empty()&&pending->Items.size()==3&&!pending->Items.at({K::Mesh,mesh}),
                "Invalid addition altered an earlier request");
        }
        const std::array upgrade{Item{K::VegetationMesh,mesh},Item{K::Mesh,mesh},Item{K::Texture,second},
            Item{K::Mesh,GetBuiltinMeshReference(PrimitiveType::Quad)}};
        Check(enqueue(upgrade)&&enqueue(upgrade)&&pending->Items.size()==5&&pending->Items.at({K::Mesh,mesh})&&
            !pending->Items.at({K::Mesh,second}),"Vegetation deduplication or upgrade lost an identity");
        auto processing=std::move(pending);
        const std::array next{Item{K::Mesh,mesh}};
        Check(enqueue(next)&&
            pending->Items.size()==1&&!pending->Items.at({K::Mesh,mesh})&&processing->Items.size()==5,
            "A new request mutated the active batch");
        pending.reset();
        Check(processing->Items.at({K::Mesh,mesh}),"Cancelling pending work altered the active batch");
        auto a=std::make_shared<Queue::Receipt>(),b=std::make_shared<Queue::Receipt>();
        const Queue::Key shared{K::Mesh,mesh},onlyA{K::Material,second};
        const std::array request{Item{K::Mesh,mesh},Item{K::Material,second}};
        Check(Queue::Enqueue(pending,request,error,a) && Queue::Enqueue(pending,next,error,b),"ticket enqueue");
        a.reset();
        Check(pending->Requested(shared) && !pending->Requested(onlyA),"cancelled a sibling or kept abandoned work");
        Check(enqueue(next),"shared independent prefetch");
        b.reset();
        Check(pending->Requested(shared),"standalone prefetch lost with last ticket");
        a=std::make_shared<Queue::Receipt>();
        Check(Queue::Enqueue(pending,request,error,a),"reuse of cancelled key");
        Check(pending->Requested(onlyA),"resubmitted dependency stayed cancelled");
        pending->Complete(shared,true);
        pending->Complete(onlyA,false);
        pending.reset();
        Check(a->Closed && a->Pending.empty() && !a->Failure.empty(),"incomplete upload receipt");
        std::cout<<"PASS render preload queue ownership, transactional rejection, deduplication and LOD upgrade\n";
        return 0;
    } catch(const std::exception& error) {
        std::cerr<<"FAIL "<<error.what()<<'\n';
        return 1;
    }
}
