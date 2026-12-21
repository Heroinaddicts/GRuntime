#include "GRuntimeExport.h"
#include "RuntimePhysicsApi.h"
#include "RuntimeRenderApi.h"
#include "RuntimeResourceApi.h"
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
using namespace GRuntime;

struct EmptyResources final : IRuntimeResourceProvider {
    std::uint64_t GetRevision() const override { return 0; }
    bool LoadMesh(const ResourceReference&, MeshRenderData&, std::string&) override { return false; }
    bool LoadTexture(const ResourceReference&, TextureRenderData&, std::string&) override { return false; }
    bool LoadMaterial(const ResourceReference&, MaterialRenderData&, std::string&) override { return false; }
};

void Check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
}

int main(int argc, char** argv) {
    try {
        Check(argc == 2, "Expected deployed server SDK directory");
        for (const auto& file : std::filesystem::directory_iterator(argv[1])) {
            const auto name = file.path().filename().string();
            Check(name.find("GRHI") == std::string::npos && name.find("SDL3") == std::string::npos,
                  "Unexpected graphics dependency in server deployment: " + name);
        }
        EmptyResources resources;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(runtime != nullptr, "Server Runtime failed to load");
        std::string error;
        Check(!runtime->CreateOffscreenRenderer(16, 16, &resources, error) &&
              error.find("server-only") != std::string::npos, "Server attempted to load a graphics backend");
        Check(runtime->SetScriptExecutionDomain(ScriptExecutionDomain::Server, error), error);
        auto* scene = runtime->CreateScene("Server");
        Check(scene != nullptr, "Cannot create server scene");
        auto* object = scene->CreateGameObject("Body");
        Check(object && object->AddComponent<IBoxColliderComponent>(), "Cannot add collider");
        auto* body = object->AddComponent<IRigidbodyComponent>();
        Check(body && body->SetGravityFactor(0) && body->SetLinearVelocity({1, 0, 0}), "Cannot set body velocity");
        Check(runtime->BeginExecution(error), error);
        runtime->FixedUpdate(1.f / 60.f);
        Check(object->GetTransform()->GetWorldMatrix().Translation().X > 0.0, "Server physics did not advance");
        Check(runtime->EndExecution(error), error);
        std::cout << "PASS deployed server Runtime, no graphics backend, live physics\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
