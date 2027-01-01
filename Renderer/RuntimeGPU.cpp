#include "RuntimeRenderer.h"
#include "RuntimeMainDepth.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <vector>

namespace GRuntime {
GRHI::IBuffer* Renderer::SkinVertexInput(PipelineKey& key,const MeshGPU& mesh) const {
    const auto& stream=mesh.PackedSkinVertices;
    if(!stream.Buffer) {
        key.BoneIndices=mesh.Data.BoneIndicesOffset;
        key.BoneWeights=mesh.Data.BoneWeightsOffset;
        return mesh.Buffer;
    }
    key.Stride=stream.Stride;
    key.Position=0;
    if(!key.Shadow||key.MaskedShadow) {
        key.Normal=12;
        key.Color=stream.Color;
        key.UV=stream.UV;
    }
    key.BoneIndices=stream.BoneIndices;
    key.BoneWeights=stream.BoneWeights;
    key.BoneIndexFormat=GRHI::VertexFormat::UInt8x4;
    return stream.Buffer.get();
}

bool Renderer::InitializeSamples() {
    if(!_White) {
        const std::uint8_t pixels[]={255,255,255,255};
        GRHI::TextureDesc description;description.Width=1;description.Height=1;
        GRHI::TextureInitialData initial{pixels,sizeof(pixels),0};
        _White=_Device.CreateTexture(description,&initial);
        if(!_White) return Fail(DeviceError("Create untextured white sample"));
    }
    if(!_DefaultSampler) {
        _DefaultSampler=_Device.CreateSampler({});
        if(!_DefaultSampler) return Fail(DeviceError("Create default Runtime sampler"));
    }
    return true;
}
bool Renderer::Initialize() {
    static_assert(sizeof(DrawUniform)==272,"Shader draw uniform must match std140 layout");
    static_assert(SkinUniformBoneCount==128&&sizeof(SkinUniform)==8192,"Shader skin uniform must match 128 column-major matrices");
    static_assert(sizeof(InstanceVertex)==128,"Instanced vertex data must contain two column-major matrices");
    const PreviewShader kinds[]={PreviewShader::MeshVertex,PreviewShader::MeshNoUVVertex,PreviewShader::MeshNoColorVertex,
        PreviewShader::MeshNoUVNoColorVertex,PreviewShader::MeshFragment,PreviewShader::GridVertex,PreviewShader::GridFragment,
        PreviewShader::SkinnedMeshVertex,PreviewShader::SkinnedMeshNoUVVertex,PreviewShader::SkinnedMeshNoColorVertex,PreviewShader::SkinnedMeshNoUVNoColorVertex};
    for(std::size_t index=0;index<7;++index) if(!_Shaders[index]) {
        _Shaders[index]=CreatePreviewShader(_Device,kinds[index]);
        if(!_Shaders[index]) return Fail(DeviceError("Create embedded Runtime preview shader"));
    }
    if(!InitializeSamples()) return false;
    if(!_Grid) {
        struct Vertex {Vector3 Position;Color Tint;};
        static_assert(sizeof(Vertex)==28);
        std::vector<Vertex> vertices;
        vertices.reserve(404);
        for(int coordinate=-50;coordinate<=50;++coordinate) {
            const Color gray=coordinate%10==0?Color{0.24f,0.27f,0.31f}:Color{0.15f,0.17f,0.20f};
            const Color x=coordinate==0?Color{0.60f,0.19f,0.17f}:gray;
            const Color z=coordinate==0?Color{0.17f,0.32f,0.65f}:gray;
            vertices.push_back({{-50,0,float(coordinate)},x});vertices.push_back({{50,0,float(coordinate)},x});
            vertices.push_back({{float(coordinate),0,-50},z});vertices.push_back({{float(coordinate),0,50},z});
        }
        GRHI::BufferDesc description;description.Size=vertices.size()*sizeof(Vertex);description.Usage=GRHI::BufferUsage::Vertex;
        GRHI::BufferInitialData initial{vertices.data(),description.Size};
        _Grid=_Device.CreateBuffer(description,&initial);
        if(!_Grid) return Fail(DeviceError("Create Runtime reference grid"));
        _GridVertices=static_cast<std::uint32_t>(vertices.size());
    }
    return true;
}
GRHI::IGraphicsPipeline* Renderer::Pipeline(const PipelineKey& key) {
    const auto found=_Pipelines.find(key);
    if(found!=_Pipelines.end()) return found->second;
    // Only the cold path records CPU preparation. GPU pass timestamps
    // cannot account for host/driver work before a pipeline is submitted.
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/prepare_builtin_pipeline");
    GRHI::VertexBindingDesc bindings[4];bindings[0].Binding=0;bindings[0].Stride=key.Grid?28:key.Stride;
    bindings[1].Binding=1;bindings[1].Stride=sizeof(std::uint32_t);bindings[1].Rate=GRHI::VertexInputRate::Instance;
    GRHI::VertexAttributeDesc attributes[12];
    const auto stream=key.MorphSlot();
    if(key.Morph)bindings[stream]={stream,48,GRHI::VertexInputRate::Vertex};
    attributes[0]={0,stream,GRHI::VertexFormat::Float3,key.Grid||key.Morph?0:key.Position};
    std::size_t count=1;
    if(key.Grid) attributes[count++]={1,0,GRHI::VertexFormat::Float4,12};
    else {
        if(!key.Shadow||key.MaskedShadow) {
            attributes[count++]={1,stream,GRHI::VertexFormat::Float3,key.Morph?16:key.Normal};
            if(key.Color>=0) attributes[count++]={2,0,GRHI::VertexFormat::Float4,static_cast<std::uint32_t>(key.Color)};
            if(key.UV>=0) attributes[count++]={3,0,GRHI::VertexFormat::Float2,static_cast<std::uint32_t>(key.UV)};
        }
        if(key.BoneIndices>=0) {
            attributes[count++]={4,0,key.BoneIndexFormat,static_cast<std::uint32_t>(key.BoneIndices)};
            attributes[count++]={5,0,GRHI::VertexFormat::Float4,static_cast<std::uint32_t>(key.BoneWeights)};
        }
    }
    const bool skinned=key.BoneIndices>=0;
    if(key.Instanced)attributes[count++]={skinned?6u:4u,1,GRHI::VertexFormat::UInt32,0};
    if(key.Tinted) {
        const auto slot=key.TintSlot();
        bindings[slot]={slot,sizeof(Color),GRHI::VertexInputRate::Instance};
        attributes[count++]={skinned?7u:5u,slot,GRHI::VertexFormat::Float4,0};
    }
    const std::size_t variant=key.Color<0?(key.UV<0?3:2):(key.UV<0?1:0);
    const auto shadowVertex=key.Instanced?
        (skinned?PreviewShader::InstancedSkinnedShadowVertex:PreviewShader::InstancedShadowVertex):
        (skinned?PreviewShader::SkinnedShadowVertex:PreviewShader::ShadowVertex);
    const auto meshVertex=key.Tinted?
        (skinned?PreviewShader::TintedInstancedSkinnedMeshVertex:PreviewShader::TintedInstancedMeshVertex):key.Instanced?
        (skinned?PreviewShader::InstancedSkinnedMeshVertex:PreviewShader::InstancedMeshVertex):
        (skinned?PreviewShader::SkinnedMeshVertex:PreviewShader::MeshVertex);
    const std::size_t shader=key.Grid?static_cast<std::size_t>(PreviewShader::GridVertex):
        (key.Shadow&&!key.MaskedShadow?static_cast<std::size_t>(shadowVertex):static_cast<std::size_t>(meshVertex)+variant);
    if(!_Shaders[shader]) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/create_builtin_vertex");
        _Shaders[shader]=CreatePreviewShader(_Device,static_cast<PreviewShader>(shader));
        if(!_Shaders[shader]) {Fail(DeviceError("Create Runtime mesh vertex shader"));return nullptr;}
    }
    GRHI::GraphicsPipelineDesc description;
    const std::size_t fragment=key.Overdraw?static_cast<std::size_t>(PreviewShader::OverdrawFragment):
        key.Prepass?static_cast<std::size_t>(key.MaskedShadow?PreviewShader::MaskedShadowFragment:PreviewShader::ShadowFragment):
        key.MaskedShadow?static_cast<std::size_t>(PreviewShader::MaskedShadowFragment):
        key.Shadow?static_cast<std::size_t>(PreviewShader::ShadowFragment):
        key.Grid?static_cast<std::size_t>(PreviewShader::GridFragment):
        key.MappedLit?static_cast<std::size_t>(key.SpatialLighting?PreviewShader::LitMappedSpatialFragment:
            key.EnvironmentReflections?PreviewShader::LitMappedEnvironmentFragment:PreviewShader::LitMappedFragment):
        key.SpatialLighting?static_cast<std::size_t>(PreviewShader::LitSpatialFragment):
        key.EnvironmentReflections?static_cast<std::size_t>(PreviewShader::LitEnvironmentFragment):
        key.Lit?static_cast<std::size_t>(PreviewShader::LitFragment):
        static_cast<std::size_t>(key.TerrainOverlay?PreviewShader::TerrainPreviewFragment:PreviewShader::MeshFragment);
    if(!_Shaders[fragment]) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/create_builtin_fragment");
        _Shaders[fragment]=CreatePreviewShader(_Device,static_cast<PreviewShader>(fragment));
        if(!_Shaders[fragment]) {Fail(DeviceError("Create Runtime mesh fragment shader"));return nullptr;}
    }
    description.VertexShader=_Shaders[shader];description.FragmentShader=_Shaders[fragment];
    description.ColorFormat=(key.Shadow||key.Prepass)?GRHI::TextureFormat::Unknown:key.Format;description.Primitive=key.Grid&&!key.DebugTriangles?GRHI::PrimitiveType::LineList:GRHI::PrimitiveType::TriangleList;
    if((key.Grid&&!key.Shadow)||key.TerrainOverlay)description.Blend=GRHI::BlendMode::Alpha;
    description.Cull=key.Grid || key.DoubleSided?GRHI::CullMode::None:GRHI::CullMode::Back;
    description.Winding=key.Negative?GRHI::FrontFace::CounterClockwise:GRHI::FrontFace::Clockwise;
    description.VertexBindings=bindings;description.VertexBindingCount=(key.Instanced?2:1)+(stream?1:0)+key.Tinted;
    description.VertexAttributes=attributes;description.VertexAttributeCount=count;
    // The depth-only grid shader variant replaces each pixel in a shadow repair viewport.
    const bool clearsShadow=key.Grid&&key.Shadow;
    description.DepthFormat=GRHI::TextureFormat::D32_Float;description.DepthTest=key.DepthTest;description.DepthWrite=!key.Grid||clearsShadow;
    description.DepthCompare=clearsShadow?GRHI::CompareOp::Always:
        key.Shadow?GRHI::CompareOp::LessEqual:MainDepth::NearerEqual;
    if(!key.Grid&&!key.Shadow&&!key.Prepass&&!key.Overdraw) {
        description.DepthWrite=false;
        description.DepthCompare=GRHI::CompareOp::Equal;
    }
    if(key.Overdraw)SetCoverageBlend(description);
    GAMESPROUT_FRAME_COUNT(Runtime,"pipeline/vertex",shader);
    GAMESPROUT_FRAME_COUNT(Runtime,"pipeline/fragment",fragment);
    GAMESPROUT_FRAME_COUNT(Runtime,"pipeline/stride",key.Stride);
    GAMESPROUT_FRAME_COUNT(Runtime,"pipeline/mapped",key.MappedLit);
    GAMESPROUT_FRAME_COUNT(Runtime,"pipeline/prepass",key.Prepass);
    GAMESPROUT_FRAME_COUNT(Runtime,"pipeline/instanced",key.Instanced);
    GAMESPROUT_FRAME_COUNT(Runtime,"pipeline/terrain_overlay",key.TerrainOverlay);
    auto [position,inserted]=_Pipelines.emplace(key,nullptr);
    {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/create_builtin_pipeline");
        position->second=_Device.CreateGraphicsPipeline(description);
    }
    if(!position->second) {_Pipelines.erase(position);Fail(DeviceError("Create Runtime graphics pipeline"));return nullptr;}
    return position->second;
}
GRHI::ITexture* Renderer::DepthTarget(std::uint32_t width,std::uint32_t height) {
    const auto key=std::make_pair(width,height);
    auto found=_Depths.find(key);
    if(found!=_Depths.end()) {found->second.LastUsed=_Frame;return found->second.Texture;}
    GRHI::TextureDesc description;description.Width=width;description.Height=height;
    description.Format=GRHI::TextureFormat::D32_Float;description.Usage=GRHI::TextureUsage::DepthStencilTarget|GRHI::TextureUsage::Sampled;
    if(_Depths.size()>=4) {
        auto oldest=std::min_element(_Depths.begin(),_Depths.end(),[](const auto& left,const auto& right) {return left.second.LastUsed<right.second.LastUsed;});
        delete oldest->second.Texture;_Depths.erase(oldest);
    }
    auto [position,inserted]=_Depths.emplace(key,Depth{});
    position->second.Texture=_Device.CreateTexture(description);
    position->second.LastUsed=_Frame;
    if(!position->second.Texture) {_Depths.erase(position);Fail(DeviceError("Create Runtime depth target"));return nullptr;}
    return position->second.Texture;
}
bool Renderer::DrawGrid(GRHI::IRenderPass& pass,const Mat4& viewProjection,GRHI::TextureFormat format) {
    PipelineKey key;key.Format=format;key.Grid=true;
    auto* pipeline=Pipeline(key);if(!pipeline) return false;
    DrawUniform uniform;uniform.ViewProjection=viewProjection;
    pass.SetPipeline(pipeline);pass.SetVertexBuffer(0,_Grid,0);
    pass.SetVertexUniform(0,&uniform,sizeof(uniform));pass.Draw(_GridVertices);
    ++_Statistics.DrawCalls;return true;
}
}
