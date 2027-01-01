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
    std::int32_t Tint=-1,UV=-1,Tangent=-1,Bones=-1,Weights=-1;
    bool Morph=false,Shadow=false,TwoSided=false;
    ShaderVertexLayout()=default; // procedural sky
    explicit ShaderVertexLayout(const MeshRenderData& mesh)
        :Stride(mesh.VertexStride),Position(mesh.PositionOffset),Normal(mesh.NormalOffset),
         Tint(mesh.ColorOffset),UV(mesh.UVOffset) {}
    auto operator<=>(const ShaderVertexLayout&) const=default;
    bool NeedsDefaults() const {return Stride&&(Tint<0||UV<0);}
    bool ExtraStream() const {return Morph&&(Tint>=0||UV>=0||Bones>=0);}
    std::uint32_t GeometrySlot() const {return ExtraStream()?(NeedsDefaults()?2u:1u):0u;}
    std::uint32_t InstanceSlot() const {return 1u+NeedsDefaults()+ExtraStream();}
};

// A custom mesh is drawn one instance at a time with firstInstance=0.
// Missing inputs share one record, independent of every mesh's index range.
struct ShaderVertexDefaults {Color Tint{};Vector2 UV{};};
static_assert(sizeof(ShaderVertexDefaults)==24&&offsetof(ShaderVertexDefaults,UV)==16);

struct ShaderVertexInput {
    GRHI::VertexBindingDesc Bindings[4];
    GRHI::VertexAttributeDesc Attributes[8];
    void Describe(const ShaderVertexLayout& layout,GRHI::GraphicsPipelineDesc& desc) {
        if(!layout.Stride)return;
        using Format=GRHI::VertexFormat;
        Bindings[0]={0,layout.Stride};
        Bindings[1]={1,sizeof(ShaderVertexDefaults),GRHI::VertexInputRate::Instance};
        const auto stream=layout.GeometrySlot();
        if(layout.Morph)Bindings[stream]={stream,48};
        Attributes[0]={0,stream,Format::Float3,layout.Morph?0u:layout.Position};
        Attributes[1]={1,stream,Format::Float3,layout.Morph?16u:layout.Normal};
        Attributes[2]={2,layout.Tint<0?1u:0u,Format::Float4,layout.Tint<0?0u:std::uint32_t(layout.Tint)};
        Attributes[3]={3,layout.UV<0?1u:0u,Format::Float2,layout.UV<0?
            std::uint32_t(offsetof(ShaderVertexDefaults,UV)):std::uint32_t(layout.UV)};
        desc.VertexBindings=Bindings;
        desc.VertexBindingCount=layout.InstanceSlot();
        desc.VertexAttributes=Attributes;
        std::uint32_t count=4;
        if(layout.Bones>=0) {
            const auto slot=layout.InstanceSlot();
            Bindings[slot]={slot,4,GRHI::VertexInputRate::Instance};
            ++desc.VertexBindingCount;
            Attributes[count++]={4,0,Format::UInt32x4,std::uint32_t(layout.Bones)};
            Attributes[count++]={5,0,Format::Float4,std::uint32_t(layout.Weights)};
            Attributes[count++]={6,slot,Format::UInt32,0};
        }
        if(layout.Tangent>=0)Attributes[count++]={7,stream,Format::Float4,layout.Morph?32u:std::uint32_t(layout.Tangent)};
        desc.VertexAttributeCount=count;
    }
};
}
