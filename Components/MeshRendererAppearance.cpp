#include "RendererAppearance.h"
#include "Api/RuntimeMaterialOverrides.h"
#include "Api/RuntimeRenderChanges.h"
#include "ComponentFactory.h"
#include "GameObject.h"
#include "Scene.h"
#include <algorithm>
#include <cmath>

namespace GRuntime {
namespace {
GameObjectState* LiveOwner(IGameObject* owner) {
    const auto* access=dynamic_cast<const ObjectAccess*>(owner);
    if (!access) return nullptr;
    auto& state=access->State();
    return state.Owner.IsOwnerThread() && state.Owner.IsUsable(&state) ? &state : nullptr;
}
bool SameDefaults(const RendererDefaults& a,const RendererDefaults& b) {
    return a.Weights==b.Weights && std::equal(a.Materials.begin(),a.Materials.end(),
        b.Materials.begin(),b.Materials.end(),[](const auto& x,const auto& y) {
            return x.Slot==y.Slot && x.Name==y.Name && SameMaterialValue(x.Value,y.Value);
        });
}
}

RendererAppearance* MeshRendererComponent::AccessAppearance(bool layout) const {
    auto* owner=LiveOwner(_GameObject);
    if (!owner || _EvaluatingMorphDrivers) return nullptr;
    if (!_Appearance) _Appearance=std::make_unique<RendererAppearance>();
    auto& state=*_Appearance;
    state.Error.clear();
    if (layout) {
        const auto* mesh=_GameObject->GetComponent<IMeshComponent>();
        if (!mesh) {state.Error="Missing Mesh component";return nullptr;}
        auto& resources=owner->Owner.AppearanceCache();
        const auto oldLayout=state.Layout;
        if (!state.BindMesh(resources,mesh->GetMesh(),true)) return nullptr;
        if (oldLayout && state.Layout!=oldLayout) state.Compose();
    }
    return &state;
}
std::span<const MorphChannelInfo> MeshRendererComponent::GetMorphLayout() const {
    if (auto* state=AccessAppearance(true)) return state->Mesh->Channels;
    return {};
}
bool MeshRendererComponent::ResolveMorph(MorphChannelID id,MorphHandle& out) const {
    auto* state=AccessAppearance(true);
    if (!state) return false;
    if (!state->Channel(id)) {state->Error="Unknown morph channel "+std::to_string(id);return false;}
    out={id,GetComponentInstanceID(),state->Layout};
    return true;
}
bool MeshRendererComponent::ReadMorphWeight(MorphHandle handle,MorphSource source,float& out) const {
    auto* state=AccessAppearance(true);
    if (!state) return false;
    const auto* channel=state->Channel(handle.ID);
    if (handle.Owner!=GetComponentInstanceID() || handle.Layout!=state->Layout || !channel) {
        state->Error="StaleHandle: morph "+std::to_string(handle.ID);return false;
    }
    if (source!=MorphSource::Base && source!=MorphSource::LiveDelta && source!=MorphSource::Evaluated) {
        state->Error="Invalid morph source";return false;
    }
    out=state->Weight(*channel,source);
    return true;
}
void MeshRendererComponent::PublishAppearance(bool authored) {
    const bool changed=_Appearance->Compose();
    if (authored) NotifyComponentChanged(_GameObject,this,true);
    else if (changed) {
        // A transient expression or material write must not dirty the scene
        // document or enqueue an editor property event on every sample.
        if (auto* owner=LiveOwner(_GameObject);owner && owner->SceneOwner)
            owner->SceneOwner->InvalidateRenderSnapshot(owner->ID,RenderObjectChangeKind::Renderer);
    }
}
bool MeshRendererComponent::ApplyMorphWeights(MorphLayer layer,std::span<const MorphWrite> writes) {
    auto* state=AccessAppearance(true);
    if (!state) return false;
    if (layer!=MorphLayer::Base && layer!=MorphLayer::LiveDelta) {state->Error="Invalid morph layer";return false;}
    for (auto it=writes.begin();it!=writes.end();++it) {
        const auto& handle=it->Handle;
        if (handle.Owner!=GetComponentInstanceID() || handle.Layout!=state->Layout || !state->Channel(handle.ID)) {
            state->Error="StaleHandle: morph "+std::to_string(handle.ID);return false;
        }
        if (!std::isfinite(it->Value) || std::any_of(writes.begin(),it,[&](const auto& w){return w.Handle.ID==handle.ID;})) {
            state->Error="Invalid value or duplicate morph "+std::to_string(handle.ID);return false;
        }
    }
    auto& inputs=layer==MorphLayer::Base?state->Base:state->Live;
    bool changed=false;
    for (const auto& write : writes) {
        auto it=std::find_if(inputs.begin(),inputs.end(),[&](const auto& input){return input.ID==write.Handle.ID;});
        if (it==inputs.end()) inputs.push_back({write.Handle.ID,write.Value});
        else if (it->Value!=write.Value) it->Value=write.Value;
        else continue;
        changed=true;
    }
    if (changed) PublishAppearance();
    return true;
}
bool MeshRendererComponent::ClearMorphWeights(MorphLayer layer) {
    if (!LiveOwner(_GameObject)) return false;
    if (layer!=MorphLayer::Base && layer!=MorphLayer::LiveDelta) return false;
    if (!_Appearance) return true;
    auto& inputs=layer==MorphLayer::Base?_Appearance->Base:_Appearance->Live;
    _Appearance->Error.clear();
    if (!inputs.empty()) {inputs.clear();PublishAppearance();}
    return true;
}

bool MeshRendererComponent::ApplyMaterialOverrides(std::span<const MaterialOverride> writes) {
    auto* state=AccessAppearance(false);
    if (!state) return false;
    auto& resources=LiveOwner(_GameObject)->Owner.AppearanceCache();
    if (!state->CheckMaterials(resources,_Materials,writes)) {state->PruneBindings();return false;}
    bool changed=false;
    for (const auto& write : writes) {
        auto& values=state->Overrides;
        const auto it=std::find_if(values.begin(),values.end(),[&](const auto& input){
            return input.Slot==write.Slot && input.Name==write.Name;
        });
        if (it==values.end()) values.push_back(write);
        else if (!SameMaterialValue(it->Value,write.Value)) it->Value=write.Value;
        else continue;
        changed=true;
    }
    if (changed) {state->PruneBindings();PublishAppearance();}
    return true;
}
bool MeshRendererComponent::ClearMaterialOverrides(std::uint32_t slot,std::string_view name) {
    if (!LiveOwner(_GameObject) || slot>=_Materials.size()) return false;
    if (!_Appearance) return true;
    _Appearance->Error.clear();
    const auto count=std::erase_if(_Appearance->Overrides,[&](const auto& v){
        return v.Slot==slot && (name.empty() || v.Name==name);
    });
    if (count) {_Appearance->PruneBindings();PublishAppearance();}
    return true;
}
RendererDefaults MeshRendererComponent::GetAppearanceDefaults() const {
    return _Appearance ? _Appearance->Defaults : RendererDefaults{};
}
bool MeshRendererComponent::SetAppearanceDefaults(const RendererDefaults& input) {
    if (!_Appearance && input.Materials.empty() && input.Weights.empty()) return LiveOwner(_GameObject)!=nullptr;
    // Authoring documents also load in logic-only worlds. Check the complete
    // value structure here; resource-dependent checks run on first use.
    auto* state=AccessAppearance(false);
    if (!state) return false;
    for (auto it=input.Weights.begin();it!=input.Weights.end();++it) {
        if (!it->ID || !std::isfinite(it->Value) ||
            std::any_of(input.Weights.begin(),it,[&](const auto& v){return v.ID==it->ID;})) {
            state->Error="Invalid author morph channel "+std::to_string(it->ID);return false;
        }
    }
    if (state->Mesh && !state->CheckWeights(input.Weights)) return false;
    for (auto it=input.Materials.begin();it!=input.Materials.end();++it) {
        if (it->Slot>=_Materials.size() || it->Name.empty() || !IsValidMaterialValue(it->Value) ||
            std::any_of(input.Materials.begin(),it,[&](const auto& v){return v.Slot==it->Slot && v.Name==it->Name;})) {
            state->Error="Invalid author material property "+it->Name;return false;
        }
    }
    if (!SameDefaults(input,state->Defaults)) {
        state->Defaults=input;
        state->PruneBindings();
        PublishAppearance(true);
    }
    return true;
}
const RendererAppearanceSnapshot* MeshRendererComponent::GetAppearanceSnapshot() const {
    if (!_Appearance || (_Appearance->Snapshot.Weights.empty() && _Appearance->Snapshot.Materials.empty())) return nullptr;
    return &_Appearance->Snapshot;
}
std::string MeshRendererComponent::GetAppearanceError() const {
    if (!LiveOwner(_GameObject)) return "A live renderer on the Runtime owner thread is required";
    return _Appearance?_Appearance->Error:std::string{};
}
void MeshRendererComponent::MaterialBindingChanged(std::size_t slot) {
    if (!_Appearance) return;
    auto changed=[slot](const MaterialOverride& value){return value.Slot==slot;};
    std::erase_if(_Appearance->Defaults.Materials,changed);
    std::erase_if(_Appearance->Overrides,changed);
    _Appearance->PruneBindings();
    _Appearance->Compose();
}
void MeshRendererComponent::OnMeshChanged() {
    ClearMeshDependencies();
    if (!_Appearance) return;
    _Appearance->InvalidateMesh();
    _Appearance->Compose();
}
const MorphDriverSet* MeshRendererComponent::GetMorphDrivers() const {
    return LiveOwner(_GameObject) && _Appearance ? _Appearance->Drivers.get() : nullptr;
}
bool MeshRendererComponent::SetMorphDrivers(const MorphDriverSet* drivers,std::string& error) {
    auto* owner=LiveOwner(_GameObject);
    if (!owner || !owner->Owner.IsInScene(owner)) {error="Morph drivers require a live renderer on the owner thread";return false;}
    if (_EvaluatingMorphDrivers) {error="Cannot replace morph drivers during evaluation";return false;}
    RuntimeOperation operation(owner->Owner);
    RenderChangeSet changes;
    auto& part=changes.Parts.emplace_back();
    part.ObjectID=owner->ID;
    part.Drivers=drivers?*drivers:MorphDriverSet{};
    return owner->SceneOwner->ApplyRenderChanges(changes,error);
}
bool MeshRendererComponent::SetMorphDriverParameter(std::uint64_t id,float value) {
    auto* owner=LiveOwner(_GameObject);
    if (!owner || _EvaluatingMorphDrivers || owner->Owner._ApplyingRenderChanges) return false;
    auto* state=AccessAppearance(false);
    if (!state) return false;
    if (std::isfinite(value)) for (auto& parameter : state->DriverParameters)
        if (parameter.ID==id) {parameter.Value=value;return true;}
    state->Error="Unknown morph driver parameter or non-finite value for "+std::to_string(id);
    return false;
}
bool MeshRendererComponent::EvaluateMorphDrivers(std::string& error) {
    error.clear();
    auto* owner=LiveOwner(_GameObject);
    if (!owner || !owner->Owner.IsInScene(owner)) {error="Morph drivers require a live renderer on the owner thread";return false;}
    if (_EvaluatingMorphDrivers || owner->Owner._ApplyingRenderChanges) {error="Recursive morph driver evaluation";return false;}
    if (!_Appearance || !_Appearance->Drivers) return true;
    RuntimeOperation operation(owner->Owner);
    struct Evaluation {
        bool& Active;
        explicit Evaluation(bool& active) : Active(active) {Active=true;}
        ~Evaluation() {Active=false;}
    } evaluating(_EvaluatingMorphDrivers);
    auto& state=*_Appearance;
    state.Error.clear();
    try {
        const auto* mesh=_GameObject->GetComponent<IMeshComponent>();
        if (!mesh) {state.Error=error="Missing Mesh component";return false;}
        auto& resources=owner->Owner.AppearanceCache();
        // A reimport may change defaults or limits even with identical IDs.
        // Publish the new layout and its corrections together, never compose
        // old outputs against new defaults when a live input fails.
        std::unique_ptr<RendererAppearance> rebound;
        if (!state.MatchesMesh(resources,mesh->GetMesh())) {
            rebound=std::make_unique<RendererAppearance>(state);
            if (!rebound->BindMesh(resources,mesh->GetMesh(),true)) {
                state.Error=error=rebound->Error;return false;
            }
        }
        if (!state.Drivers || !owner->Owner.IsInScene(owner)) {
            error="Morph driver target changed during evaluation";
        } else {
            auto& target=rebound?*rebound:state;
            bool changed=false;
            if (target.EvaluateDrivers(owner->Owner,*owner->SceneOwner,error,&changed)) {
                if (rebound) state=std::move(*rebound);
                if (rebound || changed) PublishAppearance();
                return true;
            }
        }
    } catch (const std::exception& e) {
        error=std::string("Morph driver evaluation failed: ")+e.what();
    }
    if (_Appearance) _Appearance->Error=error;
    return false;
}
bool MeshRendererComponent::ValidateMorphAnimation(std::uint64_t animator,std::span<const MorphAnimationValue> writes,std::string& error) {
    error.clear();
    if (!animator) {error="Animation requires a live component identity";return false;}
    if (writes.empty()) return LiveOwner(_GameObject)!=nullptr;
    auto* state=AccessAppearance(true);
    if (!state) {error=GetAppearanceError();return false;}
    for (auto it=writes.begin();it!=writes.end();++it) {
        if (!state->Channel(it->Channel) || !std::isfinite(it->BaseFactor) || !std::isfinite(it->Offset) ||
            std::any_of(writes.begin(),it,[&](const auto& other){return it->Channel==other.Channel;})) {
            error="Invalid morph animation output "+std::to_string(it->Channel);return false;
        }
        for (const auto& active : state->Animation) if (active.Animator!=animator && active.Operation.Channel==it->Channel) {
            error="Morph channel is already driven by another Animator: "+std::to_string(it->Channel);return false;
        }
    }
    return true;
}
void MeshRendererComponent::CommitMorphAnimation(std::uint64_t animator,std::span<const MorphAnimationValue> writes) {
    if (!_Appearance) return;
    auto& animation=_Appearance->Animation;
    std::size_t identical=0;
    for (const auto& value : animation) if (value.Animator==animator) {
        if (identical>=writes.size() || value.Operation!=writes[identical]) {identical=writes.size()+1;break;}
        ++identical;
    }
    if (identical==writes.size()) return;
    std::erase_if(animation,[&](const auto& value){return value.Animator==animator;});
    for (const auto& value : writes) animation.push_back({animator,value});
    PublishAppearance();
}
void MeshRendererComponent::ClearMorphAnimation(std::uint64_t animator) {
    CommitMorphAnimation(animator,{});
}
}
