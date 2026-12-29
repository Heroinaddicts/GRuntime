#include "Physics/RuntimePhysicsSystem.h"
#include "RuntimeBuiltinResources.h"
#include <iostream>
#include <stdexcept>

namespace GRuntime {
// Query-only worlds otherwise have no externally observable teardown boundary.
struct PhysicsStorageInspection {
    static void Check(const Runtime& runtime, std::size_t scenes, std::size_t meshShapes) {
        const auto* physics=runtime.GetPreparedPhysics();
        if(!physics||physics->_Worlds.size()!=scenes||physics->_ColliderKeys.size()!=scenes||
           physics->_Identities.size()!=scenes||physics->_MeshShapes.size()!=meshShapes)
            throw std::runtime_error("Unexpected resident physics worlds, identity maps or mesh shapes");
    }
};
}

int main() {
    using namespace GRuntime;
    try {
        Runtime runtime;
        std::string error;
        const auto query=[&](IScene* scene,IGameObject* object) {
            PhysicsRaycastHit hit;
            if(!runtime.Raycast(scene,{{0,4,0},{0,-1,0}},10,hit,{},error)||
               hit.Collider.SceneID!=scene->GetInstanceID()||hit.Collider.ObjectID!=object->GetInstanceID())
                throw std::runtime_error("Wrong collider in edit-mode query: "+error);
        };
        auto* retained=runtime.CreateScene("Retained");
        auto* box=retained->CreateGameObject("Box");
        if(!box->AddComponent<IBoxColliderComponent>())throw std::runtime_error("Cannot create box");
        query(retained,box);
        for(unsigned i=0;i<4;++i) {
            auto* scene=runtime.CreateScene("Temporary");
            auto* floor=scene->CreateGameObject("Floor");
            floor->AddComponent<IMeshComponent>()->SetMesh(GetBuiltinMeshReference(PrimitiveType::Plane));
            if(!floor->AddComponent<IMeshColliderComponent>())throw std::runtime_error("Cannot create plane");
            query(scene,floor);
            PhysicsStorageInspection::Check(runtime,2,1);
            if(!runtime.DestroyScene(scene))throw std::runtime_error("Cannot remove temporary scene");
            // No Step, Prepare, EndExecution or other query can sweep old worlds here.
            PhysicsStorageInspection::Check(runtime,1,0);
            query(retained,box);
        }
        if(!runtime.ParkAuthoringScenes({retained->GetInstanceID()},error))throw std::runtime_error(error);
        PhysicsStorageInspection::Check(runtime,0,0);
        if(!runtime.RestoreAuthoringScenes(error))throw std::runtime_error(error);
        query(retained,box);
        auto* broken=runtime.CreateScene("Failed query");
        auto* collider=broken->CreateGameObject("No provider")->AddComponent<IBoxColliderComponent>();
        auto settings=collider->GetColliderSettings();
        settings.Material={"0123456789abcdef0123456789abcdef",1};
        PhysicsRaycastHit hit;
        if(!collider->SetColliderSettings(settings)||
           runtime.Raycast(broken,{{0,4,0},{0,-1,0}},10,hit,{},error)||error.empty())
            throw std::runtime_error("Missing material did not fail query synchronization");
        if(!runtime.DestroyScene(broken))throw std::runtime_error("Cannot remove failed query scene");
        PhysicsStorageInspection::Check(runtime,1,0);
        if(!runtime.DestroyScene(retained))throw std::runtime_error("Cannot remove retained scene");
        PhysicsStorageInspection::Check(runtime,0,0);
        std::cout<<"PASS query-only scene retirement and surviving collider identity\n";
        return 0;
    } catch(const std::exception& failure) {
        std::cerr<<"FAIL "<<failure.what()<<'\n';
        return 1;
    }
}
