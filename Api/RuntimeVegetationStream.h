#pragma once
#include "RuntimeResourceApi.h"
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace GRuntime {
// One cache per viewport. A scene owns only its bindings. A camera moving in
// another viewport cannot evict this camera's draw or pick data.
class TerrainVegetationStream {
    struct Entry {
        bool Seen=false, Within=false, Loaded=false;
        WorldBounds Box{};
        Mat4d World;
        double Distance=0;
        ResourceReference Cell;
        std::uint64_t CellRevision=0, TypeRevision=0;
        TerrainVegetationData Data;
        std::string Error;

        bool InRange(WorldPoint eye) const {
            if(Distance==0) return true;
            const auto delta=eye-Box.Center;
            const Vector3d outside{
                std::max(0.,std::abs(delta.X)-Box.Extents.X),
                std::max(0.,std::abs(delta.Y)-Box.Extents.Y),
                std::max(0.,std::abs(delta.Z)-Box.Extents.Z)};
            return outside.Dot(outside)<=Distance*Distance;
        }
        bool Changed(const IRuntimeResourceProvider& resources) const {
            return CellRevision!=resources.GetResourceRevision(Cell) ||
                TypeRevision!=(Loaded?resources.GetResourceRevision(Data.Prototype):resources.GetRevision());
        }
    };
    std::unordered_map<std::uint64_t,Entry> _Entries;
public:
    bool Empty() const {return _Entries.empty();}
    // On a transform journal change, inspect only distance-limited hosts.
    // This includes dormant cells: a moved parent can bring them into range.
    // Never retain the temporary scene lookup or its borrowed object.
    template<class Lookup>
    bool HostsChanged(Lookup&& lookup) const {
        for(const auto& [id,item]:_Entries) {
            if(item.Distance==0)continue;
            Mat4d current;
            if(!lookup(id,current)||!std::equal(current.Data,current.Data+16,item.World.Data))return true;
        }
        return false;
    }
    bool NeedsRefresh(const IRuntimeResourceProvider& resources,WorldPoint eye) const {
        for(const auto& [id,item]:_Entries)
            if(item.Within!=item.InRange(eye)||(item.Within&&item.Changed(resources)))return true;
        return false;
    }
    void Begin() {
        for(auto& [id,item]:_Entries)item.Seen=false;
    }
    // Bounds are relative to the host. Keep even sub-millimetre decisions in
    // double, and use an enclosing world AABB under rotation, scale and shear.
    static WorldBounds TransformBounds(const TerrainVegetationData& binding,const Mat4d& world) {
        const Vector3d low=binding.BoundsMin, high=binding.BoundsMax;
        const auto size=(high-low)*.5;
        const auto extent=[&](unsigned r) {
            return std::abs(world(r,0))*size.X+std::abs(world(r,1))*size.Y+std::abs(world(r,2))*size.Z;
        };
        return {world.TransformPoint(WorldPoint{}+(low+high)*.5), {extent(0),extent(1),extent(2)}};
    }
    // Synchronous main-thread operation. Null without an error means the cell
    // is outside the view's load distance. Returned pointers last until the
    // next extraction or, for inline groups, until the component changes.
    const TerrainVegetationData* Resolve(std::uint64_t id,const TerrainVegetationData& binding,
            const Mat4d& world,WorldPoint eye,IRuntimeResourceProvider& resources,std::string& error) {
        error.clear();
        if(binding.Cell.Guid.empty())return &binding;
        auto& item=_Entries[id];
        item.Seen=true;
        item.World=world;
        item.Box=TransformBounds(binding,world);
        item.Distance=binding.StreamDistance;
        if(!item.InRange(eye)) {
            item.Within=item.Loaded=false;
            item.Data={};
            item.Error.clear();
            return nullptr;
        }
        if(!item.Within||item.Cell!=binding.Cell||item.Changed(resources)) {
            // An exception must leave this entry retryable, even when both
            // resource revisions are constant. Publish only a completed read.
            item.Within=item.Loaded=false;
            item.Cell=binding.Cell;
            item.Error.clear();
            item.Data={};
            const bool loaded=resources.LoadVegetationCell(item.Cell,item.Data,item.Error);
            item.CellRevision=resources.GetResourceRevision(item.Cell);
            if(loaded) {
                item.TypeRevision=resources.GetResourceRevision(item.Data.Prototype);
                item.Data.Cell=item.Cell;
            } else {
                // A missing prototype can be published while the cell revision
                // stays constant. Retry on provider changes, never every frame.
                item.TypeRevision=resources.GetRevision();
                item.Data={};
                if(item.Error.empty())item.Error="Cannot load vegetation cell "+item.Cell.Guid;
            }
            item.Loaded=loaded;
            item.Within=true;
        }
        if(!item.Loaded){error=item.Error;return nullptr;}
        item.Data.BoundsMin=binding.BoundsMin;
        item.Data.BoundsMax=binding.BoundsMax;
        item.Data.StreamDistance=binding.StreamDistance;
        return &item.Data;
    }
    void End() {
        std::erase_if(_Entries,[](const auto& pair){return !pair.second.Seen;});
    }
    const TerrainVegetationData* Find(std::uint64_t id,const TerrainVegetationData& binding) const {
        if(binding.Cell.Guid.empty())return &binding;
        const auto it=_Entries.find(id);
        return it!=_Entries.end()&&it->second.Loaded&&it->second.Cell==binding.Cell?&it->second.Data:nullptr;
    }
};
}
