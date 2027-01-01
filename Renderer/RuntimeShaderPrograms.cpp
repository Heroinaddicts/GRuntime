#include "RuntimeRenderer.h"
#include "RuntimeMainDepth.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <cstring>
#include <set>
#include <stdexcept>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace {
using namespace GRuntime;
std::uint32_t ValueSize(ShaderValueType type) {
    switch(type) {
    case ShaderValueType::Float:case ShaderValueType::Int:case ShaderValueType::UInt:return 4;
    case ShaderValueType::Float2:return 8;
    case ShaderValueType::Float3:return 12;
    case ShaderValueType::Float4:return 16;
    }
    return 0;
}
bool HasSpotAtlas(const ShaderProgramData& program) {
    return std::any_of(program.Uniforms.begin(),program.Uniforms.end(),
        [](const auto& block){return block.Source==ShaderUniformSource::SpotShadow;});
}
bool ProgramValid(const ShaderProgramData& data,ShaderProgramStage stage,std::string& error,bool skin=false) {
    const auto fail=[&](const char* message){error=message;return false;};
    if(data.Stage!=stage||data.Codes.empty()||data.Codes.size()>8||data.Uniforms.size()>4||data.Textures.size()>16)
        return fail("Invalid prepared Shader program stage/counts");
    if(stage==ShaderProgramStage::Vertex&&!data.Textures.empty())return fail("Vertex texture sampling is not supported by this Runtime contract");
    std::set<std::string> names;
    for(std::size_t index=0;index<data.Textures.size();++index) {
        const auto& binding=data.Textures[index];
        if(binding.Dimension!=ShaderTextureDimension::Texture2D||binding.Slot!=index||binding.Name.empty()||!names.insert(binding.Name).second)
            return fail("Shader texture slots must be dense and property names unique");
    }
    bool hasFrame=false,hasCluster=false;
    for(std::size_t index=0;index<data.Uniforms.size();++index) {
        const auto& block=data.Uniforms[index];
        if(block.Slot!=index||!block.Size||block.Size%16||block.Size>16384||block.Members.size()>512)
            return fail("Invalid prepared Shader uniform slot/size");
        if(block.Source==ShaderUniformSource::Draw) {
            if(stage!=ShaderProgramStage::Vertex||index!=0||block.Size!=256||!block.Members.empty())
                return fail("GameSproutDraw requires Model, ViewProjection, NormalMatrix and ObjectToClip at vertex b0 (256 bytes)");
            continue;
        }
        if(block.Source==ShaderUniformSource::Frame) {
            if(hasFrame||block.Size!=64||!block.Members.empty())
                return fail("GameSproutFrame must contain four float4 values (64 bytes)");
            hasFrame=true;
            continue;
        }
        if(block.Source==ShaderUniformSource::Cluster) {
            if(stage!=ShaderProgramStage::Fragment||block.Size!=16||!block.Members.empty()||index+1!=data.Uniforms.size())
                return fail("Cluster requires one final 16-byte fragment block");
            hasCluster=true;
            continue;
        }
        if(block.Source==ShaderUniformSource::SpotShadow) {
            if(stage!=ShaderProgramStage::Fragment||block.Size!=464||!block.Members.empty()||
                index+2!=data.Uniforms.size()||data.Uniforms.back().Source!=ShaderUniformSource::Cluster||data.Textures.size()>=16)
                return fail("SpotShadow requires a 464-byte block before Cluster and a free texture slot");
            continue;
        }
        if(block.Source!=ShaderUniformSource::Material)return fail("Unknown Shader uniform source");
        names.clear();std::vector<bool> occupied(block.Size,false);
        for(const auto& member:block.Members) {
            const auto size=ValueSize(member.Type);
            if((member.IsColor&&member.Type!=ShaderValueType::Float4)||member.Name.empty()||!names.insert(member.Name).second||!size||member.Offset%4||
                member.Offset>block.Size||size>block.Size-member.Offset)
                return fail("Invalid prepared Shader material member layout");
            for(std::uint32_t byte=member.Offset;byte<member.Offset+size;++byte) {
                if(occupied[byte])return fail("Shader material uniform members overlap");
                occupied[byte]=true;
            }
        }
    }
    if(data.UsesTangent&&stage!=ShaderProgramStage::Vertex)return fail("Only a vertex program may request tangent input");
    if(skin&&data.StorageBufferCount!=2)return fail("Skinned vertex requires palette offsets and matrix storage");
    if(!skin&&data.StorageBufferCount!=(hasCluster?2u:0u))
        return fail("Cluster requires exactly two fragment storage buffers, static vertex and unlit programs require none");
    std::set<std::pair<ShaderProgramFormat,ShaderProgramPlatform>> formats;
    for(const auto& code:data.Codes) {
        if(code.EntryPoint.empty()||code.EntryPoint.size()>256||code.EntryPoint.find('\0')!=std::string::npos||
            code.Bytes.empty()||code.Bytes.size()>64u*1024u*1024u||
            static_cast<unsigned>(code.Format)>static_cast<unsigned>(ShaderProgramFormat::Metallib)||
            static_cast<unsigned>(code.Platform)>static_cast<unsigned>(ShaderProgramPlatform::IOSSimulator)||
            !formats.emplace(code.Format,code.Platform).second)
            return fail("Invalid prepared Shader platform code");
        if(code.Format==ShaderProgramFormat::MSL&&code.Bytes.back()!=0)return fail("MSL code must include its terminating NUL");
        if(code.Format==ShaderProgramFormat::SPIRV&&(code.Bytes.size()<20||code.Bytes.size()%4))
            return fail("SPIR-V bytecode is not a complete aligned module");
    }
    return true;
}
bool ValidatePasses(const ShaderRenderData& data,std::string& error) {
    const auto fail=[&](const char* message){error=message;return false;};
    if(data.Passes.empty()||data.Passes.size()>2||data.Passes[0].Name.empty()||data.Passes[0].LightMode!="ForwardPlus")
        return fail("Shader requires ForwardPlus as its first pass");
    const auto& color=data.Passes.front();
    if(static_cast<unsigned>(color.Cull)>2||static_cast<unsigned>(color.Blend)>2||static_cast<unsigned>(color.DepthCompare)>7)
        return fail("Invalid Shader render state");
    if(!ProgramValid(color.Vertex,ShaderProgramStage::Vertex,error)||
       !ProgramValid(color.Fragment,ShaderProgramStage::Fragment,error))return false;
    const auto& skin=color.SkinnedVertex;
    if(!skin.Codes.empty()) {
        if(!ProgramValid(skin,ShaderProgramStage::Vertex,error,true))return false;
        if(skin.Uniforms!=color.Vertex.Uniforms||skin.UsesTangent!=color.Vertex.UsesTangent)
            return fail("Skinned vertex must share Draw, material and tangent inputs with the static variant");
    } else if(skin.StorageBufferCount||!skin.Textures.empty()||!skin.Uniforms.empty()||skin.UsesTangent)
        return fail("Incomplete skinned vertex variant");
    const bool opaqueWriter=color.Blend==ShaderBlendMode::Opaque&&color.DepthWrite;
    // Equal in the second pass cannot identify the first of two coplanar
    // fragments. Replaying strict Less would incorrectly shade both.
    if(opaqueWriter&&color.DepthCompare==ShaderDepthCompare::Less)
        return fail("Opaque depth-writing ForwardPlus cannot use strict Less, use LessEqual with DepthOnly");
    // All opaque writers must participate in the prepass. A one-pass writer
    // could overwrite a nearer surface's depth before its Equal color test.
    if(!opaqueWriter)return data.Passes.size()==1||fail("Unexpected DepthOnly pass on a non-prepass surface");
    if(!color.DepthTest||color.DepthCompare!=ShaderDepthCompare::LessEqual)
        return fail("Opaque depth-writing ForwardPlus requires DepthTest and LessEqual");
    if(data.Passes.size()!=2)return fail("Opaque depth-writing ForwardPlus requires a DepthOnly pass");
    const auto& depth=data.Passes[1];
    if(depth.Name.empty()||depth.LightMode!="DepthOnly"||depth.Blend!=ShaderBlendMode::Opaque||
       !depth.DepthTest||!depth.DepthWrite||depth.DepthCompare!=color.DepthCompare||depth.Cull!=color.Cull)
        return fail("DepthOnly must match ForwardPlus depth and culling state");
    // Force the same position and vertex animation in both raster passes.
    if(depth.Vertex.Stage!=ShaderProgramStage::Vertex||!depth.Vertex.Textures.empty()||depth.Vertex.StorageBufferCount||
       depth.Vertex.Codes!=color.Vertex.Codes||depth.Vertex.Uniforms!=color.Vertex.Uniforms||
       depth.Vertex.UsesTangent!=color.Vertex.UsesTangent||depth.SkinnedVertex.Codes!=skin.Codes||
       depth.SkinnedVertex.Stage!=skin.Stage||depth.SkinnedVertex.Uniforms!=skin.Uniforms||
       !depth.SkinnedVertex.Textures.empty()||depth.SkinnedVertex.StorageBufferCount!=skin.StorageBufferCount||
       depth.SkinnedVertex.UsesTangent!=skin.UsesTangent)
        return fail("DepthOnly must reuse the ForwardPlus vertex program");
    if(!ProgramValid(depth.Fragment,ShaderProgramStage::Fragment,error))return false;
    if(depth.Fragment.StorageBufferCount)return fail("DepthOnly cannot read a cluster before it has been built");
    for(const auto& texture:depth.Fragment.Textures) {
        if(std::none_of(color.Fragment.Textures.begin(),color.Fragment.Textures.end(),
            [&](const auto& candidate){return candidate.Name==texture.Name;}))
            return fail("DepthOnly cannot introduce material textures");
    }
    for(const auto& block:depth.Fragment.Uniforms)for(const auto& member:block.Members) {
        bool found=false;
        for(const auto& source:color.Fragment.Uniforms)
            for(const auto& candidate:source.Members)
                if(member.Name==candidate.Name&&member.Type==candidate.Type&&member.IsColor==candidate.IsColor)found=true;
        if(!found)return fail("DepthOnly must use ForwardPlus material properties with matching types");
    }
    return true;
}
bool NativePlatform(const ShaderProgramCode& code) {
    if(code.Format!=ShaderProgramFormat::Metallib)return true;
#if defined(__APPLE__)
#if TARGET_OS_SIMULATOR
    return code.Platform==ShaderProgramPlatform::IOSSimulator;
#elif TARGET_OS_IPHONE
    return code.Platform==ShaderProgramPlatform::IOS;
#else
    return code.Platform==ShaderProgramPlatform::MacOS;
#endif
#else
    return false;
#endif
}
GRHI::IShader* CreateProgram(GRHI::IDevice& device,const ShaderProgramData& program) {
    std::vector<GRHI::ShaderCode> codes;
    for(const auto& source:program.Codes) {
        if(!NativePlatform(source))continue;
        GRHI::ShaderCode code;
        switch(source.Format) {
        case ShaderProgramFormat::SPIRV:code.Format=GRHI::ShaderCodeFormat::SPIRV;break;
        case ShaderProgramFormat::MSL:code.Format=GRHI::ShaderCodeFormat::MSL;break;
        case ShaderProgramFormat::DXIL:code.Format=GRHI::ShaderCodeFormat::DXIL;break;
        case ShaderProgramFormat::Metallib:code.Format=GRHI::ShaderCodeFormat::Metallib;break;
        }
        code.Data=source.Bytes.data();code.DataSize=source.Bytes.size();code.EntryPoint=source.EntryPoint.c_str();
        code.SamplerCount=static_cast<std::uint32_t>(program.Textures.size())+(HasSpotAtlas(program)?1u:0u);
        code.StorageBufferCount=program.StorageBufferCount;
        code.UniformBufferCount=static_cast<std::uint32_t>(program.Uniforms.size());codes.push_back(code);
    }
    GRHI::ShaderDesc description;
    description.Stage=program.Stage==ShaderProgramStage::Vertex?GRHI::ShaderStage::Vertex:GRHI::ShaderStage::Fragment;
    description.Codes=codes.data();description.CodeCount=codes.size();
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/create_material_shader");
    return device.CreateShader(description);
}
}

