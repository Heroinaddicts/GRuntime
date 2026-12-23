#pragma once
#include "Api/RuntimeResourceApi.h"
#include <map>
namespace GRuntime {
// Immutable prepared data shared by all Animator instances of one Runtime.
class AnimationResources {
public:
    void SetProvider(IRuntimeResourceProvider*);
    IRuntimeResourceProvider* GetProvider() const{return _Provider;}
    std::uint64_t GetGeneration();
    std::uint64_t GetCachedGeneration() const {return _Generation;}
    const HumanoidAvatarData* Avatar(const ResourceReference&,std::string&);
    const SkeletonData* Skeleton(const ResourceReference&,std::string&);
    const AnimationClipData* Clip(const ResourceReference&,std::string&);
    // Both arguments must belong to this resource cache. Each entry maps Clip
    // track index to Skeleton node index, shared across Animator instances.
    const std::vector<std::uint32_t>* TrackNodes(const AnimationClipData&,const SkeletonData&,std::string&);
    const AvatarMaskData* Mask(const ResourceReference&,std::string&);
    const AnimatorControllerData* Controller(const ResourceReference&,std::string&);
private:
    void Sync();
    void Remember(const ResourceReference&);
    struct CachedRevision {
        ResourceReference Reference;
        std::uint64_t Revision=0;
    };
    IRuntimeResourceProvider* _Provider=nullptr;
    std::uint64_t _Revision=0,_Generation=1;
    std::map<std::string,CachedRevision> _CachedRevisions;
    std::map<std::string,HumanoidAvatarData> _Avatars;
    std::map<std::string,SkeletonData> _Skeletons;
    std::map<std::string,AnimationClipData> _Clips;
    std::map<std::string,AvatarMaskData> _Masks;
    std::map<std::string,AnimatorControllerData> _Controllers;
    std::map<const SkeletonData*,std::map<const AnimationClipData*,std::vector<std::uint32_t>>> _TrackNodes;
};
}
