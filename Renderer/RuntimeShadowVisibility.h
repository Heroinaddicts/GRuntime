#pragma once
#include "RuntimeFrustum.h"
#include "RuntimeShadowsMath.h"
#include <optional>
#include <span>

namespace GRuntime::RuntimeShadowMath {
struct ShadowClipBounds {
    double Minimum[3]{},Maximum[3]{};
};
inline ShadowClipBounds ProjectShadowBounds(const Bounds& bounds,const Mat4& projection) {
    const double center[]{bounds.Center.X,bounds.Center.Y,bounds.Center.Z};
    const double extent[]{bounds.Extents.X,bounds.Extents.Y,bounds.Extents.Z};
    ShadowClipBounds result;
    for(std::size_t row=0;row<3;++row) {
        double midpoint=projection(row,3),radius=0,magnitude=std::fabs(midpoint);
        for(std::size_t column=0;column<3;++column) {
            const double term=projection(row,column)*center[column];
            midpoint+=term;
            magnitude+=std::fabs(term);
            radius+=std::fabs(projection(row,column))*extent[column];
        }
        const double guard=32.0*std::numeric_limits<float>::epsilon()*(magnitude+radius+1);
        result.Minimum[row]=midpoint-radius-guard;
        result.Maximum[row]=midpoint+radius+guard;
    }
    return result;
}
inline bool IntersectsShadowClip(const Bounds& world,const Mat4& projection,const ReceiverFootprint* receivers) {
    const auto bounds=ProjectShadowBounds(world,projection);
    if(receivers&&(bounds.Maximum[0]<receivers->Minimum[0]||bounds.Minimum[0]>receivers->Maximum[0]||
        bounds.Maximum[1]<receivers->Minimum[1]||bounds.Minimum[1]>receivers->Maximum[1]))return false;
    return bounds.Maximum[0]>=-1&&bounds.Minimum[0]<=1&&bounds.Maximum[1]>=-1&&bounds.Minimum[1]<=1&&
        bounds.Maximum[2]>=0&&bounds.Minimum[2]<=1&&(!receivers||receivers->Rays.MayReach(world));
}

// Fitting still sees every caster. Only the transient submission list is
// filtered, before sorting separates sections of a mesh or a LOD transition.
class CasterVisibility {
public:
    enum class Layer { Primary, Dynamic };
    CasterVisibility(const CascadeSet& cascades,const ReceiverFootprint* receivers,Layer layer)
        :_Cascades(cascades),_Receivers(receivers),_Layer(layer) {
        for(std::uint32_t i=0;i<_Cascades.Count;++i) {
            const auto& projection=_Cascades.Entries[i].ViewProjection;
            if(_Layer==Layer::Primary&&receivers) {
                const auto& r=receivers[i];
                _Volumes[i].emplace(projection,std::max(-1.,r.Minimum[0]),std::min(1.,r.Maximum[0]),
                    std::max(-1.,r.Minimum[1]),std::min(1.,r.Maximum[1]));
            } else _Volumes[i].emplace(projection);
        }
    }

    // Whole cells are independent worker units. A rejected cell cannot
    // contribute a section, so leave its old masks cold until it re-enters.
    // On re-entry force a new selection even if every old mask still fits.
    template<class Cell>
    bool MarkCells(std::span<Cell> cells) const noexcept {
        bool changed=false;
        const auto all=static_cast<std::uint8_t>((1u<<_Cascades.Count)-1);
        for(auto& packet:cells) {
            if(packet.Sections.empty())continue;
            const auto* cell=packet.Sections.front().Object->Vegetation->Cell;
            const auto mask=cell->HasBounds?Intersect(cell->WorldBox,all):all;
            const bool hidden=!mask;
            changed|=packet.Hidden!=hidden;
            packet.Hidden=hidden;
            if(!hidden)changed|=MarkRange<true>(std::span(packet.Sections),mask);
        }
        return changed;
    }

    // A general range can start halfway through an object.
    template<class Candidate>
    bool Mark(std::span<Candidate> candidates) const noexcept {
        return MarkRange<false>(candidates,static_cast<std::uint8_t>((1u<<_Cascades.Count)-1));
    }
private:
    template<bool sameCell,class Candidate>
    bool MarkRange(std::span<Candidate> candidates,std::uint8_t all) const noexcept {
        bool changed=false;
        const RenderFrustum::Box* previousCell=nullptr;
        decltype(Candidate::Object) previousObject=nullptr;
        std::uint8_t cellMask=all,objectMask=all;
        for(std::size_t index=0;index<candidates.size();++index) {
            auto& candidate=candidates[index];
            const auto* object=candidate.Object;
            if(previousObject!=object) {
                previousObject=object;
                if constexpr(!sameCell) {
                    const auto* cell=object->Vegetation?object->Vegetation->Cell:nullptr;
                    const auto* box=cell&&cell->HasBounds?&cell->WorldBox:nullptr;
                    if(previousCell!=box) {
                        previousCell=box;
                        cellMask=box?Intersect(*box,all):all;
                    }
                }
                objectMask=cellMask;
                // The dynamic atlas uses projected world bounds when clipped
                // to receivers. Keep that test distinct from the primary OBB.
                const bool useBox=object->CullBoxKnown&&!object->Skinned&&(!_Receivers||_Layer==Layer::Primary);
                if(objectMask&&useBox)objectMask=Intersect(object->CullBox,objectMask);
                if(!useBox||_Receivers)for(std::uint32_t i=0;i<_Cascades.Count&&objectMask;++i) {
                    if(!(objectMask&(1u<<i)))continue;
                    const auto* receiver=_Receivers?&_Receivers[i]:nullptr;
                    const bool visible=useBox&&receiver?receiver->Rays.MayReach(candidate.World):
                        IntersectsShadowClip(candidate.World,_Cascades.Entries[i].ViewProjection,receiver);
                    if(!visible)objectMask&=~(1u<<i);
                }
            }
            changed|=candidate.VisibleCascades!=objectMask;
            candidate.VisibleCascades=objectMask;
        }
        return changed;
    }
    std::uint8_t Intersect(const RenderFrustum::Box& box,std::uint8_t mask) const {
        for(std::uint32_t i=0;i<_Cascades.Count&&mask;++i)
            if((mask&(1u<<i))&&!_Volumes[i]->Intersects(box))mask&=~(1u<<i);
        return mask;
    }
    const CascadeSet& _Cascades;
    const ReceiverFootprint* _Receivers;
    Layer _Layer;
    std::array<std::optional<RenderFrustum::Frustum>,4> _Volumes;
};
}
