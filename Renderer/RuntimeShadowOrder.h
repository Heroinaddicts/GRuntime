#pragma once
#include <algorithm>
#include <bit>
#include <cstddef>
#include <numeric>
#include <vector>

namespace GRuntime::RuntimeShadowMath {
// A change of distance band can invalidate the order every frame. Repeated
// sections have very few distinct states. Sort one representative per state,
// then scatter indices in source order to preserve stable ties exactly.
template<class Before,class Hash>
void BuildCasterOrder(std::vector<std::size_t>& order,std::size_t count,
                      const Before& before,const Hash& hash) {
    order.resize(count);
    const auto sortAll=[&] {
        std::iota(order.begin(),order.end(),std::size_t{0});
        std::stable_sort(order.begin(),order.end(),before);
    };
    if(count<256)return sortAll();
    // The output is unused until the final scatter. Borrow its prefix as
    // a table of one-based group indices, with at least two slots per group.
    const auto capacity=std::bit_ceil(count/4);
    std::fill_n(order.begin(),capacity,std::size_t{0});
    struct Group {std::size_t First,HashCode,Size=0,Write=0;};
    std::vector<Group> groups;
    std::vector<std::size_t> membership(count);
    for(std::size_t i=0;i<count;++i) {
        const std::size_t key=hash(i);
        std::size_t slot=key&(capacity-1);
        for(unsigned probe=0;;++probe) {
            const auto id=order[slot];
            if(!id) {
                if(groups.size()>=count/8)return sortAll();
                membership[i]=groups.size();
                groups.push_back({i,key,1});
                order[slot]=groups.size();
                break;
            }
            auto& group=groups[id-1];
            if(group.HashCode==key&&!before(i,group.First)&&!before(group.First,i)) {
                membership[i]=id-1;
                ++group.Size;
                break;
            }
            // A poor hash must not turn a large scene into a quadratic scan.
            if(probe==31)return sortAll();
            slot=(slot+1)&(capacity-1);
        }
    }
    std::vector<std::size_t> sorted(groups.size());
    std::iota(sorted.begin(),sorted.end(),std::size_t{0});
    std::sort(sorted.begin(),sorted.end(),[&](auto a,auto b){return before(groups[a].First,groups[b].First);});
    std::size_t offset=0;
    for(auto index:sorted) {
        groups[index].Write=offset;
        offset+=groups[index].Size;
    }
    for(std::size_t i=0;i<count;++i)order[groups[membership[i]].Write++]=i;
}
}
