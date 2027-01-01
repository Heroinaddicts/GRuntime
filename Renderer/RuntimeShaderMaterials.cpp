#include "RuntimeRenderer.h"
#include "RuntimeRenderResourceCache.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

namespace {
using namespace GRuntime;
unsigned Components(ShaderValueType type) {
    switch(type){case ShaderValueType::Float:return 1;case ShaderValueType::Float2:return 2;
    case ShaderValueType::Float3:return 3;case ShaderValueType::Float4:return 4;default:return 0;}
}
bool PackBlock(const ShaderUniformBlock& block,const MaterialRenderData& material,std::vector<std::uint8_t>& bytes,std::string& error) {
    bytes.assign(block.Size,0);
    for(const auto& member:block.Members) {
        const auto found=std::find_if(material.Properties.begin(),material.Properties.end(),[&](const auto& value){return value.Name==member.Name;});
        if(found==material.Properties.end()||found->Type!=member.Type||found->IsColor!=member.IsColor){error="Material property is missing or has the wrong Shader type: "+member.Name;return false;}
        auto* target=bytes.data()+member.Offset;
        if(member.Type==ShaderValueType::Int)std::memcpy(target,&found->Integer,4);
        else if(member.Type==ShaderValueType::UInt)std::memcpy(target,&found->Unsigned,4);
        else {
            const auto count=Components(member.Type);
            for(unsigned index=0;index<count;++index)if(!std::isfinite(found->Numbers[index])){error="Material property is nonfinite: "+member.Name;return false;}
            std::memcpy(target,found->Numbers,count*4);
        }
    }
    return true;
}
bool PackEnvironmentValue(std::uint8_t* target,ShaderValueType type,const EnvironmentValue& value) {
    if(type==ShaderValueType::Float) {
        if(const auto* scalar=std::get_if<float>(&value)) {
            std::memcpy(target,scalar,sizeof(float));
            return true;
        }
    } else if(type==ShaderValueType::Float3) {
        if(const auto* vector=std::get_if<Vector3>(&value)) {
            const float data[]{vector->X,vector->Y,vector->Z};
            std::memcpy(target,data,sizeof(data));
            return true;
        }
    } else if(type==ShaderValueType::Float4) {
        if(const auto* color=std::get_if<Color>(&value)) {
            const float data[]{color->R,color->G,color->B,color->A};
            std::memcpy(target,data,sizeof(data));
            return true;
        }
    } else if(type==ShaderValueType::Int||type==ShaderValueType::UInt) {
        if(const auto* enabled=std::get_if<bool>(&value)) {
            const std::uint32_t data=*enabled?1:0;
            std::memcpy(target,&data,sizeof(data));
            return true;
        }
    }
    return false;
}
}

