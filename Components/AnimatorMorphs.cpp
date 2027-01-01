#include "AnimatorComponent.h"
#include "ComponentFactory.h"
#include "GameObject.h"
#include "Animation/AnimationSampling.h"
#include <algorithm>
#include <cmath>
#include <string_view>
#include <tuple>

namespace GRuntime {
namespace {
using Key=std::pair<std::string_view,MorphChannelID>;
using Destination=std::pair<std::uint64_t,MorphChannelID>;

float MaskWeight(const AvatarMaskData* mask,const MorphBinding& route) {
    if(!mask)return 1;
    const auto it=std::lower_bound(mask->Morphs.begin(),mask->Morphs.end(),route,
        [](const auto& a,const auto& b){return std::tie(a.Target,a.Channel)<std::tie(b.Target,b.Channel);});
    if(it!=mask->Morphs.end()&&it->Channel==route.Channel&&it->Target==route.Target)return it->Weight;
    return mask->DefaultMorphWeight;
}

std::vector<AnimationNodeBinding> Targets(std::span<const MorphBinding> bindings) {
    std::vector<AnimationNodeBinding> ids;
    ids.reserve(bindings.size());
    for(const auto& binding:bindings)if(binding.ObjectID)ids.push_back({{},binding.ObjectID});
    return ids;
}
}

bool AnimatorComponent::ValidateLayerClips(const AnimatorLayer& definition,std::span<const MorphBinding> bindings) {
    // A graph without a rig must be safe even at unselected blend thresholds
    // and after a synchronized override. Ordinary skeletal graphs keep lazy loading.
    const bool noRig=_Skeleton.Guid.empty();
    if(!noRig) {
        if(bindings.size()<2)return true;
        std::set<Destination> unique;
        bool shared=false;
        for(const auto& route:bindings)
            if(route.ObjectID&&!unique.emplace(route.ObjectID,route.OutputChannel).second){shared=true;break;}
        if(!shared)return true;
    }
    if(noRig&&definition.IKPass){_Error="Animator IK requires a Skeleton";return false;}
    std::set<Key> channels;
    auto validate=[&](const ResourceReference& ref) {
        const auto* clip=Owner().GetAnimationResources().Clip(ref,_Error);
        if(!clip)return false;
        if(noRig&&!clip->Tracks.empty()){_Error="Animator skeletal motion requires a Skeleton: "+definition.Name;return false;}
        for(const auto& track:clip->MorphTracks)channels.emplace(track.Target,track.Channel);
        return true;
    };
    for(const auto& state:definition.States) {
        if(state.BlendParameter.empty()){if(!validate(state.Clip))return false;}
        else for(const auto& motion:state.Motions)if(!validate(motion.Clip))return false;
    }
    std::set<Destination> outputs;
    for(const auto& route:bindings)
        if(route.ObjectID&&channels.contains({route.Target,route.Channel})&&
           !outputs.emplace(route.ObjectID,route.OutputChannel).second) {
            _Error="Multiple morph tracks write the same output in layer "+definition.Name;return false;
        }
    return true;
}

MeshRendererComponent* AnimatorComponent::MorphRenderer(std::uint64_t id) const {
    auto* node=Owner().Find(id);
    if(!Owner().IsUsable(node)||node->GetScene()!=_GameObject->GetScene())return nullptr;
    return dynamic_cast<MeshRendererComponent*>(node->Object->GetComponent<IMeshRendererComponent>());
}

AnimatorMorphLayout AnimatorComponent::CaptureMorphLayout() const {
    AnimatorMorphLayout result;
    result.BindingRevision=_MorphRevision;
    result.Outputs.reserve(_MorphBindings.size());
    for(const auto& route:_MorphBindings) {
        MorphHandle handle{};
        if(auto* renderer=MorphRenderer(route.ObjectID))renderer->ResolveMorph(route.OutputChannel,handle);
        result.Outputs.push_back({handle.Owner,handle.Layout});
    }
    return result;
}

bool AnimatorComponent::BuildMorphBatch(std::span<const MorphBinding> bindings,const MorphPose* direct,
                                       MorphBatch& batch,bool controller) {
    batch.Layout.BindingRevision=_MorphRevision;
    if(bindings.empty())return true;
    std::map<std::uint64_t,std::size_t> groups;
    std::map<Destination,std::size_t> channels;
    const bool captureLayout=direct!=nullptr;
    if(captureLayout)batch.Layout.Outputs.reserve(bindings.size());
    std::vector<MeshRendererComponent*> resolved;
    resolved.reserve(bindings.size());
    for(const auto& route:bindings) {
        auto* renderer=MorphRenderer(route.ObjectID);
        MorphHandle handle{};
        if(!renderer||!renderer->ResolveMorph(route.OutputChannel,handle)) {
            if(!route.Optional) {
                _Error="Animator morph output missing: "+route.Target+" on object "+
                    std::to_string(route.ObjectID)+", channel "+std::to_string(route.OutputChannel);
                return false;
            }
            renderer=nullptr;handle={};
        }
        resolved.push_back(renderer);
        if(captureLayout)batch.Layout.Outputs.push_back({handle.Owner,handle.Layout});
    }
    auto compose=[&](const MorphPose& pose,float weight,const AvatarMaskData* mask) {
        if(pose.empty()||weight==0)return true;
        std::map<Key,const AnimatorMorphContribution*> authored;
        for(const auto& value:pose)authored.emplace(Key{value.Target,value.Channel},&value);
        std::set<Destination> written;
        for(std::size_t i=0;i<bindings.size();++i) {
            const auto& route=bindings[i];
            const auto found=authored.find({route.Target,route.Channel});
            if(found==authored.end()||!resolved[i])continue;
            const auto& input=*found->second;
            const Destination key{route.ObjectID,route.OutputChannel};
            if(!written.insert(key).second){_Error="Duplicate Animator morph output in a single layer";return false;}
            const double alpha=double(weight)*MaskWeight(mask,route);
            if(alpha==0)continue;
            const auto [group,added]=groups.emplace(route.ObjectID,batch.Outputs.size());
            if(added)batch.Outputs.push_back({route.ObjectID,resolved[i],{}});
            auto& values=batch.Outputs[group->second].Values;
            const auto [slot,created]=channels.emplace(key,values.size());
            if(created)values.push_back({route.OutputChannel,1,0});
            auto& output=values[slot->second];
            AnimationSampling::AccumulateMorph(input,route,alpha,output.BaseFactor,output.Offset);
            if(!std::isfinite(output.Offset)){_Error="Animator morph output is not finite";return false;}
        }
        return true;
    };
    if(controller)for(const auto& layer:_Layers)if(!compose(layer.Morphs,layer.Weight,layer.Mask))return false;
    if(direct&&!compose(*direct,1,nullptr))return false;
    for(auto& group:batch.Outputs) {
        std::sort(group.Values.begin(),group.Values.end(),[](const auto& a,const auto& b){return a.Channel<b.Channel;});
        // A component serial is local to its GameObject. The Animator is
        // unique on that object, just like the owner of its evaluated bones.
        if(!group.Renderer->ValidateMorphAnimation(_GameObject->GetInstanceID(),group.Values,_Error))return false;
    }
    return true;
}

void AnimatorComponent::CommitMorphs(MorphBatch& batch) {
    const auto owner=_GameObject->GetInstanceID();
    for(auto id:_MorphApplied)
        if(std::none_of(batch.Outputs.begin(),batch.Outputs.end(),[&](const auto& out){return out.ObjectID==id;}))
            if(auto* renderer=MorphRenderer(id))renderer->ClearMorphAnimation(owner);
    _MorphApplied.clear();
    for(auto& out:batch.Outputs) {
        out.Renderer->CommitMorphAnimation(owner,out.Values);
        _MorphApplied.push_back(out.ObjectID);
    }
}
void AnimatorComponent::ClearMorphs() {
    for(auto id:_MorphApplied)
        if(auto* renderer=MorphRenderer(id))renderer->ClearMorphAnimation(_GameObject->GetInstanceID());
    _MorphApplied.clear();
    _ClipMorphs.clear();
    _MorphPreview=false;
}
void AnimatorComponent::UnregisterMorphBindings() {
    if(!_MorphBindings.empty())Owner().SetAnimationBindingOwners(_GameObject->GetInstanceID(),Targets(_MorphBindings),{});
}

bool AnimatorComponent::PrepareMorphReplacement(std::span<const MorphBinding> bindings,MorphBatch& batch) {
    if(!Owner().IsOwnerThread()||_DispatchIK||Owner().IsDispatchingAnimatorOperation()||bindings.size()>100000) {
        _Error="Invalid Animator morph binding update";return false;
    }
    std::set<std::tuple<std::string_view,MorphChannelID,std::uint64_t,MorphChannelID>> unique;
    for(const auto& route:bindings) {
        if(route.Target.empty()||route.Target.find('\0')!=std::string::npos||!route.Channel||!route.OutputChannel||
           !std::isfinite(route.Scale)||!std::isfinite(route.Bias)||(!route.ObjectID&&!route.Optional)||
           !unique.emplace(route.Target,route.Channel,route.ObjectID,route.OutputChannel).second) {
            _Error="Invalid or duplicate Animator morph binding";return false;
        }
        if(route.ObjectID) {
            const auto* node=Owner().Find(route.ObjectID);
            if(!Owner().IsUsable(node)||node->GetScene()!=_GameObject->GetScene()||node->Object==node->GetScene()) {
                _Error="Animator morph binding requires a live object in the same scene";return false;
            }
        }
    }
    if(_ControllerData&&_Generation==Owner().GetAnimationResources().GetGeneration()) {
        for(const auto& layer:_ControllerData->Layers)if(!ValidateLayerClips(layer,bindings))return false;
    } else if(_ControllerPublished&&(!_ClipPlayback.Active||_ClipMorphs.empty())) {
        _Error="Animator resources changed during morph rebinding";return false;
    }
    const auto* preview=_ClipPlayback.Active&&!_ClipMorphs.empty()?&_ClipMorphs:nullptr;
    return BuildMorphBatch(bindings,preview,batch,_ControllerPublished&&!preview);
}

bool AnimatorComponent::ValidateMorphBindings(std::span<const MorphBinding> bindings) {
    MorphBatch batch;
    if(!PrepareMorphReplacement(bindings,batch))return false;
    _Error.clear();return true;
}

bool AnimatorComponent::SetMorphBindings(std::span<const MorphBinding> bindings) {
    MorphBatch batch;
    if(!PrepareMorphReplacement(bindings,batch))return false;
    const bool changed=!std::equal(bindings.begin(),bindings.end(),_MorphBindings.begin(),_MorphBindings.end());
    if(changed) {
        std::vector<MorphBinding> copy(bindings.begin(),bindings.end());
        std::set<std::uint64_t> ids;
        for(const auto& binding:_Bindings)if(binding.ObjectID)ids.insert(binding.ObjectID);
        for(const auto& binding:bindings)if(binding.ObjectID)ids.insert(binding.ObjectID);
        Owner().SetAnimationBindingOwners(_GameObject->GetInstanceID(),Targets(_MorphBindings),ids);
        _MorphBindings.swap(copy);
        ++_MorphRevision;
    }
    batch.Layout.BindingRevision=_MorphRevision;
    if(_ClipPlayback.Active&&!_ClipMorphs.empty())_ClipPlayback.MorphLayout=std::move(batch.Layout);
    CommitMorphs(batch);
    _Error.clear();
    if(changed)NotifyComponentChanged(_GameObject,this);
    return true;
}

}
