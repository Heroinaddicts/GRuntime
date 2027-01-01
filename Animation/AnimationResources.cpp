#include "AnimationResources.h"
#include "AnimationSampling.h"
#include "Api/HumanoidValidation.h"
#include <algorithm>
#include <cmath>
#include <set>
#include <string_view>
#include <tuple>
namespace GRuntime {
void AnimationResources::SetProvider(IRuntimeResourceProvider* provider){if(_Provider==provider)return;_Provider=provider;_Revision=provider?provider->GetRevision():0;_TrackNodes.clear();_HumanLayouts.clear();_CachedRevisions.clear();_Skeletons.clear();_Clips.clear();_Controllers.clear();_Masks.clear();_Avatars.clear();++_Generation;}
void AnimationResources::Remember(const ResourceReference& reference) {
    _CachedRevisions[reference]=_Provider->GetResourceRevision(reference);
}
void AnimationResources::Sync(){
    const auto revision=_Provider?_Provider->GetRevision():0;
    if(revision==_Revision)return;
    _Revision=revision;
    std::set<ResourceReference,ReferenceLess> changed;
    for(auto found=_CachedRevisions.begin();found!=_CachedRevisions.end();) {
        if((_Provider?_Provider->GetResourceRevision(found->first):0)==found->second) {++found;continue;}
        // Keys point to immutable values in the maps below. Discard them
        // before any node can be erased and its address reused by a reload.
        if(changed.empty()){_TrackNodes.clear();_HumanLayouts.clear();}
        changed.insert(found->first);
        _Skeletons.erase(found->first);_Clips.erase(found->first);_Controllers.erase(found->first);_Masks.erase(found->first);_Avatars.erase(found->first);
        found=_CachedRevisions.erase(found);
    }
    if(changed.empty())return;
    // Avatar validation depends on its Skeleton's paths/reference pose even if
    // the Avatar artifact itself is unchanged. Revalidate it against the new data.
    for(auto found=_Avatars.begin();found!=_Avatars.end();) {
        if(changed.count(found->second.Skeleton)) {
            _CachedRevisions.erase(found->first);found=_Avatars.erase(found);
        } else ++found;
    }
    // Animators check this before using borrowed immutable data. Unrelated
    // resource imports retain every address and do not reset playback state.
    ++_Generation;
}
std::uint64_t AnimationResources::GetGeneration(){Sync();return _Generation;}
const AnimationResources::HumanLayout* AnimationResources::Layout(
    const SkeletonData& skeleton,const HumanoidAvatarData& avatar,std::string& error) {
    if(const auto found=_HumanLayouts.find(&avatar);found!=_HumanLayouts.end())return &found->second;
    HumanLayout layout;
    if(!HumanMath::World(skeleton,avatar.ReferencePose,layout.ReferenceWorld,error))return nullptr;
    layout.Nodes=HumanMath::Indices(skeleton,avatar);
    layout.Roles.assign(skeleton.Nodes.size(),HumanBone::Count);
    for(const auto& mapping:avatar.Bones) {
        const auto role=static_cast<unsigned>(mapping.Bone);
        layout.Axes[role]=mapping.Axis;
        layout.Roles[layout.Nodes[role]]=mapping.Bone;
    }
    return &_HumanLayouts.emplace(&avatar,std::move(layout)).first->second;
}
const std::vector<std::uint32_t>* AnimationResources::TrackNodes(
    const AnimationClipData& clip,const SkeletonData& skeleton,std::string& error) {
    auto& layouts=_TrackNodes[&skeleton];
    if(const auto it=layouts.find(&clip);it!=layouts.end())return &it->second;
    // Paths are unique and dimensions bounded at load time. Only keep the
    // compact index vector, including for sparse Clips on large skeletons.
    std::map<std::string_view,std::uint32_t> indices;
    for(std::uint32_t i=0;i<skeleton.Nodes.size();++i)indices.emplace(skeleton.Nodes[i].Path,i);
    std::vector<std::uint32_t> nodes;
    nodes.reserve(clip.Tracks.size());
    for(const auto& path:clip.Tracks) {
        const auto it=indices.find(path);
        if(it==indices.end()) {
            error="AnimationClip track does not belong to the bound skeleton";
            return nullptr;
        }
        nodes.push_back(it->second);
    }
    return &layouts.emplace(&clip,std::move(nodes)).first->second;
}
const SkeletonData* AnimationResources::Skeleton(const ResourceReference& ref,std::string& error){
    Sync();
    if(const auto found=_Skeletons.find(ref);found!=_Skeletons.end())return &found->second;
    if(!_Provider){error="Runtime resource provider is not attached";return nullptr;}
    SkeletonData data;
    if(!_Provider->LoadSkeleton(ref,data,error)||!AnimationSampling::Validate(data,error))return nullptr;
    Remember(ref);
    return &_Skeletons.emplace(ref,std::move(data)).first->second;
}
const AnimationClipData* AnimationResources::Clip(const ResourceReference& ref,std::string& error){
    Sync();
    if(const auto found=_Clips.find(ref);found!=_Clips.end())return &found->second;
    if(!_Provider){error="Runtime resource provider is not attached";return nullptr;}
    AnimationClipData data;
    if(!_Provider->LoadAnimationClip(ref,data,error)||!AnimationSampling::PrepareClip(data,error))return nullptr;
    Remember(ref);
    return &_Clips.emplace(ref,std::move(data)).first->second;
}
const AnimatorControllerData* AnimationResources::Controller(const ResourceReference& ref,std::string& error){
    Sync();
    if(const auto found=_Controllers.find(ref);found!=_Controllers.end())return &found->second;
    if(!_Provider){error="Runtime resource provider is not attached";return nullptr;}
    AnimatorControllerData data;
    if(!_Provider->LoadAnimatorController(ref,data,error)||!AnimationSampling::Validate(data,error))return nullptr;
    // Resolve synchronization once per immutable Controller, not once per Animator instance.
    for(std::size_t index=0;index<data.Layers.size();++index){auto& layer=data.Layers[index];if(layer.SyncedLayerIndex<0)continue;const auto& source=data.Layers[layer.SyncedLayerIndex];
        layer.States=source.States;layer.Transitions=source.Transitions;layer.DefaultState=source.DefaultState;
        std::map<std::string,std::size_t> states;for(std::size_t state=0;state<layer.States.size();++state)states[layer.States[state].Name]=state;
        for(const auto& value:layer.MotionOverrides){auto& state=layer.States[states.at(value.State)];state.Clip=value.Clip;state.BlendParameter=value.BlendParameter;state.Motions=value.Motions;}}
    Remember(ref);return &_Controllers.emplace(ref,std::move(data)).first->second;}
const AvatarMaskData* AnimationResources::Mask(const ResourceReference& ref,std::string& error){
    Sync();auto found=_Masks.find(ref);if(found!=_Masks.end())return &found->second;
    AvatarMaskData data;
    if(!_Provider){error="Runtime resource provider is not attached";return nullptr;}
    if(!_Provider->LoadAvatarMask(ref,data,error))return nullptr;
    if(data.Mode>AvatarMaskMode::Morph||!std::isfinite(data.DefaultWeight)||data.DefaultWeight<0||data.DefaultWeight>1||!std::isfinite(data.RootMotionWeight)||data.RootMotionWeight<0||data.RootMotionWeight>1||data.Nodes.size()>100000||
       !std::isfinite(data.DefaultMorphWeight)||data.DefaultMorphWeight<0||data.DefaultMorphWeight>1||data.Morphs.size()>100000){error="Invalid AvatarMask declaration";return nullptr;}
    std::set<std::pair<std::string_view,MorphChannelID>> morphs;
    for(const auto& value:data.Morphs)
        if(value.Target.empty()||value.Target.find('\0')!=std::string::npos||!value.Channel||
           !morphs.emplace(value.Target,value.Channel).second||!std::isfinite(value.Weight)||value.Weight<0||value.Weight>1){
            error="Invalid AvatarMask morph";return nullptr;
        }
    if(data.Mode==AvatarMaskMode::Morph&&(!data.HumanParts.empty()||data.DefaultWeight!=0||data.RootMotionWeight!=0)){
        error="Morph mask cannot declare skeletal weights";return nullptr;
    }
    if(data.Mode==AvatarMaskMode::Transform){if(data.Skeleton.Guid.empty()||!data.Skeleton.LocalID||!data.HumanParts.empty()){error="Transform mask requires Skeleton and no human parts";return nullptr;}}
    else{if(!data.Skeleton.Guid.empty()||data.Skeleton.LocalID||!data.Nodes.empty()){error="Only a Transform mask can bind Skeleton paths";return nullptr;}
        std::set<HumanBodyPart> parts;for(const auto& part:data.HumanParts)if(part.Part>=HumanBodyPart::Count||!parts.insert(part.Part).second||!std::isfinite(part.Weight)||part.Weight<0||part.Weight>1){error="Invalid humanoid body-part mask";return nullptr;}}
    std::set<std::string> paths;for(const auto& node:data.Nodes)if(node.Path.empty()||!paths.insert(node.Path).second||!std::isfinite(node.Weight)||node.Weight<0||node.Weight>1){error="Invalid AvatarMask node";return nullptr;}
    std::sort(data.Morphs.begin(),data.Morphs.end(),[](const auto& a,const auto& b){
        return std::tie(a.Target,a.Channel)<std::tie(b.Target,b.Channel);
    });
    Remember(ref);return &_Masks.emplace(ref,std::move(data)).first->second;
}

}

namespace GRuntime {
const HumanoidAvatarData* AnimationResources::Avatar(const ResourceReference& ref,std::string& error){
 Sync();auto found=_Avatars.find(ref);if(found!=_Avatars.end())return &found->second;
 HumanoidAvatarData data;if(!_Provider||!_Provider->LoadHumanoidAvatar(ref,data,error))return nullptr;
 const auto* skeleton=Skeleton(data.Skeleton,error);if(!skeleton||!ValidateHumanAvatar(*skeleton,data,error))return nullptr;
 Remember(ref);return &_Avatars.emplace(ref,std::move(data)).first->second;
}
}
