#include "RuntimeShaders.h"
#include "Shaders/GeneratedShaders.h"
#include "Shaders/GeneratedTintShaders.h"
#include "Shaders/GeneratedSkyPanoramaShaders.h"

namespace GRuntime {
GRHI::IShader* CreatePreviewShader(GRHI::IDevice& device,PreviewShader shader) {
    GRHI::ShaderCode codes[3];
    GRHI::ShaderStage stage=GRHI::ShaderStage::Vertex;
    switch(shader) {
#define GS_SHADER_CASE(Name,Stage) \
    case PreviewShader::Name: \
        stage=GRHI::ShaderStage::Stage; \
        codes[0].Format=GRHI::ShaderCodeFormat::SPIRV;codes[0].Data=EmbeddedShaders::Name##SPIRV;codes[0].DataSize=sizeof(EmbeddedShaders::Name##SPIRV);codes[0].EntryPoint=EmbeddedShaders::Name##SPIRVEntry; \
        codes[1].Format=GRHI::ShaderCodeFormat::MSL;codes[1].Data=EmbeddedShaders::Name##MSL;codes[1].DataSize=sizeof(EmbeddedShaders::Name##MSL);codes[1].EntryPoint=EmbeddedShaders::Name##MSLEntry; \
        codes[2].Format=GRHI::ShaderCodeFormat::DXIL;codes[2].Data=EmbeddedShaders::Name##DXIL;codes[2].DataSize=sizeof(EmbeddedShaders::Name##DXIL);codes[2].EntryPoint=EmbeddedShaders::Name##DXILEntry; \
        for(auto& code:codes) {code.SamplerCount=EmbeddedShaders::Name##Samplers;code.UniformBufferCount=EmbeddedShaders::Name##Uniforms;code.StorageBufferCount=EmbeddedShaders::Name##StorageBuffers;} \
        break;
        GS_SHADER_CASE(MeshVertex,Vertex)
        GS_SHADER_CASE(MeshNoUVVertex,Vertex)
        GS_SHADER_CASE(MeshNoColorVertex,Vertex)
        GS_SHADER_CASE(MeshNoUVNoColorVertex,Vertex)
        GS_SHADER_CASE(MeshFragment,Fragment)
        GS_SHADER_CASE(OverdrawFragment,Fragment)
        GS_SHADER_CASE(ClusterDebugFragment,Fragment)
        GS_SHADER_CASE(TerrainPreviewFragment,Fragment)
        GS_SHADER_CASE(GridVertex,Vertex)
        GS_SHADER_CASE(GridFragment,Fragment)
        GS_SHADER_CASE(SkinnedMeshVertex,Vertex)
        GS_SHADER_CASE(SkinnedMeshNoUVVertex,Vertex)
        GS_SHADER_CASE(SkinnedMeshNoColorVertex,Vertex)
        GS_SHADER_CASE(SkinnedMeshNoUVNoColorVertex,Vertex)
        GS_SHADER_CASE(LitFragment,Fragment)
        GS_SHADER_CASE(ShadowFragment,Fragment)
        GS_SHADER_CASE(MaskedShadowFragment,Fragment)
        GS_SHADER_CASE(ShadowVertex,Vertex)
        GS_SHADER_CASE(InstancedShadowVertex,Vertex)
        GS_SHADER_CASE(SkinnedShadowVertex,Vertex)
        GS_SHADER_CASE(SkyVertex,Vertex)
        GS_SHADER_CASE(SkyFragment,Fragment)
        GS_SHADER_CASE(CubemapSkyFragment,Fragment)
        GS_SHADER_CASE(PanoramaSkyFragment,Fragment)
        GS_SHADER_CASE(WeatherSkyFragment,Fragment)
        GS_SHADER_CASE(WeatherCubemapSkyFragment,Fragment)
        GS_SHADER_CASE(WeatherPanoramaSkyFragment,Fragment)
        GS_SHADER_CASE(WeatherLightningVertex,Vertex)
        GS_SHADER_CASE(WeatherLightningFragment,Fragment)
        GS_SHADER_CASE(LitEnvironmentFragment,Fragment)
        GS_SHADER_CASE(LitSpatialFragment,Fragment)
        GS_SHADER_CASE(LitMappedFragment,Fragment)
        GS_SHADER_CASE(LitMappedEnvironmentFragment,Fragment)
        GS_SHADER_CASE(LitMappedSpatialFragment,Fragment)
        GS_SHADER_CASE(HDRResolveVertex,Vertex)
        GS_SHADER_CASE(HDRResolveFragment,Fragment)
        GS_SHADER_CASE(SSAADepthResolveFragment,Fragment)
        GS_SHADER_CASE(UIVertex,Vertex)
        GS_SHADER_CASE(UIFragment,Fragment)
        GS_SHADER_CASE(TintedInstancedMeshVertex,Vertex)
        GS_SHADER_CASE(TintedInstancedMeshNoUVVertex,Vertex)
        GS_SHADER_CASE(TintedInstancedMeshNoColorVertex,Vertex)
        GS_SHADER_CASE(TintedInstancedMeshNoUVNoColorVertex,Vertex)
        GS_SHADER_CASE(TintedInstancedSkinnedMeshVertex,Vertex)
        GS_SHADER_CASE(TintedInstancedSkinnedMeshNoUVVertex,Vertex)
        GS_SHADER_CASE(TintedInstancedSkinnedMeshNoColorVertex,Vertex)
        GS_SHADER_CASE(TintedInstancedSkinnedMeshNoUVNoColorVertex,Vertex)
        GS_SHADER_CASE(InstancedMeshVertex,Vertex)
        GS_SHADER_CASE(InstancedMeshNoUVVertex,Vertex)
        GS_SHADER_CASE(InstancedMeshNoColorVertex,Vertex)
        GS_SHADER_CASE(InstancedMeshNoUVNoColorVertex,Vertex)
        GS_SHADER_CASE(InstancedSkinnedMeshVertex,Vertex)
        GS_SHADER_CASE(InstancedSkinnedMeshNoUVVertex,Vertex)
        GS_SHADER_CASE(InstancedSkinnedMeshNoColorVertex,Vertex)
        GS_SHADER_CASE(InstancedSkinnedMeshNoUVNoColorVertex,Vertex)
        GS_SHADER_CASE(InstancedSkinnedShadowVertex,Vertex)
#undef GS_SHADER_CASE
    }
    GRHI::ShaderDesc description;description.Stage=stage;description.Codes=codes;description.CodeCount=3;
    return device.CreateShader(description);
}
}
