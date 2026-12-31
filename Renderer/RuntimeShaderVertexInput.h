#pragma once
#include "Api/RuntimeResourceApi.h"
#include "GRHIApi.h"
#include <compare>
#include <cstddef>

namespace GRuntime {
// Raw mesh bytes are discarded after ValidateMesh and the resident upload.
// The retained layout, not a mesh identity, determines pipeline compatibility.
struct ShaderVertexLayout {
    std::uint32_t Stride=0,Position=0,Normal=0;
    std::int32_t Tint=-1,UV=-1;
    ShaderVertexLayout()=default; // procedural sky
    explicit ShaderVertexLayout(const MeshRenderData& mesh)
        :Stride(mesh.VertexStride),Position(mesh.PositionOffset),Normal(mesh.NormalOffset),
         Tint(mesh.ColorOffset),UV(mesh.UVOffset) {}
    auto operator<=>(const ShaderVertexLayout&) const=default;
    bool NeedsDefaults() const {return Stride&&(Tint<0||UV<0);}
};

// A custom mesh is drawn one instance at a time with firstInstance=0.
// Missing inputs share one record, independent of every mesh's index range.
struct ShaderVertexDefaults {Color Tint{};Vector2 UV{};};
static_assert(sizeof(ShaderVertexDefaults)==24&&offsetof(ShaderVertexDefaults,UV)==16);

struct ShaderVertexInput {
    GRHI::VertexBindingDesc Bindings[2];
    GRHI::VertexAttributeDesc Attributes[4];
    void Describe(const ShaderVertexLayout& layout,GRHI::GraphicsPipelineDesc& desc) {
        if(!layout.Stride)return;
        using Format=GRHI::VertexFormat;
        Bindings[0]={0,layout.Stride};
        Bindings[1]={1,sizeof(ShaderVertexDefaults),GRHI::VertexInputRate::Instance};
        Attributes[0]={0,0,Format::Float3,layout.Position};
        Attributes[1]={1,0,Format::Float3,layout.Normal};
        Attributes[2]={2,layout.Tint<0?1u:0u,Format::Float4,layout.Tint<0?0u:std::uint32_t(layout.Tint)};
        Attributes[3]={3,layout.UV<0?1u:0u,Format::Float2,layout.UV<0?
            std::uint32_t(offsetof(ShaderVertexDefaults,UV)):std::uint32_t(layout.UV)};
        desc.VertexBindings=Bindings;
        desc.VertexBindingCount=layout.NeedsDefaults()?2:1;
        desc.VertexAttributes=Attributes;
        desc.VertexAttributeCount=4;
    }
};
}
