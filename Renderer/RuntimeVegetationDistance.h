#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace GRuntime {
// All distances use the instance origin, independent of mesh or part bounds.
inline bool VegetationPartInRange(float minimum,float maximum,double distanceSquared) {
    return distanceSquared>=double(minimum)*minimum &&
           (maximum==0 || distanceSquared<double(maximum)*maximum);
}
struct VegetationPartRange {
    float MinDistance=0,MaxDistance=0;
    float MinTransitionLimit=0,MaxTransitionLimit=0;
};
struct VegetationDistanceSelection {
    std::uint8_t LOD=0,SecondaryLOD=0,Fade=0;
    bool Culled=false;
};

// Compute once per prototype part. Both sides of a shared boundary use the
// same maximum width, even when an LOD is composed of several different parts.
// A lone visibility limit stays a hard cut. A narrow interval cannot overlap
// its own two transition bands.
template<class Parts>
VegetationPartRange MakeVegetationPartRange(float minimum,float maximum,const Parts& parts) {
    const auto limit=[&](float boundary) {
        if(boundary==0)return 0.f;
        bool starts=false,ends=false;
        float width=boundary;
        for(const auto& other:parts) {
            if(other.MinDistance!=boundary&&other.MaxDistance!=boundary)continue;
            starts|=other.MinDistance==boundary;
            ends|=other.MaxDistance==boundary;
            if(other.MaxDistance>0)width=std::min(width,other.MaxDistance-other.MinDistance);
        }
        return starts&&ends?width:0.f;
    };
    return {minimum,maximum,limit(minimum),limit(maximum)};
}

// Quantize the full transition band to complementary 8x8 coverage. Endpoints
// select a single mesh, so there is no second draw outside a partial fade.
inline std::uint8_t VegetationTransition(double distanceSquared,double boundary,double width) {
    const double start=boundary-width*.5,end=boundary+width*.5;
    if(width<=0||distanceSquared<=start*start||distanceSquared>=end*end)return 0;
    const auto code=std::lround(32.+64.*(std::sqrt(distanceSquared)-boundary)/width);
    return code>0&&code<64?static_cast<std::uint8_t>(code):0;
}

inline VegetationDistanceSelection SelectVegetationPart(const VegetationPartRange& range,
        double distanceSquared,float width) {
    VegetationDistanceSelection result;
    if(const auto start=VegetationTransition(distanceSquared,range.MinDistance,std::min(width,range.MinTransitionLimit)))
        result.Fade=std::uint8_t(start|64u);
    else if(const auto end=VegetationTransition(distanceSquared,range.MaxDistance,std::min(width,range.MaxTransitionLimit)))
        result.Fade=end;
    else result.Culled=!VegetationPartInRange(range.MinDistance,range.MaxDistance,distanceSquared);
    return result;
}

// Keep the logical level for statistics. Complementary coverage between
// identical meshes reduces to one fully covered draw, including picking.
inline VegetationDistanceSelection ResolveAutomaticVegetationLOD(VegetationDistanceSelection choice,bool distinctFar) {
    if(!distinctFar&&choice.LOD&&choice.SecondaryLOD)choice.Fade=choice.SecondaryLOD=0;
    return choice;
}

inline VegetationDistanceSelection SelectAutomaticVegetationLOD(double distanceSquared,float width) {
    constexpr double middle=60,far=80;
    VegetationDistanceSelection result;
    result.LOD=distanceSquared<middle*middle?0:distanceSquared<far*far?1:2;
    const double boundary=distanceSquared<70.*70.?middle:far;
    if(const auto code=VegetationTransition(distanceSquared,boundary,std::min<double>(width,far-middle))) {
        const bool incoming=distanceSquared>=boundary*boundary;
        result.Fade=std::uint8_t(code|(incoming?64u:0u));
        result.SecondaryLOD=std::uint8_t(incoming?result.LOD-1:result.LOD+1);
    }
    return result;
}
}
