#include "GRuntime.h"
#include "GameObject.h"
#include "Components/MeshRendererComponent.h"
#include <limits>

namespace GRuntime {
void Runtime::RegisterAnimationComponent(std::uint64_t objectID,const IComponent* component) {
    // The animation phase evaluates Animators. Skin renderers publish or read
    // palettes during their respective script and render work.
    if(component->GetComponentType()==typeid(IAnimatorComponent))
        ++_AnimationObjects[objectID];
}
void Runtime::UnregisterAnimationComponent(std::uint64_t objectID,const IComponent* component) {
    const auto& type=component->GetComponentType();
    if (_Deformations && !_ShuttingDown) {
        if (type==typeid(IMeshRendererComponent)) {
            const auto* renderer=dynamic_cast<const MeshRendererComponent*>(component);
            ForgetMeshLinks(objectID,renderer ? renderer->_Surface.get() : nullptr);
        } else if (type==typeid(IMeshComponent)) {
            auto* node=Find(objectID);
            if (node && !node->Destroying) {
                auto* renderer=dynamic_cast<MeshRendererComponent*>(node->Object->GetComponent<IMeshRendererComponent>());
                if (renderer && (renderer->_Surface || _Deformations->Drivers.contains(objectID) ||
                                 _Deformations->Followers.contains(objectID))) renderer->OnMeshChanged();
            }
        } else if (type==typeid(IAnimatorComponent)) ForgetDriverAnimator(objectID);
    }
    if(type==typeid(ISkinnedMeshRendererComponent))
        SetSkinAnimatorReference(objectID,static_cast<const ISkinnedMeshRendererComponent*>(component)->GetAnimatorObjectID(),0);
    if(type!=typeid(IAnimatorComponent))return;
    SetAnimationBindingOwners(objectID,static_cast<const IAnimatorComponent*>(component)->GetNodeBindings(),{});
    const auto found=_AnimationObjects.find(objectID);if(found==_AnimationObjects.end())return;
    if(found->second>1)--found->second;else _AnimationObjects.erase(found);
}

void Runtime::RegisterComponentTick(std::uint64_t objectID,std::uint8_t mask) {
    if(!mask)return;
    auto& counts=_TickObjects[objectID];
    if(mask&1)++counts.Variable;
    if(mask&2)++counts.Fixed;
    if(mask&EarlyTick)++counts.Early;
    if(mask&LateTick)++counts.Late;
}
void Runtime::UnregisterComponentTick(std::uint64_t objectID,std::uint8_t mask) {
    if(!mask)return;
    const auto found=_TickObjects.find(objectID);if(found==_TickObjects.end())return;
    auto& counts=found->second;
    if((mask&1)&&counts.Variable)--counts.Variable;
    if((mask&2)&&counts.Fixed)--counts.Fixed;
    if((mask&EarlyTick)&&counts.Early)--counts.Early;
    if((mask&LateTick)&&counts.Late)--counts.Late;
    if(!counts.Variable&&!counts.Fixed&&!counts.Early&&!counts.Late)_TickObjects.erase(found);
}
void Runtime::RegisterScriptIdentity(std::uint64_t objectID,std::uint64_t instanceID) {
    _ScriptIdentities.emplace(objectID,instanceID);
}
void Runtime::UnregisterScriptIdentity(std::uint64_t objectID,std::uint64_t instanceID) {
    _ScriptIdentities.erase({objectID,instanceID});
}
std::vector<std::pair<std::uint64_t,std::uint64_t>> Runtime::SnapshotScriptIdentities() const {
    std::vector<std::pair<std::uint64_t,std::uint64_t>> result;
    result.reserve(_ScriptIdentities.size());
    for(auto current=_ScriptIdentities.begin();current!=_ScriptIdentities.end();) {
        const auto objectID=current->first;
        // Keep the existing node/component order, including explicit component
        // reordering, without searching unrelated static scene objects.
        if(auto* node=Find(objectID);node&&!IsParked(node))for(const auto& entry:node->Components)
            if(auto* script=dynamic_cast<IScriptComponent*>(entry.Pointer))
                result.emplace_back(objectID,script->GetScriptInstanceID());
        current=_ScriptIdentities.upper_bound({objectID,std::numeric_limits<std::uint64_t>::max()});
    }
    return result;
}
}
