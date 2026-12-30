#pragma once

#include "RuntimeResourceApi.h"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace GRuntime::SkinIndexing {

// Input is validated by PrepareMeshGeometry. The cached entry is always
// the first occurrence in the index stream, not the smallest vertex id.
// Only built-in skin passes can use the remapped topology. Keep byte
// equality even for signed zero. Normals, tint and UVs matter for the
// colour and alpha-tested passes, but not for opaque depth.
template<bool DepthOnly>
inline std::vector<std::uint32_t> Remap(const MeshRenderData& mesh,
        const std::vector<std::uint32_t>& indices) {
    if(indices.size()<2)return {};
    const auto vertex=[&](std::uint32_t index) {
        return mesh.Bytes.data()+std::size_t(index)*mesh.VertexStride;
    };
    const auto same=[&](const std::uint8_t* a,const std::uint8_t* b) {
        if(std::memcmp(a+mesh.PositionOffset,b+mesh.PositionOffset,12)||
           std::memcmp(a+mesh.BoneIndicesOffset,b+mesh.BoneIndicesOffset,16)||
           std::memcmp(a+mesh.BoneWeightsOffset,b+mesh.BoneWeightsOffset,16))return false;
        if constexpr(DepthOnly)return true;
        else return std::memcmp(a+mesh.NormalOffset,b+mesh.NormalOffset,12)==0&&
               (mesh.ColorOffset<0||std::memcmp(a+mesh.ColorOffset,b+mesh.ColorOffset,16)==0)&&
               (mesh.UVOffset<0||std::memcmp(a+mesh.UVOffset,b+mesh.UVOffset,8)==0);
    };
    const auto hash=[&](const std::uint8_t* p) {
        std::uint32_t h=0;
        const auto field=[&](std::size_t offset,int words) {
            for(int i=0;i<words;++i) {
                std::uint32_t v;
                std::memcpy(&v,p+offset+i*4,4);
                h=std::rotl(h^v,13)*0x9e3779b1u;
            }
        };
        field(mesh.PositionOffset,3);
        field(mesh.BoneIndicesOffset,4);
        field(mesh.BoneWeightsOffset,4);
        if constexpr(!DepthOnly) {
            field(mesh.NormalOffset,3);
            if(mesh.ColorOffset>=0)field(mesh.ColorOffset,4);
            if(mesh.UVOffset>=0)field(mesh.UVOffset,2);
        }
        return h^(h>>16);
    };
    constexpr auto absent=std::numeric_limits<std::uint32_t>::max();
    struct Bucket {std::uint32_t Vertex=std::numeric_limits<std::uint32_t>::max(),Hash=0;};
    const auto bound=std::min<std::size_t>(mesh.VertexCount,indices.size());
    // At most 'bound' distinct inputs, so probing always finds an
    // unoccupied slot. Mesh validation bounds vertex bytes to 512 MiB.
    const auto size=std::bit_ceil(bound+bound/2+1);
    std::vector<Bucket> buckets(size);
    std::vector<std::uint32_t> representatives(mesh.VertexCount,absent);
    std::vector<std::uint32_t> remapped;
    for(std::size_t i=0;i<indices.size();++i) {
        const auto index=indices[i];
        auto& representative=representatives[index];
        if(representative==absent) {
            const auto* bytes=vertex(index);
            const auto h=hash(bytes);
            auto at=h&(size-1);
            for(;;at=(at+1)&(size-1)) {
                auto& bucket=buckets[at];
                if(bucket.Vertex==absent) {
                    bucket={index,h};
                    representative=index;
                    break;
                }
                // Hashes are a filter only. Match every consumed byte.
                if(bucket.Hash==h&&same(vertex(bucket.Vertex),bytes)) {
                    representative=bucket.Vertex;
                    break;
                }
            }
        }
        if(representative!=index) {
            if(remapped.empty())remapped=indices;
            remapped[i]=representative;
        }
    }
    return remapped;
}

} // namespace GRuntime::SkinIndexing