namespace GRuntime {
Renderer::ShaderGPU* Renderer::Shader(const ResourceReference& reference) {
    auto [position,inserted]=_UserShaders.try_emplace(ResourceKey(reference));auto& entry=position->second;
    if(inserted) {
        try {
            entry.ResourceRevision=_Resources.GetResourceRevision(reference);
            if(_Resources.LoadShader(reference,entry.Data,entry.Error)&&ValidatePasses(entry.Data,entry.Error)) {
                const auto& pass=entry.Data.Passes.front();
                entry.Vertex.reset(CreateProgram(_Device,pass.Vertex));
                if(entry.Vertex)entry.Fragment.reset(CreateProgram(_Device,pass.Fragment));
                const bool prepass=entry.Data.Passes.size()==2;
                if(prepass&&entry.Fragment)entry.DepthFragment.reset(CreateProgram(_Device,entry.Data.Passes[1].Fragment));
                entry.Loaded=entry.Vertex&&entry.Fragment&&(!prepass||entry.DepthFragment);
                if(!entry.Loaded)entry.Error=DeviceError("Create prepared user Shader program");
            }
        }catch(const std::exception& failure){entry.Error=failure.what();}
        catch(...){entry.Error="Resource provider threw while loading Shader";}
        if(!entry.Loaded){entry.Vertex.reset();entry.Fragment.reset();entry.DepthFragment.reset();}
    }
    if(!entry.Loaded){Diagnostic("Shader "+reference.Guid+"_"+std::to_string(reference.LocalID)+": "+entry.Error);return nullptr;}
    return &entry;
}

bool Renderer::PrepareSkinnedShader(ShaderGPU& shader) {
    if(!shader.SkinnedVertex)shader.SkinnedVertex.reset(CreateProgram(_Device,shader.Data.Passes.front().SkinnedVertex));
    return shader.SkinnedVertex!=nullptr;
}

void Renderer::SetCoverageBlend(GRHI::GraphicsPipelineDesc& desc) {
    // Preserve vertex deformation, culling and arbitrary fragment discard.
    // Each surviving sample squares the target independently of shader RGB
    // and alpha. The diagnostic pass decodes this monotonically decreasing value.
    desc.DepthFormat=GRHI::TextureFormat::Unknown;
    desc.DepthTest=desc.DepthWrite=false;
    desc.Blend=GRHI::BlendMode::Custom;
    desc.SourceColorFactor=GRHI::BlendFactor::Zero;
    desc.DestinationColorFactor=GRHI::BlendFactor::DestinationColor;
    desc.SourceAlphaFactor=GRHI::BlendFactor::Zero;
    desc.DestinationAlphaFactor=GRHI::BlendFactor::One;
}

GRHI::IGraphicsPipeline* Renderer::ShaderPipeline(const ResourceReference& reference,ShaderGPU& shader,
    GRHI::TextureFormat format,bool negative,const ShaderVertexLayout& layout,bool depthOnly,bool overdraw) {
    if(depthOnly)format=GRHI::TextureFormat::Unknown;
    ShaderPipelineKey key{reference.Guid,reference.LocalID,format,negative,depthOnly,overdraw,layout};
    if(const auto found=_ShaderPipelines.find(key);found!=_ShaderPipelines.end())return found->second;
    const auto& pass=shader.Data.Passes[depthOnly?1:0];
    ShaderVertexInput input;
    GRHI::GraphicsPipelineDesc description;
    description.VertexShader=layout.Bones>=0?shader.SkinnedVertex.get():shader.Vertex.get();
    description.FragmentShader=depthOnly?shader.DepthFragment.get():shader.Fragment.get();
    description.ColorFormat=format;
    input.Describe(layout,description);
    switch(pass.Cull){case ShaderCullMode::Off:description.Cull=GRHI::CullMode::None;break;case ShaderCullMode::Front:description.Cull=GRHI::CullMode::Front;break;case ShaderCullMode::Back:description.Cull=GRHI::CullMode::Back;break;}
    switch(pass.Blend){case ShaderBlendMode::Opaque:description.Blend=GRHI::BlendMode::Opaque;break;case ShaderBlendMode::Alpha:description.Blend=GRHI::BlendMode::Alpha;break;case ShaderBlendMode::PremultipliedAlpha:description.Blend=GRHI::BlendMode::PremultipliedAlpha;break;}
    description.Winding=negative?GRHI::FrontFace::CounterClockwise:GRHI::FrontFace::Clockwise;
    description.DepthFormat=GRHI::TextureFormat::D32_Float;description.DepthTest=pass.DepthTest;description.DepthWrite=pass.DepthWrite;
    description.DepthCompare=layout.Shadow?GRHI::CompareOp::LessEqual:MainDepth::Compare(pass.DepthCompare);
    if(layout.TwoSided)description.Cull=GRHI::CullMode::None;
    if(!depthOnly&&shader.DepthFragment) {
        description.DepthWrite=false;
        description.DepthCompare=GRHI::CompareOp::Equal;
    }
    if(overdraw)SetCoverageBlend(description);
    if(!layout.Stride) {
        auto*& vertex=_Shaders[static_cast<unsigned>(PreviewShader::SkyVertex)];
        if(!vertex)vertex=CreatePreviewShader(_Device,PreviewShader::SkyVertex);
        if(!vertex){Diagnostic(DeviceError("Create environment overlay sky vertex"));return nullptr;}
        description.VertexShader=vertex;
        description.Cull=GRHI::CullMode::None;
        description.DepthTest=description.DepthWrite=false;
    }
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/create_material_pipeline");
    auto* pipeline=_Device.CreateGraphicsPipeline(description);
    if(!pipeline){Diagnostic(DeviceError("Create user Shader graphics pipeline"));return nullptr;}
    try {_ShaderPipelines.emplace(std::move(key),pipeline);}catch(...){delete pipeline;throw;}
    return pipeline;
}
}
