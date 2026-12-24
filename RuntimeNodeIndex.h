#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <map>
#include <utility>

namespace GRuntime {
class GameObjectState;

// IDs are monotonically assigned. A rig normally occupies only a few pages.
// Keep one ordered entry per live page so sparse worlds reclaim empty pages,
// and enumeration (including teardown) retains ascending ID order.
class RuntimeNodeIndex {
    static constexpr unsigned Slots=32;
    struct Page {
        std::array<GameObjectState*,Slots> Nodes{};
        std::uint32_t Live=0;
    };
    using Pages=std::map<std::uint64_t,Page>;
    Pages _Pages;
    std::size_t _Count=0;
public:
    void insert(std::uint64_t id,GameObjectState* node) {
        auto& page=_Pages[id/Slots];
        const auto index=id%Slots;
        if(page.Nodes[index])return;
        page.Nodes[index]=node;
        page.Live|=std::uint32_t{1}<<index;
        ++_Count;
    }
    void erase(std::uint64_t id) {
        const auto it=_Pages.find(id/Slots);
        const auto index=id%Slots;
        if(it==_Pages.end()||!it->second.Nodes[index])return;
        it->second.Nodes[index]=nullptr;
        it->second.Live&=~(std::uint32_t{1}<<index);
        if(!it->second.Live)_Pages.erase(it);
        --_Count;
    }
    GameObjectState* find(std::uint64_t id) const {
        const auto it=_Pages.find(id/Slots);
        return it==_Pages.end()?nullptr:it->second.Nodes[id%Slots];
    }
    std::size_t size() const {return _Count;}
    GameObjectState* first() const {
        if(_Pages.empty())return nullptr;
        const auto& page=_Pages.begin()->second;
        return page.Nodes[std::countr_zero(page.Live)];
    }

    class Iterator {
        Pages::const_iterator _Page,_End;
        unsigned _Index=0;
    public:
        Iterator(Pages::const_iterator page,Pages::const_iterator end):_Page(page),_End(end) {
            if(_Page!=_End)_Index=std::countr_zero(_Page->second.Live);
        }
        bool operator==(const Iterator&) const = default;
        std::pair<std::uint64_t,GameObjectState*> operator*() const {
            return {_Page->first*Slots+_Index,_Page->second.Nodes[_Index]};
        }
        Iterator& operator++() {
            // Consult the current mask, as other IDs can be retired during traversal.
            const auto through=(std::uint64_t{1}<<(_Index+1))-1;
            const auto remaining=_Page->second.Live&~std::uint32_t(through);
            if(remaining)_Index=std::countr_zero(remaining);
            else if(++_Page!=_End)_Index=std::countr_zero(_Page->second.Live);
            else _Index=0;
            return *this;
        }
    };
    Iterator begin() const {return {_Pages.begin(),_Pages.end()};}
    Iterator end() const {return {_Pages.end(),_Pages.end()};}
};
}
