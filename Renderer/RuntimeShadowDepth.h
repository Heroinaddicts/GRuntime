#pragma once
#include "Api/Math/Bounds.h"
#include <array>
#include <cstddef>
#include <vector>

namespace GRuntime::RuntimeShadowMath {
// Each slice records the exact caster contribution, before the camera's own
// receiver depth and padding are applied. The owner resets it on any change
// to the retained bounds, including render-origin changes.
struct CasterDepthCache {
    struct Slice {
        Vector3 Direction;
        double CenterX=0,CenterY=0,Radius=0;
        double Minimum=0,Maximum=0;
    };
    std::array<Slice,4> Slices{};
    std::vector<Bounds> World;
    bool Validated=false;
    // Contiguous ranges can move as preceding cells change their LOD. Keep
    // projections only for ranges copied unchanged, never by world offset.
    struct Range {
        std::size_t First=0,Count=0;
        double MinX=0,MaxX=0,MinY=0,MaxY=0,ExtentX=0,ExtentY=0;
        double MinZ=0,MaxZ=0;
        bool Projected=false,Validated=false;
    };
    std::vector<Range> Ranges;
    Vector3 Direction{};
    std::size_t Used=0;
    void Clear(bool reuseRanges=false) {
        World.clear();
        Slices={};
        Validated=false;
        Ranges.resize(reuseRanges?Used:0);
        Used=0;
    }
    void AppendRange(std::size_t first,bool unchanged) {
        if(Used==Ranges.size())Ranges.emplace_back();
        auto& range=Ranges[Used++];
        const auto count=World.size()-first;
        if(!unchanged||range.Count!=count)range.Projected=range.Validated=false;
        range.First=first;
        range.Count=count;
    }
};
}
