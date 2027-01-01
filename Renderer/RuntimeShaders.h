#pragma once
#include "GRHIApi.h"
namespace GRuntime {
enum class PreviewShader {MeshVertex,MeshNoUVVertex,MeshNoColorVertex,MeshNoUVNoColorVertex,MeshFragment,GridVertex,GridFragment,
    SkinnedMeshVertex,SkinnedMeshNoUVVertex,SkinnedMeshNoColorVertex,SkinnedMeshNoUVNoColorVertex,LitFragment,
    InstancedMeshVertex,InstancedMeshNoUVVertex,InstancedMeshNoColorVertex,InstancedMeshNoUVNoColorVertex,ShadowFragment,MaskedShadowFragment,SkyVertex,SkyFragment,
    ShadowVertex,InstancedShadowVertex,SkinnedShadowVertex,CubemapSkyFragment,LitEnvironmentFragment,
    HDRResolveVertex,HDRResolveFragment,SSAADepthResolveFragment,LitSpatialFragment,
    InstancedSkinnedMeshVertex,InstancedSkinnedMeshNoUVVertex,InstancedSkinnedMeshNoColorVertex,
    InstancedSkinnedMeshNoUVNoColorVertex,InstancedSkinnedShadowVertex,
    LitMappedFragment,LitMappedEnvironmentFragment,LitMappedSpatialFragment,
    WeatherSkyFragment,WeatherCubemapSkyFragment,WeatherLightningVertex,WeatherLightningFragment,
    PanoramaSkyFragment,WeatherPanoramaSkyFragment,TerrainPreviewFragment,OverdrawFragment,ClusterDebugFragment,
    TintedInstancedMeshVertex,
    TintedInstancedMeshNoUVVertex,
    TintedInstancedMeshNoColorVertex,
    TintedInstancedMeshNoUVNoColorVertex,
    TintedInstancedSkinnedMeshVertex,
    TintedInstancedSkinnedMeshNoUVVertex,
    TintedInstancedSkinnedMeshNoColorVertex,
    TintedInstancedSkinnedMeshNoUVNoColorVertex,
    UIVertex,UIFragment};
inline constexpr unsigned CachedPreviewShaderCount=static_cast<unsigned>(PreviewShader::UIVertex);
GRHI::IShader* CreatePreviewShader(GRHI::IDevice& device,PreviewShader shader);
}
