#include "GRuntimeExport.h"
#include "RuntimeBuiltinResources.h"
#include "RuntimePropertyObserver.h"
#include "RuntimeResourceApi.h"
#include "../Physics/PhysicsBodyIndex.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace GRuntime;
void Check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void CheckTopology(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Physics topology");
    Check(scene && runtime.BeginExecution(error), error);
    const auto hit = [&](double x, IGameObject* expected, std::uint32_t mask = DefaultRaycastLayers) {
        PhysicsRaycastHit result;
        PhysicsQuerySettings query;
        query.CollisionMask = mask;
        const bool found = runtime.Raycast(scene, {{x, 5, 0}, {0, -1, 0}}, 10, result, query, error);
        Check(error.empty(), error);
        Check(expected ? found && result.Collider.ObjectID == expected->GetInstanceID() : !found,
              "Unexpected collider at x=" + std::to_string(x));
    };
    auto* leaf = scene->CreateGameObject("Initially empty");
    Check(leaf && runtime.SynchronizePhysics(error), error);
    hit(0, nullptr);
    Check(leaf->AddComponent<IBoxColliderComponent>(), "Cannot add a collider to an existing leaf");
    hit(0, leaf);
    Check(scene->DestroyGameObject(leaf), "Cannot destroy collider leaf");
    hit(0, nullptr);

    auto* parent = scene->CreateGameObject("Transform parent");
    Check(parent, "Cannot create parent");
    parent->SetActive(false);
    auto* shape = scene->CreateGameObject("Shape", parent);
    Check(shape && shape->AddComponent<IBoxColliderComponent>(), "Cannot create child collider");
    hit(0, nullptr);
    parent->SetActive(true);
    hit(0, shape);
    auto* box = shape->GetComponent<IBoxColliderComponent>();
    Check(box, "Missing box");
    auto settings = box->GetColliderSettings();
    settings.Enabled = false;
    Check(box->SetColliderSettings(settings), "Cannot disable box");
    hit(0, nullptr);
    settings.Enabled = true;
    Check(box->SetColliderSettings(settings), "Cannot enable box");
    hit(0, shape);
    Check(shape->SetLayer(3), "Cannot change shape layer");
    hit(0, nullptr, 1);
    hit(0, shape, 1u << 3);
    Check(shape->SetLayer(0), "Cannot restore shape layer");
    hit(0, shape, 1);
    auto* other = scene->CreateGameObject("Other parent");
    Check(other, "Cannot create other parent");
    other->GetTransform()->SetLocalPosition({2, 0, 0});
    other->SetActive(false);
    Check(parent->SetParent(other, false), "Cannot move physical subtree");
    hit(0, nullptr);
    hit(2, nullptr);
    other->SetActive(true);
    hit(2, shape);
    Check(parent->SetParent(scene, false), "Cannot restore physical subtree");
    hit(2, nullptr);
    hit(0, shape);
    Check(shape->RemoveComponent<IBoxColliderComponent>(), "Cannot remove last collider");
    hit(0, nullptr);
    parent->SetActive(false);
    Check(shape->AddComponent<ISphereColliderComponent>(), "Cannot add collider below inactive node");
    hit(0, nullptr);
    parent->SetActive(true);
    hit(0, shape);
    Check(parent->SetParent(nullptr, false), "Cannot detach subtree");
    hit(0, nullptr);
    parent->GetTransform()->SetLocalPosition({3, 0, 0});
    Check(parent->SetParent(scene, false), "Cannot reattach subtree");
    hit(3, shape);
    shape->GetTransform()->SetLocalScale({0, 1, 1});
    Check(!runtime.SynchronizePhysics(error) && !error.empty(), "Invalid shape was accepted");
    auto* unrelated = scene->CreateGameObject("Unrelated");
    Check(unrelated && scene->DestroyGameObject(unrelated), "Cannot replace unrelated leaf");
    Check(!runtime.SynchronizePhysics(error), "Leaf removal concealed a failed synchronization");
    shape->GetTransform()->SetLocalScale({1, 1, 1});
    hit(3, shape);
    auto* body = parent->AddComponent<IRigidbodyComponent>();
    Check(body && body->SetGravityFactor(0) && body->SetLinearVelocity({6, 0, 0}), "Cannot add Rigidbody");
    runtime.FixedUpdate(1.f / 60);
    Check(parent->GetTransform()->GetLocalPosition().X > 3.05, "New Rigidbody did not move");
    Check(parent->RemoveComponent<IRigidbodyComponent>(), "Cannot remove Rigidbody");
    parent->GetTransform()->SetLocalPosition({6, 0, 0});
    hit(3, nullptr);
    hit(6, shape);
    Check(scene->DestroyGameObject(parent), "Cannot destroy physical subtree");
    hit(6, nullptr);
    auto* group = scene->CreateGameObject("Compound");
    Check(group && group->AddComponent<IRigidbodyComponent>(), "Cannot create compound body");
    const auto addCapsule = [&](double x, PhysicsAxis axis) {
        auto* child = scene->CreateGameObject("Capsule", group);
        Check(child, "Cannot create capsule child");
        child->GetTransform()->SetLocalPosition({x, 0, 0});
        auto* capsule = child->AddComponent<ICapsuleColliderComponent>();
        Check(capsule && capsule->SetShape({.25f, 3.f, axis}), "Cannot configure capsule axis");
        return child;
    };
    auto* vertical = addCapsule(0, PhysicsAxis::Y);
    auto* horizontal = addCapsule(0, PhysicsAxis::X);
    auto* offset = addCapsule(4, PhysicsAxis::Y);
    auto* third = offset->GetComponent<ICapsuleColliderComponent>();
    auto shifted = third->GetColliderSettings();
    shifted.Center = {1, 0, 0};
    Check(third->SetColliderSettings(shifted), "Cannot offset capsule");
    hit(1, horizontal);
    hit(4, nullptr);
    hit(5, offset);
    Check(horizontal->SetLayer(3), "Cannot filter horizontal capsule");
    hit(0, vertical, 1);
    hit(1, nullptr, 1);
    offset->GetTransform()->SetLocalScale({0, 1, 1});
    Check(!runtime.SynchronizePhysics(error) && !error.empty(), "Degenerate compound child was accepted");
    offset->GetTransform()->SetLocalScale({2, 1, 1});
    hit(6, offset);
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

void CheckIndependentChanges(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Independent bodies");
    Check(scene && runtime.BeginExecution(error), error);
    auto* parent = scene->CreateGameObject("Transform group");
    auto* leaf = scene->CreateGameObject("Leaf", parent);
    auto* other = scene->CreateGameObject("Unrelated");
    auto* moving = other->AddComponent<IRigidbodyComponent>();
    Check(moving && moving->SetGravityFactor(0) && moving->SetLinearDamping(0) &&
          moving->SetLinearVelocity({0, 0, 2}), "Cannot configure unrelated body");
    Check(runtime.SynchronizePhysics(error), error);
    auto* box = leaf->AddComponent<IBoxColliderComponent>();
    Check(box, "Cannot create standalone collider");
    const auto id = leaf->GetInstanceID();
    PhysicsQuerySettings query;
    const auto hit = [&](double x, bool expected) {
        PhysicsRaycastHit result;
        const bool found = runtime.Raycast(scene, {{x, 5, 0}, {0, -1, 0}}, 10, result, query, error);
        Check(error.empty(), error);
        Check(found == expected && (!found || result.Collider.ObjectID == id), "Wrong independent body");
    };
    hit(0, true);
    auto* body = leaf->AddComponent<IRigidbodyComponent>();
    Check(body && body->SetGravityFactor(0), "Cannot make leaf dynamic");
    hit(0, true);
    leaf->SetActive(false);
    hit(0, false);
    leaf->SetActive(true);
    Check(body->SetEnabled(false), "Cannot convert leaf back to static");
    leaf->GetTransform()->SetLocalScale({0, 1, 1});
    Check(!runtime.SynchronizePhysics(error) && !error.empty(), "Invalid changed leaf was accepted");
    leaf->GetTransform()->SetLocalScale({1, 1, 1});
    hit(0, true);
    parent->GetTransform()->SetLocalPosition({4, 0, 0});
    hit(4, true);
    query.IgnoredObjectIDs = {id};
    hit(4, false);
    query.IgnoredObjectIDs.clear();
    Check(leaf->RemoveComponent<IRigidbodyComponent>(), "Cannot remove motion boundary");
    hit(4, true);
    Check(parent->AddComponent<IRigidbodyComponent>(), "Cannot adopt existing leaf");
    query.IgnoredObjectIDs = {parent->GetInstanceID()};
    hit(4, false);
    query.IgnoredObjectIDs.clear();
    hit(4, true);
    Check(scene->DestroyGameObject(parent), "Cannot retire branch");
    hit(4, false);
    runtime.FixedUpdate(.02f);
    Check(std::abs(other->GetTransform()->GetLocalPosition().Z - .04) < .001,
          "Leaf edits changed unrelated body motion");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

void CheckPrimitiveMotion(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Local shapes");
    Check(scene && runtime.BeginConstruction(error), error);
    auto* parent = scene->CreateGameObject("Parent");
    auto* object = scene->CreateGameObject("Mover", parent);
    auto* body = object->AddComponent<IRigidbodyComponent>();
    auto* box = object->AddComponent<IBoxColliderComponent>();
    Check(body && box && body->SetGravityFactor(0) && body->SetLinearDamping(0) &&
          box->SetShape({{2, 1, 1}}), "Cannot configure local shape");
    Check(runtime.EndConstruction(error) && runtime.BeginExecution(error), error);
    auto* transform = parent->GetTransform();
    const auto hit = [&](double x, IGameObject* expected) {
        PhysicsRaycastHit result;
        const bool found = runtime.Raycast(scene, {{x, 5, 0}, {0, -1, 0}}, 10, result, {}, error);
        Check(error.empty(), error);
        Check(expected ? found && result.Collider.ObjectID == expected->GetInstanceID() : !found,
              "Stale local geometry at x=" + std::to_string(x));
    };
    hit(.8, object);
    transform->SetLocalPosition({4, 0, 0});
    hit(.8, nullptr);
    hit(4.8, object);
    Check(transform->SetLocalRotation({0, 1, 0, 1}), "Cannot rotate parent");
    hit(4.8, nullptr);
    transform->SetLocalScale({1, 1, 2});
    hit(4.8, object);
    transform->SetLocalScale({1, 1, 0});
    Check(!runtime.SynchronizePhysics(error) && !error.empty(), "Singular parent was accepted");
    transform->SetLocalScale({1, 1, 1});
    Check(transform->SetLocalRotation({}), "Cannot restore parent");
    Check(box->SetShape({{.5f, 1, 1}}), "Cannot resize local shape");
    hit(4.8, nullptr);
    hit(4, object);
    auto* child = scene->CreateGameObject("Second shape", object);
    child->GetTransform()->SetLocalPosition({2, 0, 0});
    Check(child->AddComponent<ISphereColliderComponent>(), "Cannot extend local body");
    hit(6, child);
    child->GetTransform()->SetLocalPosition({3, 0, 0});
    hit(6, nullptr);
    hit(7, child);
    Check(scene->DestroyGameObject(child), "Cannot remove compound child");
    hit(7, nullptr);
    Check(body->AddImpulse({1, 0, 0}) && body->AddForce({1, 0, 0}), "Cannot queue motion");
    hit(4, object);
    runtime.FixedUpdate(.02f);
    const float speed = body->GetLinearVelocity().X;
    Check(std::abs(speed - 1.02f) < .001f, "Query consumed or lost a motion command");
    runtime.FixedUpdate(.02f);
    Check(std::abs(body->GetLinearVelocity().X - speed) < .001f, "Motion command was replayed");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

void CheckMotionCommands(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Queued motion");
    Check(scene, "Cannot create motion scene");
    auto* mover = scene->CreateGameObject("Mover");
    auto* rigid = mover->AddComponent<IRigidbodyComponent>();
    Check(rigid && rigid->SetGravityFactor(0) && rigid->SetInterpolate(true) &&
          mover->AddComponent<IBoxColliderComponent>(), "Cannot configure motion fixture");
    auto* obstacle = scene->CreateGameObject("Second body");
    obstacle->GetTransform()->SetLocalPosition({8, 0, 0});
    auto* other = obstacle->AddComponent<IRigidbodyComponent>();
    Check(other && other->SetGravityFactor(0) && obstacle->AddComponent<IBoxColliderComponent>(),
          "Cannot create second body");
    Check(runtime.BeginExecution(error), error);
    // A later, invalid full request must prevent the earlier command from
    // touching the backend. The same command must work on retry.
    Check(rigid->SetAngularVelocity({0, 1, 0}) && rigid->SetLinearVelocity({2, 0, 0}) &&
          rigid->Teleport({4, 0, 0}, {}, false), "Cannot queue motion");
    obstacle->GetTransform()->SetLocalScale({0, 1, 1});
    Check(!runtime.SynchronizePhysics(error) && !error.empty(), "Invalid second body was accepted");
    Check(mover->GetTransform()->GetLocalPosition().X == 0, "Failed sync published an earlier body");
    obstacle->GetTransform()->SetLocalScale({1, 1, 1});
    Check(runtime.SynchronizePhysics(error), error);
    Check(std::abs(mover->GetTransform()->GetLocalPosition().X - 4) < .001 &&
          std::abs(rigid->GetAngularVelocity().Y - 1) < .001f && std::abs(rigid->GetLinearVelocity().X - 2) < .001f,
          "Retry lost pending velocity or teleport");
    Check(rigid->SetLinearVelocity({3, 0, 0}) && runtime.SynchronizePhysics(error), error);
    Check(std::abs(rigid->GetLinearVelocity().X - 3) < .001f && std::abs(rigid->GetAngularVelocity().Y - 1) < .001f,
          "Unchanged pose suppressed velocity publication");
    // Raycast synchronizes input without publishing. An explicit velocity
    // written afterwards must inherit the backend's other channel.
    PhysicsRaycastHit ray;
    Check(rigid->Teleport({4, 0, 0}, {}, true) &&
          runtime.Raycast(scene, {{4, 4, 0}, {0, -1, 0}}, 8, ray, {}, error), error);
    Check(rigid->SetLinearVelocity({5, 0, 0}) && runtime.SynchronizePhysics(error), error);
    Check(rigid->GetAngularVelocity().Y == 0 && std::abs(rigid->GetLinearVelocity().X - 5) < .001f,
          "A geometry query restored angular velocity cleared by teleport");
    Check(rigid->SetLinearVelocity({2, 0, 0}) &&
          runtime.Raycast(scene, {{4, 4, 0}, {0, -1, 0}}, 8, ray, {}, error) &&
          rigid->SetAngularVelocity({0, 1, 0}) && runtime.SynchronizePhysics(error), error);
    Check(std::abs(rigid->GetAngularVelocity().Y - 1) < .001f && std::abs(rigid->GetLinearVelocity().X - 2) < .001f,
          "A geometry query lost a pending linear velocity");

    auto* queries = dynamic_cast<IPhysicsShapeQueries*>(&runtime);
    auto* sweep = dynamic_cast<IRigidbodySweep*>(rigid);
    Check(queries && sweep, "Missing physical query interfaces");
    PhysicsQueryShape probe{{4, 4, 0}, {}, CapsuleColliderShape{.25f, 2, PhysicsAxis::Y}};
    PhysicsQuerySettings filter;
    std::vector<PhysicsShapeHit> hits;
    const auto cast = [&] { return queries->CastShape(scene, probe, {0, -8, 0}, hits, filter, error); };
    Check(cast() && hits.size() == 1 && hits.front().Collider.ObjectID == mover->GetInstanceID(), error);
    const double upright = hits.front().Distance;
    filter.IgnoredObjectIDs = {mover->GetInstanceID()};
    Check(!cast() && hits.empty() && error.empty(), "Single-object exclusion retained a result");
    filter.IgnoredObjectIDs = {obstacle->GetInstanceID(), obstacle->GetInstanceID()};
    Check(cast() && hits.size() == 1 && std::abs(hits.front().Distance - upright) < .001,
          "Exclusion list leaked into a later cast");
    filter.IgnoredObjectIDs.clear();
    probe.Geometry = CapsuleColliderShape{.25f, 2, PhysicsAxis::X};
    Check(cast() && hits.front().Distance > upright + .5, "Capsule axis was not refreshed");
    probe.Rotation = {0, 0, 1, 1};
    Check(cast() && std::abs(hits.front().Distance - upright) < .005, "Capsule rotation was not refreshed");
    double fraction = 0;
    Check(sweep->Sweep({8, 0, 0}, fraction, error) && fraction > 0 && fraction < 1, error);
    mover->SetActive(false);
    Check(!sweep->Sweep({8, 0, 0}, fraction, error) && fraction == 0 && !error.empty(),
          "Sweep retained an inactive body");
    Check(!cast() && hits.empty() && error.empty(), "Inactive collider survived a snapshot query");
    mover->SetActive(true);
    Check(runtime.SynchronizePhysics(error) && cast() && hits.size() == 1 &&
          sweep->Sweep({8, 0, 0}, fraction, error) && fraction > 0 && fraction < 1,
          "Same-frame reactivation lost a collider or its owner");
    // Clearing the local physics pose and teleporting back to the previous
    // backend result must restore physics ownership even at identical TRS.
    mover->GetTransform()->SetLocalPosition({7, 0, 0});
    Check(rigid->Teleport({4, 0, 0}, {}, true) && runtime.SynchronizePhysics(error), error);
    Check(std::abs(mover->GetTransform()->GetLocalPosition().X - 4) < .001 &&
          rigid->GetAngularVelocity().Y == 0 && rigid->GetLinearVelocity().X == 0,
          "Repeated teleport did not restore ownership or clear both velocity channels");
    Check(rigid->Teleport({4, 0, 0}, {0, 1, 0, 1}) && runtime.SynchronizePhysics(error), error);
    Check(std::abs(mover->GetTransform()->GetWorldMatrix()(0, 0)) < .001, "Same-position rotation was lost");

    auto* zone = obstacle->GetComponent<IBoxColliderComponent>();
    auto sensor = zone->GetColliderSettings();
    sensor.IsTrigger = true;
    Check(obstacle->RemoveComponent<IRigidbodyComponent>() && zone->SetColliderSettings(sensor) &&
          rigid->SetMotionType(PhysicsMotionType::Kinematic) &&
          runtime.SynchronizePhysics(error), error);
    Check(rigid->MoveKinematic({8, 0, 0}, {}) && runtime.SynchronizePhysics(error), error);
    Check(std::abs(mover->GetTransform()->GetLocalPosition().X - 4) < .001, "Preview consumed kinematic target");
    for (int i = 0; i < 3; ++i) runtime.FixedUpdate(1.f / 60);
    Check(std::abs(mover->GetTransform()->GetLocalPosition().X - 8) < .001 &&
          std::abs(rigid->GetLinearVelocity().X) < .001f, "Kinematic target or subsequent stop was lost");
    unsigned stay = 0, exit = 0;
    const auto token = zone->RegisterTriggerStay([&](const TriggerEvent&) { ++stay; });
    const auto end = zone->RegisterTriggerExit([&](const TriggerEvent&) { ++exit; });
    runtime.FixedUpdate(1.f / 60);
    Check(stay == 1 && zone->UnregisterTriggerStay(token), "Late trigger listener missed an existing pair");
    runtime.FixedUpdate(1.f / 60);
    Check(rigid->MoveKinematic({4, 0, 0}, {}), "Cannot leave trigger");
    for (int i = 0; i < 3; ++i) runtime.FixedUpdate(1.f / 60);
    Check(stay == 1 && exit == 1 && zone->UnregisterTriggerExit(end), "Trigger phases were not independent");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

void CheckSubscriptionLifetime(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Contact subscription lifetime");
    auto* zone = scene->CreateGameObject("Sensor");
    auto* sensor = zone->AddComponent<IBoxColliderComponent>();
    auto* node = scene->CreateGameObject("Visitor");
    node->GetTransform()->SetLocalPosition({6, 0, 0});
    auto* body = node->AddComponent<IRigidbodyComponent>();
    auto* visitor = node->AddComponent<ISphereColliderComponent>();
    Check(sensor && visitor && body && body->SetMotionType(PhysicsMotionType::Kinematic) &&
          sensor->SetShape({{4, 4, 4}}), "Cannot configure contact pair");
    auto settings = sensor->GetColliderSettings();
    settings.IsTrigger = true;
    Check(sensor->SetColliderSettings(settings) && runtime.BeginExecution(error) &&
          runtime.SynchronizePhysics(error), error);
    const auto steps = [&] {
        for (int i = 0; i < 3; ++i) runtime.FixedUpdate(1.f / 60);
    };
    steps(); // Both colliders have already synchronized without subscribers.
    const auto original = visitor->GetComponentInstanceID();
    const auto zoneID = zone->GetInstanceID();
    unsigned initial = 0, added = 0, stale = 0, exits = 0, fresh = 0, finalExit = 0;
    bool wrong = false;
    IColliderComponent* pair[]{sensor, visitor};
    std::uint64_t tokens[2]{};
    // Do not depend on backend pair ordering. The first callback replaces
    // the subscription on the other side before that side receives Enter.
    for (unsigned side = 0; side < 2; ++side) {
        tokens[side] = pair[side]->RegisterTriggerEnter([&, side](const TriggerEvent& event) {
            ++initial;
            auto* other = pair[1 - side];
            wrong |= !other->UnregisterTriggerEnter(tokens[1 - side]);
            tokens[1 - side] = other->RegisterTriggerEnter([&, first = event.Self](const TriggerEvent& next) {
                ++added;
                wrong |= next.Other != first;
            });
            wrong |= !tokens[1 - side];
        });
        Check(tokens[side] != 0, "Cannot register a late listener");
    }
    Check(body->MoveKinematic({0, 0, 0}, {}), "Cannot enter sensor");
    steps();
    Check(!wrong && initial == 1 && added == 1, "A callback did not update the other side of the pair");
    // Remove all Enter subscriptions before replacing their captured visitor.
    for (unsigned side = 0; side < 2; ++side)
        Check(pair[side]->UnregisterTriggerEnter(tokens[side]), "Cannot retire active subscription");
    Check(visitor->RegisterTriggerExit([&](const TriggerEvent&) { ++stale; }) &&
          sensor->RegisterTriggerExit([&](const TriggerEvent& event) {
              ++exits;
              wrong |= event.Other.ComponentID != original || event.Other.ObjectID != node->GetInstanceID();
          }), "Cannot observe retirement");
    Check(node->RemoveComponent<ISphereColliderComponent>(), "Cannot retire visitor");
    auto* replacement = node->AddComponent<ISphereColliderComponent>();
    Check(replacement && replacement->GetComponentInstanceID() != original &&
          replacement->RegisterTriggerEnter([&](const TriggerEvent&) { ++fresh; }) &&
          replacement->RegisterTriggerExit([&](const TriggerEvent& event) {
              ++finalExit;
              wrong |= event.Other.ObjectID != zoneID;
          }), "Cannot register replacement before synchronization");
    steps();
    Check(!wrong && !stale && !finalExit && exits == 1 && fresh == 1,
          "A retired contact was lost or delivered to a replacement");
    Check(scene->DestroyGameObject(zone), "Cannot destroy sensor");
    steps();
    Check(!wrong && finalExit == 1 && exits == 1 && !stale, "Surviving collider lost the destroyed peer's exit");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

// Create children before the moving parent so ID order differs from the
// order required to convert backend world poses to local transforms.
void CheckPublicationOrder(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Pose publication");
    Check(scene, "Cannot create pose scene");
    const auto create = [&](double x) {
        auto* object = scene->CreateGameObject("Body");
        Check(object, "Cannot create independent body");
        object->GetTransform()->SetLocalPosition({x, 0, 0});
        auto* body = object->AddComponent<IRigidbodyComponent>();
        Check(body && body->SetGravityFactor(0) && body->SetLinearDamping(0), "Cannot configure body");
        return object;
    };
    auto* first = create(4);
    auto* second = create(9);
    auto* parent = create(12);
    Check(parent->GetComponent<IRigidbodyComponent>()->SetLinearVelocity({6, 0, 0}), "Cannot move parent");
    Check(runtime.BeginExecution(error), error);
    runtime.FixedUpdate(1.f / 60);
    Check(first->SetParent(parent, true) && second->SetParent(parent, true), "Cannot parent bodies");
    for (unsigned i = 0; i < 5; ++i) {
        runtime.FixedUpdate(1.f / 60);
        Check(std::abs(first->GetTransform()->GetWorldMatrix()(0, 3) - 4) < .001 &&
              std::abs(second->GetTransform()->GetWorldMatrix()(0, 3) - 9) < .001,
              "Child received its parent's motion during pose publication");
    }
    Check(parent->GetTransform()->GetLocalPosition().X > 12.5, "Parent did not move");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

using Clock = std::chrono::steady_clock;
using Samples = std::array<double, 5>;
double Median(Samples values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}
double TimeMs(auto&& run) {
    const auto start = Clock::now();
    run();
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void CheckMovingMeshIndex() {
    // Same index and fast-path predicate as BuildRequests. Count owners,
    // not shapes or replacement operations, independently of machine speed.
    struct Record { std::uint64_t ComponentID; bool MovingMesh = false; };
    PhysicsBodyIndex<Record> index;
    auto first = index.Install(1, {10}, false);
    auto second = index.Install(2, {0}, true);
    Check(!index.HasMovingMesh(), "Primitive body or static mesh suppressed motion reuse");
    auto* address = &first->second;
    index.SetMesh(first, true);
    Check(index.HasMovingMesh(), "Missing newly declared mesh with unchanged empty geometry");
    index.SetMesh(first, true);
    first = index.Install(1, {11}, true);
    second = index.Install(2, {22}, true);
    Check(&first->second == address && index.HasMovingMesh(), "Mesh rebuild invalidated the owner record");
    index.erase(second);
    Check(index.HasMovingMesh(), "Retiring one of two owners reenabled motion reuse");
    first = index.Install(1, {0}, true);
    Check(!index.HasMovingMesh(), "Converting the last mesh to static kept motion reuse disabled");
    first = index.Install(1, {12}, true);
    Check(index.HasMovingMesh(), "Reactivated mesh did not disable motion reuse");
    first = index.Install(1, {12}, false);
    Check(!index.HasMovingMesh(), "Primitive replacement kept a moving mesh registered");
    index.SetMesh(first, true);
    index.SetMesh(first, false);
    Check(!index.HasMovingMesh(), "Removing an empty mesh retained its owner");
    index.SetMesh(first, true);
    index.erase(first);
    Check(!index.HasMovingMesh(), "Removing the last mesh body kept motion reuse disabled");
}

void CheckMovingMeshRetirement(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Moving mesh retirement");
    Check(scene && runtime.BeginConstruction(error), error);
    for (unsigned i = 0; i < 128; ++i) {
        auto* node = scene->CreateGameObject("Independent body");
        node->GetTransform()->SetLocalPosition({4. + i * 2., 0, 0});
        Check(node->AddComponent<IBoxColliderComponent>() && node->AddComponent<IRigidbodyComponent>(),
              "Cannot create reference bodies");
    }
    auto* owner = scene->CreateGameObject("Changing body");
    auto* body = owner->AddComponent<IRigidbodyComponent>();
    Check(body && runtime.EndConstruction(error) && runtime.BeginExecution(error), error);
    const auto cube = GetBuiltinMeshReference(PrimitiveType::Cube);
    const auto addMesh = [&](IGameObject* node) {
        auto* mesh = node->AddComponent<IMeshColliderComponent>();
        Check(mesh && mesh->SetShape({cube, true}), "Cannot add convex mesh");
    };
    const auto sync = [&] { Check(runtime.SynchronizePhysics(error), error); };
    // A ray synchronizes geometry without stepping or publishing. Use a
    // constant target so the backend query is the same in every sample.
    const auto measure = [&] {
        sync();
        Samples samples;
        for (auto& sample : samples) sample = TimeMs([&] {
            PhysicsRaycastHit hit;
            for (unsigned i = 0; i < 24; ++i)
                Check(runtime.Raycast(scene, {{4, 3, 0}, {0, -1, 0}}, 6, hit, {}, error), error);
        });
        return Median(samples);
    };
    const auto expect = [&](IGameObject* target, double z = 0.) {
        PhysicsRaycastHit hit;
        const bool found = runtime.Raycast(scene, {{0, 3, z}, {0, -1, 0}}, 6, hit, {}, error);
        Check(error.empty() && (target ? found && hit.Collider.ObjectID == target->GetInstanceID() : !found),
              "Stale moving mesh geometry");
    };
    const double baseline = measure();
    addMesh(owner);
    const double moving = measure();
    expect(owner);
    auto* leaf = scene->CreateGameObject("Compound mesh", owner);
    leaf->GetTransform()->SetLocalPosition({0, 0, 2});
    addMesh(leaf);
    sync();
    Check(owner->RemoveComponent<IMeshColliderComponent>(), "Cannot remove first shape");
    sync();
    expect(nullptr);
    expect(leaf, 2);
    Check(scene->DestroyGameObject(leaf), "Cannot retire final compound mesh");
    const double detached = measure();
    expect(nullptr, 2);
    addMesh(owner);
    sync();
    Check(body->SetEnabled(false), "Cannot switch mesh to static");
    const double converted = measure();
    expect(owner);
    Check(body->SetEnabled(true), "Cannot restore moving mesh");
    sync();
    Check(owner->RemoveComponent<IMeshColliderComponent>() && owner->AddComponent<ISphereColliderComponent>(),
          "Cannot replace moving mesh with primitive");
    const double replaced = measure();
    expect(owner);
    addMesh(owner);
    sync();
    Check(scene->DestroyGameObject(owner), "Cannot remove mesh body");
    const double removed = measure();
    expect(nullptr);
    std::cout << "mesh_sync_ms baseline=" << baseline << " moving=" << moving << " detached=" << detached
              << " converted=" << converted << " replaced=" << replaced << " removed=" << removed << '\n';
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

IGameObject* AttachDisplay(IGRuntime& runtime, IGameObject* parent) {
    auto* display = runtime.CreateGameObject("Display");
    Check(display && display->AddComponent<IMeshComponent>() && display->AddComponent<IMeshRendererComponent>(),
          "Cannot create display");
    auto* image = runtime.CreateGameObject("Image", display);
    Check(image && image->AddComponent<IImageComponent>(), "Cannot create image");
    Check(display->SetParent(parent, false), "Cannot attach display");
    return display;
}

// Time the fixed steps themselves. Tree edits, event delivery and frame tail
// work are deliberately outside these samples.
struct StepTimes final : IFixedStepListener {
    Clock::time_point Start;
    std::array<double, 6> Milliseconds{};
    std::size_t Count = 0;
    bool Success = true;
    void OnBeforeFixedStep(const FixedStepEvent&) override { Start = Clock::now(); }
    void OnAfterFixedStep(const FixedStepEvent& step) override {
        Success &= step.Success;
        if (Count < Milliseconds.size())
            Milliseconds[Count] = std::chrono::duration<double, std::milli>(Clock::now() - Start).count();
        ++Count;
    }
};

void CheckMixedTree(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Mixed hierarchy");
    Check(scene && runtime.BeginConstruction(error), error);
    std::vector<IGameObject*> bodies, displays;
    constexpr unsigned count = 500;
    for (unsigned i = 0; i < count; ++i) {
        auto* body = scene->CreateGameObject("Body");
        Check(body, "Cannot create body");
        body->GetTransform()->SetLocalPosition({double(i * 4), 0, 0});
        auto* rigid = body->AddComponent<IRigidbodyComponent>();
        Check(rigid && rigid->SetGravityFactor(0) && rigid->SetLinearDamping(0) &&
              rigid->SetLinearVelocity({0, 0, 1}) && body->AddComponent<ICapsuleColliderComponent>(),
              "Cannot configure moving body");
        bodies.push_back(body);
        displays.push_back(AttachDisplay(runtime, body));
        for (unsigned child = 2; child < 128; ++child)
            Check(scene->CreateGameObject("Child", body), "Cannot create passive child");
    }
    Check(runtime.EndConstruction(error) && runtime.BeginExecution(error), error);
    auto& steps = dynamic_cast<IFixedStepRuntime&>(runtime);
    StepTimes timer;
    Check(steps.RegisterFixedStepListener(&timer), "Cannot observe fixed steps");
    struct Unregister {
        IFixedStepRuntime& Steps;
        StepTimes& Timer;
        ~Unregister() { Steps.UnregisterFixedStepListener(&Timer); }
    } unregister{steps, timer};
    constexpr float dt = 1.f / 60;
    std::size_t completedSteps = 0;
    const auto frame = [&] {
        timer.Count = 0;
        runtime.AdvanceFrame(6 * dt, 6, dt);
        Check(timer.Success && timer.Count == 6 && runtime.EndFrame(error), "Invalid fixed step: " + error);
        completedSteps += timer.Count;
    };
    frame();
    const auto measure = [&](const char* label, auto edit) {
        Samples first{}, later{};
        for (std::size_t i = 0; i < first.size(); ++i) {
            edit(i);
            frame();
            first[i] = timer.Milliseconds[0];
            for (unsigned step = 1; step < 6; ++step) later[i] += timer.Milliseconds[step] / 5;
        }
        std::cout << "bodies=" << count << " initial_passive=" << count * 128 << " edit=" << label
                  << " first_ms=" << Median(first) << " following_ms=" << Median(later) << '\n';
    };
    measure("none", [](std::size_t) {});
    measure("attach_display", [&](std::size_t i) {
        for (unsigned j = 0; j < 56; ++j)
            AttachDisplay(runtime, bodies[i + j]);
    });
    measure("visual", [&](std::size_t i) {
        for (auto* display : displays) {
            display->SetActive(i % 2 != 0);
            Check(display->GetChild(0)->SetLayer(i % 2 ? 0 : 1), "Cannot change image layer");
        }
        Check(displays.back()->SetParent(bodies[i], false), "Cannot move display");
    });
    measure("collider_layer", [&](std::size_t i) {
        Check(bodies.front()->SetLayer(i % 2 ? 0 : 1), "Cannot change physical layer");
    });
    for (auto* body : bodies)
        Check(std::abs(body->GetTransform()->GetLocalPosition().Z - double(completedSteps) * dt) < .001,
              "Body motion changed");
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
}

// One 10 m tile, 0.25 m cells. All instances share local geometry.
struct ContactTile final : IRuntimeResourceProvider {
    ResourceReference Id{"46813579aabbccddeeff001122334455", 1};
    std::uint64_t GetRevision() const override { return 1; }
    bool LoadMesh(const ResourceReference& id, MeshRenderData& out, std::string& error) override {
        if (id != Id) { error = "Unknown contact tile"; return false; }
        std::vector<float> vertices;
        std::vector<std::uint32_t> indices;
        for (unsigned z = 0; z <= 40; ++z)
            for (unsigned x = 0; x <= 40; ++x) {
                vertices.insert(vertices.end(), {x * .25f, 0, z * .25f});
                if (x < 40 && z < 40) {
                    const auto i = z * 41 + x;
                    indices.insert(indices.end(), {i, i+41, i+1, i+1, i+41, i+42});
                }
            }
        out = {};
        out.VertexCount = static_cast<std::uint32_t>(vertices.size() / 3);
        out.VertexStride = 3 * sizeof(float);
        out.IndexCount = static_cast<std::uint32_t>(indices.size());
        out.IndexOffset = vertices.size() * sizeof(float);
        const auto bytes = indices.size() * sizeof(std::uint32_t);
        out.Bytes.resize(out.IndexOffset + bytes);
        std::memcpy(out.Bytes.data(), vertices.data(), out.IndexOffset);
        std::memcpy(out.Bytes.data() + out.IndexOffset, indices.data(), bytes);
        return true;
    }
    bool LoadTexture(const ResourceReference&, TextureRenderData&, std::string&) override { return false; }
    bool LoadMaterial(const ResourceReference&, MaterialRenderData&, std::string&) override { return false; }
};

void CheckMovingContacts(IGRuntime& runtime) {
    constexpr unsigned count = 500;
    struct Observer final : IRuntimeDetailedPropertyObserver {
        unsigned Poses = 0;
        void OnRuntimeObjectPropertiesChanged(std::uint64_t, std::uint64_t, RuntimePropertyChange change) override {
            if (HasRuntimePropertyChange(change, RuntimePropertyChange::TransformPose)) ++Poses;
        }
    } observer;
    const auto saved = runtime.GetProjectSettings();
    auto settings = saved;
    settings.CollisionMatrix[3] &= ~(1u << 3);
    std::string error;
    Check(runtime.SetProjectSettings(settings, error) && runtime.BeginConstruction(error), error);
    auto* scene = runtime.CreateScene("Moving contacts");
    Check(scene, "Cannot create contact scene");
    auto* floor = scene->CreateGameObject("Floor");
    Check(floor, "Cannot create floor");
    floor->GetTransform()->SetLocalPosition({320, -0.5, 400});
    auto* ground = floor->AddComponent<IBoxColliderComponent>();
    Check(ground && ground->SetShape({{160, 1, 160}}), "Cannot create floor shape");
    std::vector<IRigidbodyComponent*> movers;
    for (unsigned i = 0; i < count; ++i) {
        auto* node = scene->CreateGameObject("Moving capsule");
        Check(node && node->SetLayer(3), "Cannot set motion layer");
        node->GetTransform()->SetLocalPosition({300. + 2 * (i % 20), 1, 370. + 2 * (i / 20)});
        auto* body = node->AddComponent<IRigidbodyComponent>();
        Check(body && body->SetConstraints(PhysicsConstraint::FreezeRotation) &&
              node->AddComponent<ICapsuleColliderComponent>(), "Cannot create upright capsule");
        movers.push_back(body);
        AttachDisplay(runtime, node);
        for (unsigned child = 2; child < 58; ++child)
            Check(scene->CreateGameObject("Descendant", node), "Cannot create descendant");
    }
    Check(runtime.EndConstruction(error) && runtime.BeginExecution(error), error);
    for (auto* body : movers)
        Check(runtime.RegisterObjectPropertyObserver(body->GetGameObject()->GetInstanceID(), &observer),
              "Cannot observe moving body");
    constexpr float dt = 1.f / 60;
    const auto step = [&] {
        for (auto* body : movers)
            Check(body->SetLinearVelocity({0, body->GetLinearVelocity().Y, 3}), "Cannot move capsule");
        return TimeMs([&] { runtime.FixedUpdate(dt); });
    };
    const auto measure = [&](const char* surface) {
        for (unsigned i = 0; i < 12; ++i) step();
        observer.Poses = 0;
        Samples samples{};
        for (auto& sample : samples)
            for (unsigned i = 0; i < 12; ++i) sample += step() / 12;
        Check(observer.Poses == count * samples.size() * 12, "Lost or duplicated transform notifications");
        std::cout << "moving_contacts=" << count << " surface=" << surface << " fixed_ms=" << Median(samples)
                  << " z=" << movers.front()->GetGameObject()->GetTransform()->GetLocalPosition().Z
                  << " poses=" << observer.Poses << '\n';
    };
    measure("box");
    // Both sides must observe Stay on an existing pair without another Enter.
    auto* first = movers.front()->GetGameObject();
    auto* capsule = first->GetComponent<ICapsuleColliderComponent>();
    unsigned groundCalls = 0, bodyCalls = 0, lateCalls = 0;
    std::uint64_t late = 0;
    bool wrong = false;
    const auto onGround = ground->RegisterCollisionStay([&](const CollisionEvent& hit) {
        ++groundCalls;
        if (groundCalls == 1)
            late = ground->RegisterCollisionStay([&](const CollisionEvent&) { ++lateCalls; });
        wrong |= hit.Self.ObjectID != floor->GetInstanceID() || hit.RelativeVelocity.Z >= 0;
    });
    const auto onBody = capsule->RegisterCollisionStay([&](const CollisionEvent& hit) {
        ++bodyCalls;
        wrong |= hit.Other.ObjectID != floor->GetInstanceID() || hit.RelativeVelocity.Z <= 0;
    });
    step();
    Check(!wrong && groundCalls == count && lateCalls == count - 1 && bodyCalls == 1,
          "Missing or invalid ongoing contacts");
    Check(ground->UnregisterCollisionStay(onGround) && ground->UnregisterCollisionStay(late) &&
          capsule->UnregisterCollisionStay(onBody),
          "Cannot unsubscribe ongoing contacts");
    step();
    Check(groundCalls == count && lateCalls == count - 1 && bodyCalls == 1,
          "Removed listener received another contact");
    ContactTile tile;
    Check(scene->DestroyGameObject(floor), "Cannot remove floor");
    runtime.SetResourceProvider(&tile);
    for (unsigned z = 0; z < 7; ++z)
        for (unsigned x = 0; x < 7; ++x) {
            auto* node = scene->CreateGameObject("Tile");
            Check(node, "Cannot create floor tile");
            node->GetTransform()->SetLocalPosition({291. + 10*x, 0, 361. + 10*z});
            auto* mesh = node->AddComponent<IMeshColliderComponent>();
            Check(mesh && mesh->SetShape({tile.Id, false}), "Cannot create tile collider");
        }
    measure("mesh");
    for (unsigned i = 0; i < count; ++i) {
        auto* object = movers[i]->GetGameObject();
        const auto position = object->GetTransform()->GetLocalPosition();
        Check(std::abs(position.Y - 1) < .1 && position.Z > 376. + 2 * (i / 20), "Invalid capsule motion");
        runtime.UnregisterObjectPropertyObserver(object->GetInstanceID(), &observer);
    }
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene) && runtime.SetProjectSettings(saved, error), error);
    runtime.SetResourceProvider(nullptr);
}

void CheckLeafCost(IGRuntime& runtime) {
    std::string error;
    auto* scene = runtime.CreateScene("Transform tree");
    Check(scene && runtime.BeginExecution(error) && runtime.BeginConstruction(error), error);
    constexpr std::size_t count = 100000;
    std::vector<IGameObject*> nodes;
    nodes.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto* node = scene->CreateGameObject("Node", i ? nodes[(i - 1) / 64] : scene);
        Check(node, "Cannot create Transform tree");
        nodes.push_back(node);
    }
    Check(nodes[1]->AddComponent<IBoxColliderComponent>(), "Cannot add static reference collider");
    Check(runtime.EndConstruction(error), error);
    const auto sync = [&] { Check(runtime.SynchronizePhysics(error), error); };
    const auto frame = [&] {
        constexpr float dt = 1.f / 60;
        runtime.AdvanceFrame(dt, 1, dt);
        runtime.CompleteInputFrame();
        Check(runtime.EndFrame(error), error);
    };
    auto* parent = nodes.back()->Parent();
    const auto replace = [&] {
        Check(scene->DestroyGameObject(nodes.back()), "Cannot destroy Transform leaf");
        nodes.back() = scene->CreateGameObject("Replacement", parent);
        Check(nodes.back(), "Cannot replace Transform leaf");
        nodes.back()->GetTransform()->SetLocalPosition({1, 2, 3});
    };
    frame();
    Samples create{}, destroy{}, replacement{}, visual{}, visualDestroy{}, step{}, independent{}, compound{}, topology{};
    for (std::size_t i = 0; i < step.size(); ++i) {
        auto* extra = scene->CreateGameObject("Extra", parent);
        Check(extra, "Cannot add Transform leaf");
        create[i] = TimeMs(sync);
        Check(scene->DestroyGameObject(extra), "Cannot remove Transform leaf");
        destroy[i] = TimeMs(sync);
        replace();
        replacement[i] = TimeMs(sync);
        auto* display = AttachDisplay(runtime, parent);
        auto* image = display->GetChild(0);
        display->SetActive(i % 2 != 0);
        Check(image->SetLayer(i % 2 ? 0 : 1), "Cannot change image layer");
        Check(display->SetParent(i % 2 ? parent : nodes[1], false), "Cannot move display");
        visual[i] = TimeMs(sync);
        Check(scene->DestroyGameObject(display), "Cannot destroy display");
        visualDestroy[i] = TimeMs(sync);
        replace();
        step[i] = TimeMs(frame);
        auto* collider = scene->CreateGameObject("Physical", parent);
        Check(collider && collider->AddComponent<IBoxColliderComponent>() &&
              collider->AddComponent<IRigidbodyComponent>(), "Cannot add standalone collider");
        independent[i] = TimeMs(sync);
        // Adding a child shape changes the attachment and compound shape order.
        auto* child = scene->CreateGameObject("Compound shape", collider);
        Check(child && child->AddComponent<ISphereColliderComponent>(), "Cannot extend compound");
        compound[i] = TimeMs(sync);
        // Moving the whole physical hierarchy changes its ancestry and depth.
        Check(collider->SetParent(scene, false), "Cannot move control branch");
        topology[i] = TimeMs(sync);
        Check(scene->DestroyGameObject(collider), "Cannot destroy control collider");
        frame();
    }
    Check(runtime.EndExecution(error) && runtime.DestroyScene(scene), error);
    std::cout << "nodes=" << count << " median_ms create_sync=" << Median(create)
              << " destroy_sync=" << Median(destroy) << " replace_sync=" << Median(replacement)
              << " visual_sync=" << Median(visual) << " visual_destroy=" << Median(visualDestroy)
              << " replace_frame=" << Median(step)
              << " add_collider_sync=" << Median(independent)
              << " compound_sync=" << Median(compound)
              << " reparent_sync=" << Median(topology) << '\n';
    // Compare against a real topology change on the same tree and backend.
    // No absolute frame budget or assumption about processor speed.
    Check(4 * std::max({Median(create), Median(destroy), Median(replacement)}) < Median(topology),
          "Transform leaf edit costs as much as a physical topology change");
    Check(4 * std::max(Median(visual), Median(visualDestroy)) < Median(topology),
          "Display subtree edit costs as much as a physical topology change");
    Check(4 * std::max(Median(independent), Median(compound)) < Median(topology),
          "Local body or compound edit revisited the entire hierarchy");
}
}

int main(int argc, char** argv) {
    try {
        Check(argc == 3, "Pass Runtime directory and physics backend");
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime), "Cannot load Runtime");
        const std::string_view backend = argv[2];
        Check(backend == "Jolt" || backend == "PhysX", "Unexpected backend");
        auto settings = runtime->GetProjectSettings();
        settings.PhysicsBackend = backend == "Jolt" ? PhysicsBackend::Jolt : PhysicsBackend::PhysX;
        std::string error;
        Check(runtime->SetProjectSettings(settings, error), error);
        CheckTopology(*runtime);
        CheckIndependentChanges(*runtime);
        CheckPrimitiveMotion(*runtime);
        CheckMotionCommands(*runtime);
        CheckSubscriptionLifetime(*runtime);
        CheckMovingMeshIndex();
        CheckMovingMeshRetirement(*runtime);
        CheckPublicationOrder(*runtime);
        CheckMovingContacts(*runtime);
        CheckMixedTree(*runtime);
        CheckLeafCost(*runtime);
        std::cout << "PASS " << backend << " physics leaf edits and topology changes\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
