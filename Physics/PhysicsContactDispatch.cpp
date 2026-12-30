#include "GameObject.h"
#include "PhysicsConversions.h"
#include "RuntimePhysicsSystem.h"

namespace GRuntime {
void RuntimePhysicsSystem::UpdateSubscriptionPhases(const IColliderComponent &collider, uint8_t phases) const {
    // Registration does not invalidate geometry. Update an existing binding
    // immediately, even during delivery. Attachment seeds a fresh copy on sync.
    const auto *object = collider.GetGameObject();
    const auto *scene = object->GetScene();
    if (!scene) return;
    const auto key = _ColliderKeys.find({scene->GetInstanceID(), object->GetInstanceID(), collider.GetComponentInstanceID()});
    if (key == _ColliderKeys.end()) return;
    const auto binding = _Identities.find(key->second);
    if (binding != _Identities.end()) binding->second.Phases = phases;
}
PhysicsColliderState *RuntimePhysicsSystem::ResolveCollider(const ColliderIdentity &identity) const {
    auto *component = ResolveComponent(identity.ObjectID, identity.ComponentID);
    auto *collider = dynamic_cast<PhysicsColliderState *>(component);
    auto *scene = collider ? component->GetGameObject()->GetScene() : nullptr;
    if (!scene || scene->GetInstanceID() != identity.SceneID ||
        !scene->IsSimulationEnabled() || !collider->Settings.Enabled)
        return nullptr;
    return collider;
}
void RuntimePhysicsSystem::Dispatch(const std::vector<GPhysics::Contact> &events) {
    // This scope also covers every subscriber. Destruction and reparenting are
    // committed only once the whole event batch has released its borrowed data.
    RuntimeOperation operation(_Runtime);
    for (const auto &contact : events) {
        const auto first = _Identities.find(contact.FirstCollider),
                   second = _Identities.find(contact.SecondCollider);
        if (first == _Identities.end() || second == _Identities.end())
            continue;
        const auto phase = static_cast<unsigned>(contact.State);
        const unsigned mask = 1u << (phase + (contact.Trigger ? 3 : 0));
        // Only skip a whole pair. A callback on the first side can add
        // a subscriber on the second side before its turn in this event.
        if (((first->second.Phases | second->second.Phases) & mask) == 0)
            continue;
        const ColliderIdentity identities[2] = {first->second.Identity, second->second.Identity};
        for (unsigned side = 0; side < 2; ++side) {
            auto *collider = ResolveCollider(identities[side]);
            if (!collider)
                continue;
            // Check each side at delivery time. Earlier callbacks can change
            // subscriptions or remove the other collider in the same batch.
            if (contact.Trigger) {
                if (collider->TriggerCallbacks[phase].empty())
                    continue;
                TriggerEvent event;
                event.Self = identities[side];
                event.Other = identities[1 - side];
                collider->Dispatch(phase, event);
            } else {
                if (collider->CollisionCallbacks[phase].empty())
                    continue;
                CollisionEvent event;
                event.Self = identities[side];
                event.Other = identities[1 - side];
                const Vector3 normal = RuntimeVector(contact.Normal) * (side == 0 ? -1.0f : 1.0f);
                event.Contacts.reserve(contact.Points.size());
                for (const auto &point : contact.Points)
                    event.Contacts.push_back({RuntimePoint(point), normal, -contact.Penetration});
                auto *selfBody = collider->ColliderInterface()->GetAttachedRigidbody();
                auto *otherCollider = ResolveCollider(identities[1 - side]);
                auto *otherBody =
                    otherCollider ? otherCollider->ColliderInterface()->GetAttachedRigidbody() : nullptr;
                event.RelativeVelocity = (selfBody ? selfBody->GetLinearVelocity() : Vector3{}) -
                                         (otherBody ? otherBody->GetLinearVelocity() : Vector3{});
                collider->Dispatch(phase, event);
            }
        }
    }
}
} // namespace GRuntime
