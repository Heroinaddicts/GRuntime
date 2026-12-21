#include "GRuntimeExport.h"
#include <iostream>
#include <stdexcept>
#include <set>

static void Check(bool condition,const char* message) {
    if (!condition) throw std::runtime_error(message);
}
int main(int argc,char** argv) {
    GRuntime::IGRuntime* runtime=nullptr;
    try {
        Check(argc==2,"Pass the Runtime directory");
        runtime=Export(argv[1]);Check(runtime,"Cannot load Runtime");
        auto* scene=runtime->CreateScene("Components");
        auto* object=scene->CreateGameObject("Repeated colliders");
        auto* first=object->AddComponent<GRuntime::IBoxColliderComponent>();
        auto* second=object->AddComponent<GRuntime::IBoxColliderComponent>();
        auto* sphere=object->AddComponent<GRuntime::ISphereColliderComponent>();
        Check(first&&second&&sphere&&first!=second,"Same Collider type was treated as a singleton");
        const auto firstID=first->GetComponentInstanceID(),secondID=second->GetComponentInstanceID();
        Check(firstID&&secondID&&firstID!=secondID,"Live Collider identities are missing or repeated");
        Check(object->GetComponent<GRuntime::IColliderComponent>()==first,
            "Base Collider lookup did not resolve a derived Collider");
        Check(object->GetComponents<GRuntime::IColliderComponent>().size()==3,
            "Base Collider enumeration lost repeated or derived instances");
        auto* rigidbody=object->AddComponent<GRuntime::IRigidbodyComponent>();
        Check(rigidbody&&object->AddComponent<GRuntime::IRigidbodyComponent>()==rigidbody,
            "Rigidbody lost its singleton contract");
        std::set<std::uint64_t> identities;
        for(std::size_t i=0;i<object->GetComponentCount();++i)
            Check(identities.insert(object->GetComponentAt(i)->GetComponentInstanceID()).second,
                "Components on an owner share a live identity");
        Check(object->RemoveComponentInstance(secondID),"Exact Collider removal failed");
        const auto remaining=object->GetComponents<GRuntime::IColliderComponent>();
        Check(remaining.size()==2&&remaining.front()==first,"Exact removal deleted the first Collider instead");
        auto* third=object->AddComponent<GRuntime::IBoxColliderComponent>();
        Check(third&&third->GetComponentInstanceID()>secondID,"A deleted component identity was reused");
        Check(!object->RemoveComponentInstance(object->GetTransform()->GetComponentInstanceID()),
            "Exact removal deleted the intrinsic Transform");
        std::string error;
        auto* fromCatalog=runtime->AddBuiltinComponent(object,"GRuntime.BoxCollider",error);
        Check(fromCatalog&&fromCatalog!=first&&fromCatalog!=third,"Catalog add rejected or reused a repeated Collider");
        bool foundCollider=false,foundBody=false;
        for(const auto& type:runtime->GetBuiltinComponentTypes()) {
            if(type.TypeID=="GRuntime.BoxCollider")foundCollider=type.AllowMultiple;
            if(type.TypeID=="GRuntime.Rigidbody")foundBody=!type.AllowMultiple;
        }
        Check(foundCollider&&foundBody,"Add Component catalog has incorrect multiplicity");
        delete runtime;runtime=nullptr;
        std::cout<<"PASS component identities, inherited Collider lookup, multiplicity and exact removal\n";
        return 0;
    } catch(const std::exception& error) {
        delete runtime;std::cerr<<"FAIL "<<error.what()<<'\n';return 1;
    }
}
