#include "GRuntimeExport.h"
#include "RuntimePhysicsApi.h"
#include "RuntimeResourceApi.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace GRuntime;

void Check(bool ok, const std::string &message) {
    if (!ok) throw std::runtime_error(message);
}

// Two independently indexed, upward-facing tiles with a shared boundary.
// No shared vertices, material, asset database or rendering dependency.
struct Tiles final : IRuntimeResourceProvider {
    MeshRenderData Surface[2];
    explicit Tiles(float grade, bool ridge = false) {
        for (unsigned part = 0; part != 2; ++part) {
            std::vector<float> points;
            std::vector<std::uint32_t> triangles;
            for (unsigned row = 0; row <= 32; ++row) {
                for (unsigned col = 0; col <= 16; ++col) {
                    const float z = row * .25f;
                    const float x = col * .25f - 2;
                    const float y = ridge ? grade * x - .01f * std::abs(z - 4) : grade * z;
                    points.insert(points.end(), {x, y, z});
                    if (row == 32 || col == 16) continue;
                    const auto i = row * 17 + col;
                    if ((row + col + part) % 2)
                        triangles.insert(triangles.end(), {i,i+17,i+18, i,i+18,i+1});
                    else
                        triangles.insert(triangles.end(), {i,i+17,i+1, i+1,i+17,i+18});
                }
            }
            auto &mesh = Surface[part];
            mesh.VertexCount = static_cast<std::uint32_t>(points.size()/3);
            mesh.VertexStride = 12;
            mesh.IndexCount = static_cast<std::uint32_t>(triangles.size());
            mesh.IndexOffset = points.size()*sizeof(float);
            const auto bytes = triangles.size()*sizeof(std::uint32_t);
            mesh.Bytes.resize(mesh.IndexOffset+bytes);
            std::memcpy(mesh.Bytes.data(), points.data(), mesh.IndexOffset);
            std::memcpy(mesh.Bytes.data()+mesh.IndexOffset, triangles.data(), bytes);
        }
    }
    std::uint64_t GetRevision() const override {return 1;}
    bool LoadMesh(const ResourceReference &id, MeshRenderData &out, std::string &error) override {
        if (id.LocalID != 1 && id.LocalID != 2) { error="Unknown tile"; return false; }
        out = Surface[id.LocalID-1]; error.clear(); return true;
    }
    bool LoadTexture(const ResourceReference &, TextureRenderData &, std::string &) override {return false;}
    bool LoadMaterial(const ResourceReference &, MaterialRenderData &, std::string &) override {return false;}
};

struct Fixture {
    Tiles Resources;
    std::unique_ptr<IGRuntime> Runtime;
    IScene *Scene;
    IPhysicsShapeQueries *Queries;
    IRigidbodyComponent *Body;
    ICapsuleColliderComponent *Capsule;
    IGameObject *Actor;
    PhysicsQuerySettings Query;
    std::string Error;
    static constexpr CapsuleColliderShape Shape{.32f, 1.76f, PhysicsAxis::Y};

    Fixture(const char *sdk, PhysicsBackend backend, float grade, bool ridge = false)
        : Resources(grade, ridge), Runtime(Export(sdk)) {
        Check(bool(Runtime), "Load Runtime");
        auto settings = Runtime->GetProjectSettings();
        settings.PhysicsBackend = backend;
        Check(Runtime->SetProjectSettings(settings, Error), Error);
        Runtime->SetResourceProvider(&Resources);
        Scene = Runtime->CreateScene("Capsule and mesh");
        Queries = dynamic_cast<IPhysicsShapeQueries *>(Runtime.get());
        Check(Scene && Queries, "Missing scene or shape queries");
        Actor = Scene->CreateGameObject("Capsule");
        Body = Actor->AddComponent<IRigidbodyComponent>();
        Capsule = Actor->AddComponent<ICapsuleColliderComponent>();
        ColliderSettings local;
        local.Center.Y = Shape.Height * .5f;
        Check(Body && Capsule && Capsule->SetColliderSettings(local) && Capsule->SetShape(Shape),
              "Capsule with origin at foot");
        Query.IgnoredObjectIDs.push_back(Actor->GetInstanceID());
    }

    std::uint64_t Tile(unsigned i, Vector3d position) {
        auto *ground = Scene->CreateGameObject("Terrain tile");
        ground->GetTransform()->SetLocalPosition(position);
        auto *collider = ground->AddComponent<IMeshColliderComponent>();
        Check(collider && collider->SetShape({{"46813579aabbccddeeff001122334455", i+1}, false}), "Terrain shape");
        return collider->GetComponentInstanceID();
    }
    WorldPoint Foot() const { return Actor->GetTransform()->GetWorldMatrix().Translation(); }
    bool Cast(Vector3d travel, PhysicsShapeHit &hit) {
        auto center = Foot();
        center.Y += .5f * Shape.Height;
        const bool found = Queries->CastShape(Scene, {center, {}, Shape}, travel, hit, Query, Error);
        Check(Error.empty(), Error);
        return found;
    }
};

