#pragma once
#include "RuntimeResourceApi.h"
#include <bit>
#include <cmath>
#include <numbers>

namespace VegetationTestGeometry {
inline void Append(std::vector<std::uint8_t>& bytes,std::uint32_t value) {
    for(unsigned shift=0;shift<32;shift+=8)bytes.push_back(static_cast<std::uint8_t>(value>>shift));
}

// Two material sections and 4*rings^2 triangles. Vary the density while
// keeping the same silhouette and bounds for automatic LOD tests.
inline GRuntime::MeshRenderData RoundedMesh(unsigned rings) {
    GRuntime::MeshRenderData mesh;
    mesh.VertexStride=24;
    const auto sides=2*rings;
    for(unsigned row=0;row<=rings;++row) {
        const float v=std::numbers::pi_v<float>*(.05f+.9f*float(row)/rings);
        for(unsigned column=0;column<sides;++column) {
            const float u=2*std::numbers::pi_v<float>*column/sides;
            const float x=std::sin(v)*std::cos(u),y=std::cos(v),z=std::sin(v)*std::sin(u);
            for(float value:{x,2.f*y,z,x,y,z})Append(mesh.Bytes,std::bit_cast<std::uint32_t>(value));
        }
    }
    mesh.VertexCount=(rings+1)*sides;
    mesh.IndexOffset=mesh.Bytes.size();
    for(unsigned row=0;row<rings;++row) {
        for(unsigned column=0;column<sides;++column) {
            const auto a=row*sides+column,b=row*sides+(column+1)%sides;
            for(auto corner:{a,b,b+sides,a,b+sides,a+sides})Append(mesh.Bytes,corner);
        }
    }
    mesh.IndexCount=rings*sides*6;
    const auto half=mesh.IndexCount/2;
    mesh.Sections={{0,half,0},{half,half,1}};
    mesh.LocalBounds={{},{1,2,1}};
    return mesh;
}
}