namespace GRuntime {
bool Renderer::PrepareShaderMaterial(Material& material,ShaderGPU& shader) {
    if(material.ShaderAttempted) {
        if(!material.BoundShader)Diagnostic(material.Error);
        return material.BoundShader!=nullptr;
    }
    material.ShaderAttempted=true;
    const auto fail=[&](const std::string& error){material.Error=error;Diagnostic(error);return false;};
    if(material.Data.Properties.size()>512||material.Data.Textures.size()>64)return fail("Prepared material has too many properties");
    std::set<std::string> names;
    for(const auto& value:material.Data.Properties)if(value.Name.empty()||!names.insert(value.Name).second)
        return fail("Prepared material has duplicate or empty property names");
    names.clear();
    for(const auto& value:material.Data.Textures)if(value.Name.empty()||!names.insert(value.Name).second||
        (value.Texture.Guid.empty()!=(value.Texture.LocalID==0)))return fail("Prepared material has invalid texture identities");
    // Keep the custom shader's blend and sampling semantics while a texture
    // is pending. Resolve bindings before packing and retry when it publishes.
    if(_TexturePrefetchEnabled) {
        bool pending=false;
        for(const auto& binding:shader.Data.Passes[0].Fragment.Textures) {
            const auto found=std::find_if(material.Data.Textures.begin(),material.Data.Textures.end(),
                [&](const auto& value){return value.Name==binding.Name;});
            if(found!=material.Data.Textures.end())pending|=PrefetchTexture(found->Texture,true);
        }
        if(pending){material.ShaderAttempted=false;return false;}
    }
    const auto pack=[&](const ShaderProgramData& program,std::vector<BoundUniform>& output) {
        for(const auto& block:program.Uniforms) {
            if(block.Source!=ShaderUniformSource::Material)continue;
            BoundUniform uniform;uniform.Slot=block.Slot;
            if(!PackBlock(block,material.Data,uniform.Bytes,material.Error))return false;
            output.push_back(std::move(uniform));
        }
        return true;
    };
    const auto& pass=shader.Data.Passes[0];
    if(!pack(pass.Vertex,material.VertexUniforms)||!pack(pass.Fragment,material.FragmentUniforms))return fail(material.Error);
    for(const auto& binding:pass.Fragment.Textures) {
        const auto found=std::find_if(material.Data.Textures.begin(),material.Data.Textures.end(),[&](const auto& value){return value.Name==binding.Name;});
        if(found==material.Data.Textures.end())return fail("Material texture property is missing: "+binding.Name);
        TextureGPU* texture=nullptr;
        if(!found->Texture.Guid.empty()) {
            texture=Texture(found->Texture);
            if(!texture)return fail("Material texture could not be loaded: "+binding.Name);
        }
        material.ShaderTextures.push_back(texture);
    }
    if(shader.DepthFragment) {
        const auto& depth=shader.Data.Passes[1].Fragment;
        if(!pack(depth,material.DepthUniforms))return fail(material.Error);
        // The depth compiler may eliminate textures or assign different
        // slots. Share resolved textures by property identity, never by slot.
        for(const auto& binding:depth.Textures) {
            const auto source=std::find_if(pass.Fragment.Textures.begin(),pass.Fragment.Textures.end(),
                [&](const auto& value){return value.Name==binding.Name;});
            if(source==pass.Fragment.Textures.end())return fail("Unknown DepthOnly texture: "+binding.Name);
            material.DepthTextures.push_back(material.ShaderTextures[source->Slot]);
        }
    }
    material.BoundShader=&shader;return true;
}

bool Renderer::DrawShaderMaterial(GRHI::IRenderPass& target,const Material& material,ShaderGPU& shader,const MeshGPU& mesh,
    const ResourceReference& shaderReference,const MeshSection& section,const DrawObject& object,const MeshProjection& projection,
    GRHI::TextureFormat format,bool depthOnly,bool overdraw,bool shadow) {
    if(depthOnly&&!shader.DepthFragment)return Fail("Missing DepthOnly program in depth submission");
    ShaderVertexLayout layout(mesh.Data);
    layout.Morph=bool(object.Shape);
    layout.Shadow=shadow;
    layout.TwoSided=shadow&&object.ShadowMode==ShadowCastingMode::TwoSided;
    if(shader.Data.Passes.front().Vertex.UsesTangent) {
        if(mesh.Data.TangentOffset<0)return Fail("User Shader requires tangent data");
        layout.Tangent=mesh.Data.TangentOffset;
    }
    if(object.Skinned) {
        if(!shader.SkinnedVertex||!_SingleInstanceIndicesBuffer||!_SkinPaletteOffsetsBuffer||!_SkinPaletteBuffer)
            return Fail("Missing skinned user Shader program or palette");
        layout.Bones=mesh.Data.BoneIndicesOffset;layout.Weights=mesh.Data.BoneWeightsOffset;
    }
    if(!mesh.Buffer||!layout.Stride||(layout.NeedsDefaults()&&!_ResourceCache.ShaderDefaults))
        return Fail("Missing resident user Shader vertex input");
    auto* pipeline=ShaderPipeline(shaderReference,shader,format,object.Negative,layout,depthOnly,overdraw);if(!pipeline)return false;
    target.SetPipeline(pipeline);
    if(!layout.Morph||layout.ExtraStream())target.SetVertexBuffer(0,mesh.Buffer);
    if(layout.Morph)target.SetVertexBuffer(layout.GeometrySlot(),object.Shape->Output.get());
    if(object.Skinned) {
        target.SetVertexBuffer(layout.InstanceSlot(),_SingleInstanceIndicesBuffer,std::size_t(object.ResidentSlot())*4);
        target.SetVertexStorageBuffer(0,_SkinPaletteOffsetsBuffer);
        target.SetVertexStorageBuffer(1,_SkinPaletteBuffer);
    }
    if(layout.NeedsDefaults())target.SetVertexBuffer(1,_ResourceCache.ShaderDefaults.get());
    target.SetIndexBuffer(mesh.Buffer,GRHI::IndexFormat::UInt32,static_cast<std::size_t>(mesh.Data.IndexOffset));
    auto frame=_ShaderFrame;
    for(const auto& light:_SceneLights)if(light.CullingMask&(std::uint32_t{1}<<object.Layer)) {
        frame.MainLightDirection={light.TowardsLight.X,light.TowardsLight.Y,light.TowardsLight.Z,1};
        frame.MainLightColor={light.Radiance.R,light.Radiance.G,light.Radiance.B,1};
        break;
    }
    bool animated=false;
    for(const auto& block:shader.Data.Passes[0].Vertex.Uniforms)if(block.Source==ShaderUniformSource::Draw) {
        const struct {Mat4 Model,ViewProjection,Normal,ObjectToClip;} draw{
            RenderSpace::GpuMatrix(object.WorldModel),RenderSpace::GpuMatrix(projection.AbsoluteWorldToClip),
            object.Normal,projection.ObjectToClip(object.WorldModel)};
        static_assert(sizeof(draw)==256);
        target.SetVertexUniform(block.Slot,&draw,sizeof(draw));
    }
    for(const auto& block:shader.Data.Passes[0].Vertex.Uniforms)if(block.Source==ShaderUniformSource::Frame) {
        target.SetVertexUniform(block.Slot,&frame,sizeof(frame));animated=true;
    }
    const auto& pixel=shader.Data.Passes[depthOnly?1:0].Fragment;
    for(const auto& block:pixel.Uniforms) {
        if(block.Source==ShaderUniformSource::Frame) {
            target.SetFragmentUniform(block.Slot,&frame,sizeof(frame));animated=true;
        } else if(block.Source==ShaderUniformSource::Cluster) {
            BindClusterLights(target,object,shader.DepthFragment!=nullptr,block.Slot);
        } else if(block.Source==ShaderUniformSource::SpotShadow) {
            // A reflection uses its own camera and remapped matrices, but the
            // shadow image and sampler still belong to the primary view.
            const auto& source=_PlanarShadowSource?*_PlanarShadowSource:*this;
            const auto eye=_Space.Point(projection.Eye);
            const struct {Vector4 Eye;SpotShadowUniform Shadows;} shadows{{eye.X,eye.Y,eye.Z,1},_SpotShadowUniform};
            static_assert(sizeof(shadows)==464);
            target.SetFragmentUniform(block.Slot,&shadows,sizeof(shadows));
            target.SetFragmentTextureSampler(static_cast<std::uint32_t>(pixel.Textures.size()),
                source._SpotShadowCount?source._SpotShadowAtlas:_White,source._ShadowSampler?source._ShadowSampler:_DefaultSampler);
        }
    }
    for(const auto& uniform:material.VertexUniforms)target.SetVertexUniform(uniform.Slot,uniform.Bytes.data(),uniform.Bytes.size());
    const auto& uniforms=depthOnly?material.DepthUniforms:material.FragmentUniforms;
    for(const auto& uniform:uniforms)target.SetFragmentUniform(uniform.Slot,uniform.Bytes.data(),uniform.Bytes.size());
    const auto& textures=depthOnly?material.DepthTextures:material.ShaderTextures;
    for(std::size_t slot=0;slot<textures.size();++slot) {
        auto* texture=textures[slot];
        target.SetFragmentTextureSampler(static_cast<std::uint32_t>(slot),texture?texture->Texture:_White,texture?texture->Sampler:_DefaultSampler);
    }
    target.DrawIndexed(section.IndexCount,1,section.FirstIndex);
    _Statistics.RequiresContinuousRendering=_Statistics.RequiresContinuousRendering||animated;
    return true;
}

void Renderer::DrawEnvironmentSkyOverlays(GRHI::IRenderPass& target,const FrameView& view,
    GRHI::TextureFormat format,const SkyVertexParameters& vertex) {
    auto frame=_ShaderFrame;
    for(const auto& light:_SceneLights)if(light.CullingMask&view.Camera.Projection.CullingMask) {
        frame.MainLightDirection={light.TowardsLight.X,light.TowardsLight.Y,light.TowardsLight.Z,1};
        frame.MainLightColor={light.Radiance.R,light.Radiance.G,light.Radiance.B,1};
        break;
    }
    std::vector<std::uint8_t> overrideBytes;
    for(const auto& effect:_Environment.Effects) {
        if(effect.Stage!=EnvironmentEffectStage::SkyOverlay||(_PlanarShadowSource&&!effect.Reflections))continue;
        auto* material=MaterialData(effect.Material);
        if(!material||!material->Loaded)continue;
        const auto& shaderReference=material->Data.Shader;
        if(shaderReference.Guid.empty()) {
            Diagnostic("Environment sky overlay has no programmable shader: "+effect.Id);
            continue;
        }
        auto* shader=Shader(shaderReference);
        if(!shader||!PrepareShaderMaterial(*material,*shader))continue;
        if(shader->Data.Passes.front().Fragment.StorageBufferCount) {
            Diagnostic("Environment sky overlay cannot read surface clusters: "+effect.Id);
            continue;
        }
        auto* pipeline=ShaderPipeline(shaderReference,*shader,format,false,{});
        if(!pipeline)continue;
        target.SetPipeline(pipeline);
        target.SetVertexUniform(0,&vertex,sizeof(vertex));

        const auto& pixel=shader->Data.Passes.front().Fragment;
        for(const auto& block:pixel.Uniforms) {
            if(block.Source==ShaderUniformSource::Frame) {
                target.SetFragmentUniform(block.Slot,&frame,sizeof(frame));
                _Statistics.RequiresContinuousRendering=true;
                continue;
            }
            const auto uniform=std::find_if(material->FragmentUniforms.begin(),material->FragmentUniforms.end(),
                [&](const auto& bound){return bound.Slot==block.Slot;});
            if(uniform==material->FragmentUniforms.end())continue;
            overrideBytes.clear();
            for(const auto& member:block.Members) {
                const auto value=std::find_if(_Environment.Values.begin(),_Environment.Values.end(),[&](const auto& field) {
                    return field.Target==effect.Id&&field.Parameter==member.Name;
                });
                if(value==_Environment.Values.end())continue;
                if(overrideBytes.empty())overrideBytes=uniform->Bytes;
                if(!PackEnvironmentValue(overrideBytes.data()+member.Offset,member.Type,value->Value))
                    Diagnostic("Environment sky shader uniform type does not match: "+effect.Id+"."+member.Name);
            }
            const auto& bytes=overrideBytes.empty()?uniform->Bytes:overrideBytes;
            target.SetFragmentUniform(block.Slot,bytes.data(),bytes.size());
        }
        for(const auto& binding:pixel.Textures) {
            auto* texture=material->ShaderTextures[binding.Slot];
            if(const auto* value=FindEnvironmentValue<ResourceReference>(_Environment,effect.Id,binding.Name)) {
                if(value->Guid.empty())texture=nullptr;
                else if(!_TexturePrefetchEnabled||!PrefetchTexture(*value,true))texture=Texture(*value);
            }
            target.SetFragmentTextureSampler(binding.Slot,texture?texture->Texture:_White,
                texture?texture->Sampler:_DefaultSampler);
        }
        target.Draw(3);
        ++_Statistics.DrawCalls;
        ++_Statistics.Triangles;
    }
}
}