// Two gently sloping faces meet at an internal convex edge. The bottom sphere
// grazes the ridge within 25 micrometres. Check both the query and the real
// solver, since a valid ground ray alone cannot prove a supporting contact.
void Support(const char *sdk, PhysicsBackend backend) {
    constexpr float grade = -.04f;
    constexpr double x = .13;
    unsigned contacts = 0;
    Fixture f(sdk, backend, grade, true);
    const auto floor = f.Tile(0, {0,8,0});
    const double y = 8 + x*grade + f.Shape.Radius*(std::sqrt(1.+double(grade)*grade)-1.) - .000025;
    f.Actor->GetTransform()->SetLocalPosition({x,y,4-.00005});
    Check(f.Body->SetConstraints(PhysicsConstraint::FreezeRotation) && f.Body->SetContinuous(true),
          "Dynamic capsule settings");
    const auto token = f.Capsule->RegisterCollisionEnter([floor, &contacts](const auto &event) {
        if (event.Other.ComponentID == floor) ++contacts;
    });
    Check(token && f.Runtime->BeginExecution(f.Error), f.Error);
    PhysicsShapeHit hit;
    const bool found = f.Cast({-.002,0,-.005}, hit);
    double lowest = y;
    for (int i = 0; i < 120; ++i) {
        f.Runtime->FixedUpdate(1.f/60.f);
        lowest = std::min(lowest, f.Foot().Y);
    }
    std::cout << "Ridge drop=" << y-lowest << " contacts=" << contacts << " normalY=" << hit.Normal.Y
              << " depth=" << hit.PenetrationDepth << '\n';
    Check(contacts && lowest > y-.01 && std::abs(f.Foot().Y-y) < .01, "Capsule lost support on internal mesh edge");
    Check(found && hit.Collider.ComponentID == floor && hit.Normal.Y > .99f &&
          !hit.InitialOverlap && hit.PenetrationDepth == 0, "Shallow ridge reported as a wall or initial overlap");
    Check(f.Capsule->UnregisterCollisionEnter(token) && f.Runtime->EndExecution(f.Error), f.Error);
}

void Traverse(const char *sdk, PhysicsBackend backend, float grade, double clearance) {
    Fixture f(sdk, backend, grade);
    constexpr double x = 100000.0005, y = 8, z = -100000.0005;
    const auto first = f.Tile(0, {x,y-8*grade,z-8});
    const auto second = f.Tile(1, {x,y,z});
    const double offset = clearance + f.Shape.Radius * (std::sqrt(1.+double(grade)*grade)-1.);
    const auto foot = [&](double distance) {
        return WorldPoint{x+.113, y+distance*grade+offset, z+distance};
    };
    auto *wall = f.Scene->CreateGameObject("Stop");
    wall->GetTransform()->SetLocalPosition({x,y+1,z+7});
    Check(wall->AddComponent<IBoxColliderComponent>()->SetShape({{2,3,.25f}}), "Wall");
    const auto start = foot(-6);
    f.Actor->GetTransform()->SetLocalPosition({start.X, start.Y, start.Z});
    Check(f.Body->SetMotionType(PhysicsMotionType::Kinematic), "Kinematic capsule");
    const auto *sweep = dynamic_cast<const IRigidbodySweep *>(f.Body);
    Check(sweep && f.Runtime->BeginExecution(f.Error), f.Error);
    constexpr double step = .125;
    const Vector3d travel{0, grade*step, step};
    for (unsigned i = 0; i < 96; ++i) {
        const double at = -6 + step*i;
        const auto now = f.Foot();
        const auto expected = foot(at);
        Check(std::abs(now.Z-expected.Z) < 1.e-5 && std::abs(now.Y-expected.Y) < 1.e-5, "Published pose drift");
        double fraction = -1;
        Check(sweep->Sweep(travel, fraction, f.Error), f.Error);
        PhysicsShapeHit hit;
        const bool found = f.Cast(travel, hit);
        // A tangent sweep can graze the next tile. Only a ground-facing
        // normal is valid there. With clearance neither query may block.
        Check(fraction >= 0 && fraction <= 1, "Invalid sweep fraction");
        if (found || fraction < 1)
            Check(clearance == 0 && found && hit.Normal.Y > .99f &&
                  (hit.Collider.ComponentID == first || hit.Collider.ComponentID == second),
                  "Unexpected barrier on a continuous surface");
        PhysicsRaycastHit floor;
        Check(f.Runtime->Raycast(f.Scene, {{now.X,now.Y+1,now.Z+.03125}, {0,-1,0}}, 2, floor, f.Query, f.Error), f.Error);
        Check(floor.Collider.ComponentID == (at < 0 ? first : second) && floor.Normal.Y > .99f &&
              std::abs(floor.Position.Y - (y+grade*(at+.03125))) < .0001, "Incorrect ground ray");
        Check(f.Body->MoveKinematic(foot(at+step), {}), "Kinematic command");
        f.Runtime->FixedUpdate(1.f/60.f);
    }
    const auto end = f.Foot();
    Check(std::abs(end.Z-start.Z-12) < 1.e-5 && std::abs(end.Y-start.Y-12*grade) < 1.e-5, "Incomplete crossing");
    if (clearance > 0) {
        double fraction = -1;
        PhysicsShapeHit hit;
        const Vector3d forward{0,grade,1};
        Check(sweep->Sweep(forward, fraction, f.Error) && fraction > .54 && fraction < .57 &&
              f.Cast(forward, hit) && hit.Normal.Z < -.99f && hit.Collider.ObjectID == wall->GetInstanceID(),
              "Failed to block a real wall after the crossing");
    }
    Check(f.Runtime->EndExecution(f.Error), f.Error);
}
}

int main(int argc, char **argv) {
    try {
        Check(argc == 3, "Pass SDK directory and backend");
        const std::string_view name = argv[2];
        Check(name == "Jolt" || name == "PhysX", "Unknown backend");
        const auto backend = name == "Jolt" ? PhysicsBackend::Jolt : PhysicsBackend::PhysX;
        Support(argv[1], backend);
        for (const float grade : {0.f, .03125f, -.03125f})
            for (const double clearance : {0., .001})
                Traverse(argv[1], backend, grade, clearance);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
