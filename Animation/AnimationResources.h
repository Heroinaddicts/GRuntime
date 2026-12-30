#pragma once
#include "Api/RuntimeResourceApi.h"
#include <array>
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
    struct HumanLayout {
        std::array<int,static_cast<unsigned>(HumanBone::Count)> Nodes;
        std::array<Quaternion,static_cast<unsigned>(HumanBone::Count)> Axes;
        std::vector<HumanBone> Roles;
        std::vector<TransformPose> ReferenceWorld;
    };
    // Both inputs are the matching immutable resources from this cache.
    // No sampled pose or per-instance IK state is shared.
    const HumanLayout* Layout(const SkeletonData&,const HumanoidAvatarData&,std::string&);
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
    // Compare the existing identity directly. A cache hit during evaluation
    // must not allocate a string or format a LocalID.
    struct ReferenceLess {
        bool operator()(const ResourceReference& a,const ResourceReference& b) const {
            return a.LocalID==b.LocalID ? a.Guid<b.Guid : a.LocalID<b.LocalID;
        }
    };
    template<class T> using Cache=std::map<ResourceReference,T,ReferenceLess>;
    IRuntimeResourceProvider* _Provider=nullptr;
    std::uint64_t _Revision=0,_Generation=1;
    Cache<std::uint64_t> _CachedRevisions;
    Cache<HumanoidAvatarData> _Avatars;
    Cache<SkeletonData> _Skeletons;
    Cache<AnimationClipData> _Clips;
    Cache<AvatarMaskData> _Masks;
    Cache<AnimatorControllerData> _Controllers;
    std::map<const SkeletonData*,std::map<const AnimationClipData*,std::vector<std::uint32_t>>> _TrackNodes;
    std::map<const HumanoidAvatarData*,HumanLayout> _HumanLayouts;
};
}
