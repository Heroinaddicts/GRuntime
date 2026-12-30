#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace GRuntime {
enum class RenderObjectChangeKind { Transform, Mesh, Renderer, MeshAttached, Layer };
struct RenderObjectChange {
    std::uint64_t ObjectID;
    std::uint64_t Revision;
    RenderObjectChangeKind Kind;
};

// Scene-owned and used on the Runtime owner thread. Every viewport, light
// list and shadow cache has its own cursor. Reading never consumes entries.
template<class Allocator=std::allocator<RenderObjectChange>>
class RenderObjectHistory {
public:
    static constexpr std::size_t BaseWindow=4096;
    static constexpr std::size_t MaximumWindow=2*BaseWindow;

    explicit RenderObjectHistory(const Allocator& allocator={}) : _Entries(allocator) {}

    void Reset(std::uint64_t revision) noexcept {
        _Entries.clear();
        _Discarded=_LatestRead=revision;
        _Window=BaseWindow;
    }

    void Append(RenderObjectChange change) noexcept {
        // Adjacent position/rotation writes describe the same final value.
        if(!_Entries.empty()&&_Entries.back().ObjectID==change.ObjectID&&_Entries.back().Kind==change.Kind) {
            _Entries.back().Revision=change.Revision;
            return;
        }
        try {
            _Entries.push_back(change);
            if(_Entries.size()>_Window) {
                _Discarded=_Entries.front().Revision;
                _Entries.pop_front();
            }
        } catch(...) {
            // No reader may cross an unrecorded change, including a failure
            // while filling an extended window.
            Reset(change.Revision);
        }
    }

    template<class OutputAllocator>
    bool Read(std::uint64_t after,std::uint64_t current,
              std::vector<RenderObjectChange,OutputAllocator>& changes) const noexcept {
        if(after>current)return false;
        const auto previous=_LatestRead;
        _LatestRead=current;
        if(after<_Discarded) {
            // Grow only on a real gap since the last active read. An old
            // spectator catching up behind a current reader cannot promote
            // the scene. Lost entries still require a full refresh this time.
            if(after>=previous&&_Entries.size()==BaseWindow)_Window=MaximumWindow;
            return false;
        }
        const auto start=std::upper_bound(_Entries.begin(),_Entries.end(),after,
            [](auto revision,const auto& entry){return revision<entry.Revision;});
        try {
            changes.assign(start,_Entries.end());
            return true;
        } catch(...) {
            changes.clear();
            return false;
        }
    }

private:
    std::deque<RenderObjectChange,Allocator> _Entries;
    std::uint64_t _Discarded=1;
    mutable std::uint64_t _LatestRead=1;
    mutable std::size_t _Window=BaseWindow;
};
}
