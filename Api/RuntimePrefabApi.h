#pragma once
#include <cstdint>
#include <string_view>
#include <vector>

namespace GRuntime {
// Canonical UTF-8 path relative to Assets. Do not normalize or case-fold
// incoming keys. Providers resolve only an exact, unique primary artifact.
inline bool IsValidPrefabPath(std::string_view path) noexcept {
    if(!path.ends_with(".prefab") || path.find_first_of("\\:")!=path.npos)return false;
    for(unsigned char c:path)if(c<32 || c==127)return false;
    for(;;) {
        const auto slash=path.find('/');
        const auto part=path.substr(0,slash);
        if(part.empty()||part=="."||part=="..")return false;
        if(slash==path.npos)return part.size()>7;
        path.remove_prefix(slash+1);
    }
}
// Prepared BinaryValueLE1 wrapper: Format=GameSproutPrefab, Data=object document.
// The SDK deliberately exposes bytes, never authoring JSON or editor types.
struct PrefabData { std::vector<std::uint8_t> Bytes; };
struct PrefabObjectMapping {
    std::uint64_t SourceID = 0;
    std::uint64_t ObjectID = 0; // InstanceID in the target Runtime.
};
}
