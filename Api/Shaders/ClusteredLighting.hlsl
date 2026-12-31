#ifndef GSP_PUBLIC_CLUSTERED_LIGHTING_INCLUDED
#define GSP_PUBLIC_CLUSTERED_LIGHTING_INCLUDED

// The asset compiler relocates these reserved bindings after live material
// textures and uniforms. They are never device register requirements.
#define GSP_LIGHT_REGISTER t24
#define GSP_MASK_REGISTER t25
#define GSP_CLUSTER_DRAW_REGISTER b12
#include "ClusterLighting.hlsl"
#undef GSP_LIGHT_REGISTER
#undef GSP_MASK_REGISTER
#undef GSP_CLUSTER_DRAW_REGISTER

Texture2D<float> GSPSpotTexture : register(t23, space2);
SamplerState GSPSpotSampler : register(s23, space2);
cbuffer GSPSpotUniform : register(b11, space3)
{
    // Eye relative to render origin, four column-major projection matrices,
    // four atlas rectangles, four parameter vectors and four fade intervals.
    float4 GSPSpotData[29];
};

float GSPSpotVisibility(uint shadowSlot, float3 position, float3 normal)
{
    if (shadowSlot == 0u) return 1.0;
    uint slot = shadowSlot - 1u;
    float4 fade = GSPSpotData[25u + slot];
    float cameraDistance = length(GSPSpotData[0].xyz - position);
    if (cameraDistance >= fade.x) return 1.0;
    uint base = 1u + 4u * slot;
    // The four entries are columns. Use a row vector with the transposed
    // matrix so the result agrees with mul(WorldToShadow, position).
    float4x4 projectionT = float4x4(GSPSpotData[base], GSPSpotData[base + 1u],
                                    GSPSpotData[base + 2u], GSPSpotData[base + 3u]);
    float4 clip = mul(float4(position, 1.0), projectionT);
    if (clip.w <= 0.0) return 1.0;
    float4 params = GSPSpotData[21u + slot];
    clip += mul(float4(normal * (params.z * clip.w), 0.0), projectionT);
    if (clip.w <= 0.0) return 1.0;
    float3 ndc = clip.xyz / clip.w;
    if (any(abs(ndc.xy) > 1.0) || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;
    float4 tile = GSPSpotData[17u + slot];
    float2 texel = fade.zw;
    float2 uv = (ndc.xy * float2(0.5, -0.5) + 0.5) * tile.xy + tile.zw;
    float2 lo = tile.zw + 0.5 * texel;
    float2 hi = tile.zw + tile.xy - 0.5 * texel;
    float reference = ndc.z - params.y / clip.w;
    int tier = int(params.w);
    int side = tier == 3 ? 5 : tier + 1;
    float visible = 0.0;
    [loop] for (int y = 0; y < side; ++y)
        [loop] for (int x = 0; x < side; ++x)
        {
            float2 tap = uv + (float2(x, y) - (side - 1) * 0.5) * texel;
            visible += reference <= GSPSpotTexture.SampleLevel(GSPSpotSampler, clamp(tap, lo, hi), 0).r ? 1.0 : 0.0;
        }
    float strength = params.x * saturate((fade.x - cameraDistance) / max(0.0001, fade.x - fade.y));
    return lerp(1.0, visible / float(side * side), strength);
}

// Incident diffuse irradiance from local lights, before BRDF, exposure and
// tone mapping. The caller owns the surface response. Directional light and
// ambient terms remain independent. SV_Position must be the fragment value.
float3 GameSproutLocalLighting(float4 svPosition, float3 absoluteWorldPosition, float3 worldNormal)
{
    float3 irradiance = 0.0;
    GSPClusterAddress address = GSPClusterAt(svPosition);
    if (address.Words == 0u) return irradiance;
    float3 position = absoluteWorldPosition - GSPClusterOrigin();
    float3 normal = worldNormal * rsqrt(max(1e-20, dot(worldNormal, worldNormal)));
    [loop] for (uint word = 0; word < address.Words; ++word)
    {
        uint mask = GSPClusterMask(address, word);
        [loop] while (mask != 0u)
        {
            uint bit = firstbitlow(mask);
            mask &= mask - 1u;
            GSPClusterLight light = GSPGetClusterLight(word * 32u + bit);
            if (!GSPMatchesLayer(light)) continue;
            float3 delta = light.PositionRange.xyz - position;
            float d2 = dot(delta, delta);
            float radius = light.PositionRange.w;
            if (d2 >= radius * radius || d2 <= 0.0) continue;
            float3 toLight = delta * rsqrt(d2);
            float cosine = saturate(dot(normal, toLight));
            if (cosine <= 0.0) continue;
            float fraction = d2 / (radius * radius);
            float weight = saturate(1.0 - fraction * fraction);
            float outer = light.DirectionOuter.w;
            if (outer >= 0.0)
            {
                float angle = dot(-toLight, light.DirectionOuter.xyz);
                float width = light.InnerCosine - outer;
                weight *= width > 0.0 ? saturate((angle - outer) / width) : step(outer, angle);
            }
            if (weight <= 0.0) continue;
            float shadow = GSPSpotVisibility(light.ShadowSlot, position, normal);
            irradiance += light.Radiance.rgb * (cosine * weight * weight * shadow / max(d2, 0.01));
        }
    }
    return irradiance;
}
#endif
