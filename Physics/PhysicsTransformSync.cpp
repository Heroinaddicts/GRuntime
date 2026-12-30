#include "Components/TransformComponent.h"
#include "GameObject.h"
#include "PhysicsConversions.h"
#include "RuntimePhysicsSystem.h"
#include "Scene.h"
#include <algorithm>
#include <cstring>

namespace GRuntime {
namespace {
Quaternion InterpolateRotation(Quaternion previous,Quaternion current,float alpha) {
    float dot=previous.X*current.X+previous.Y*current.Y+previous.Z*current.Z+previous.W*current.W;
    if(dot<0) {
        dot=-dot;
        current={-current.X,-current.Y,-current.Z,-current.W};
    }
    float left=1-alpha,right=alpha;
    if(dot<0.9995f) {
        const float angle=std::acos(std::min(dot,1.f));
        const float denominator=std::sin(angle);
        left=std::sin(left*angle)/denominator;
        right=std::sin(right*angle)/denominator;
    }
    return {left*previous.X+right*current.X,left*previous.Y+right*current.Y,
            left*previous.Z+right*current.Z,left*previous.W+right*current.W};
}
}
bool RuntimePhysicsSystem::PublishTransforms(SceneWorld &world,bool completedStep,std::string &error) {
    // Parents have already been published. No callbacks run between siblings.
    // Only build a list of the committed prefix on failure. Component eligibility
    // stays unchanged throughout this pass, including pre-initialization skips.
    const auto fail = [&](uint64_t failed, const char* reason) {
        error = std::string(reason) + " (object " + std::to_string(failed) + ", published objects=[";
        bool first = true;
        for (const auto& entry : world.DynamicBodies) {
            const auto id = entry.ID;
            if (id == failed) break;
            if (!dynamic_cast<RigidbodyComponent*>(ResolveComponent(id, entry.Record->ComponentID))) continue;
            if (!first) error += ", ";
            error += std::to_string(id);
            first = false;
        }
        error += "])";
        return false;
    };
    IGameObject *lastParent = nullptr;
    Mat4d inverse;
    for (auto &entry : world.DynamicBodies) {
        const auto id = entry.ID;
        auto &record = *entry.Record;
        record.VelocityPublished = false;
        // A body record is bound to this exact, non-reusable component ID.
        // ResolveComponent still checks pending removal and initialization.
        auto *rigid = static_cast<RigidbodyComponent *>(ResolveComponent(id, record.ComponentID));
        if (!rigid)
            continue;
        GPhysics::BodyState body;
        if (!world.Backend.GetBodyState(id, body))
            return fail(id, "Cannot read the physics body state for publication");
        auto *object = rigid->GetGameObject();
        auto *transform = static_cast<TransformComponent *>(object->GetTransform());
        // Direct children of the immutable scene root have no moving parent.
        // All local pose changes (including clears and animation) invalidate
        // this result via InvalidateTransform. Still read state, velocities,
        // sleep and interpolation samples on every publication.
        const bool root = entry.Depth == 1 && world.SnapshotRevision == world.Revision &&
                          !transform->IsAnimationDriven();
        const bool sameBasis = root && record.RootPoseValid &&
            std::memcmp(&entry.LastRootPose.Rotation, &body.Transform.Rotation, sizeof(body.Transform.Rotation)) == 0;
        if (!sameBasis || std::memcmp(&entry.LastRootPose.Position, &body.Transform.Position,
                                      sizeof(body.Transform.Position)) != 0) {
            const auto position = body.Transform.Position;
            Mat4d local;
            if (sameBasis && RuntimeMath::IsFinite(RuntimePoint(position))) {
                // Scale lives on the record. The previously published linear
                // columns are exact, even with reflection or signed zeroes.
                local = record.LastWorld;
                local(0, 3) = position.X;
                local(1, 3) = position.Y;
                local(2, 3) = position.Z;
            } else {
                local = RuntimeMath::ComposeTRSd({position.X,position.Y,position.Z},
                                               RuntimeRotation(body.Transform.Rotation), record.WorldScale);
            }
            if (!root) {
                if (auto *parent = object->Parent(); parent && parent->Parent()) {
                    if (parent != lastParent && !RuntimeMath::TryInverseAffine(parent->GetTransform()->GetWorldMatrix(), inverse))
                        return fail(id, "Cannot publish physics pose through a singular parent transform");
                    lastParent = parent;
                    local = inverse * local;
                }
            }
            if (!transform->SetPhysicsPose(local, rigid->Settings.MotionType == PhysicsMotionType::Dynamic))
                return fail(id, "Physics result cannot be represented by this node's local TRS");
            const auto worldMatrix = root ? local : transform->GetWorldMatrix();
            if (!sameBasis && record.LocalPrimitives && !PhysicsSameBasis(record.LastWorld, worldMatrix))
                record.LocalPrimitives = false;
            record.LastWorld = worldMatrix;
            record.TransformRevision = transform->GetAuthoringRevision();
            record.RootPoseValid = root;
            if (root) entry.LastRootPose = body.Transform;
        }
        rigid->LinearVelocity = RuntimeVector(body.LinearVelocity);
        rigid->AngularVelocity = RuntimeVector(body.AngularVelocity);
        rigid->Sleeping = !body.Active;
        record.VelocityPublished = true;
        if(rigid->Settings.Interpolate) {
            auto& samples=record.Samples ? *record.Samples : world.Presentation.at(id);
            if(completedStep||!samples.Initialized) {
                samples.Previous=samples.Initialized?samples.Current:body.Transform;
                samples.Current=body.Transform;
                samples.Initialized=true;
                samples.TransformRevision=record.TransformRevision;
            }
        }
    }
    return true;
}
void RuntimePhysicsSystem::PublishPresentation(float alpha,bool collapseHistory) {
    if (_Stopped.SceneID) {
        alpha = 1.f;
        collapseHistory = true;
    }
    for(const auto& [sceneID,world]:_Worlds) {
        if(!world)continue;
        for(auto& [id,samples]:world->Presentation) {
            const auto* node=_Runtime.Find(id);
            if(!_Runtime.IsInScene(node)||node->SceneOwner->GetInstanceID()!=sceneID)continue;
            auto* transform=static_cast<TransformComponent*>(node->Object->GetTransform());
            auto* rigid=static_cast<RigidbodyComponent*>(node->Object->GetComponent<IRigidbodyComponent>());
            if(collapseHistory)samples.Previous=samples.Current;
            if(!samples.Initialized||alpha>=1.f||samples.Previous==samples.Current||
               !node->IsActiveInHierarchy()||transform->IsAnimationDriven()||
               !rigid||!rigid->IsEnabled()||!rigid->GetInterpolate()||rigid->HasTeleport||
               samples.ConfigurationRevision!=rigid->Revision||
               samples.TransformRevision!=transform->GetAuthoringRevision()) {
                transform->SetPresentationPhysicsPose(nullptr);
                continue;
            }
            const auto& a=samples.Previous.Position;
            const auto& b=samples.Current.Position;
            const Vector3d position{std::lerp(a.X,b.X,alpha),std::lerp(a.Y,b.Y,alpha),std::lerp(a.Z,b.Z,alpha)};
            const auto rotation=InterpolateRotation(RuntimeRotation(samples.Previous.Rotation),RuntimeRotation(samples.Current.Rotation),alpha);
            const auto matrix=RuntimeMath::ComposeTRSd(position,rotation,world->Bodies.at(id).WorldScale);
            transform->SetPresentationPhysicsPose(&matrix,rotation);
        }
    }
}
void RuntimePhysicsSystem::ResetPresentation(uint64_t scene,const GameObjectState* subtree) {
    const auto found=_Worlds.find(scene);
    if(found==_Worlds.end()||!found->second)return;
    for(auto& [id,samples]:found->second->Presentation) {
        const auto* node=_Runtime.Find(id);
        if(!_Runtime.IsInScene(node)||node->SceneOwner->GetInstanceID()!=scene)continue;
        if(subtree) {
            const auto* ancestor=node;
            while(ancestor&&ancestor!=subtree)ancestor=ancestor->Parent;
            if(!ancestor)continue;
        }
        samples.Initialized=false;
        static_cast<TransformComponent*>(node->Object->GetTransform())->SetPresentationPhysicsPose(nullptr);
    }
}
} // namespace GRuntime
