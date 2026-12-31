#ifndef GSP_CLUSTER_LIGHTING_INCLUDED
#define GSP_CLUSTER_LIGHTING_INCLUDED
// Fragment storage follows the last live texture in space2. The custom
// material compiler supplies register tokens when other bindings precede us.
#ifndef GSP_LIGHT_REGISTER
#define GSP_LIGHT_REGISTER t0
#define GSP_MASK_REGISTER t1
#endif
#ifndef GSP_CLUSTER_BUILTIN
#ifndef GSP_CLUSTER_DRAW_REGISTER
#define GSP_CLUSTER_DRAW_REGISTER b0
#endif
cbuffer GSPClusterUniform : register(GSP_CLUSTER_DRAW_REGISTER, space3)
{
    uint4 GSPClusterDraw; // layer bit, depth prepass participation, receives shadows, diagnostic
};
#endif
StructuredBuffer<uint4> GSPClusterLights : register(GSP_LIGHT_REGISTER, space2);
StructuredBuffer<uint> GSPClusterMasks : register(GSP_MASK_REGISTER, space2);

struct GSPClusterLight
{
    float4 PositionRange;
    float4 DirectionOuter;
    float4 Radiance;
    float InnerCosine;
    uint LayerMask;
    uint ShadowSlot;
};
float3 GSPClusterOrigin() { return asfloat(GSPClusterLights[2].xyz); }
bool GSPMatchesLayer(GSPClusterLight light) { return (light.LayerMask & GSPClusterDraw.x) != 0u; }
bool GSPPointWordMatchesLayer(uint word)
{
    uint first = 4u + word * 32u * 4u;
    return (GSPClusterLights[first + 3u].w & GSPClusterDraw.x) != 0u;
}
GSPClusterLight GSPGetClusterLight(uint index)
{
    uint base = 4u + index * 4u;
    GSPClusterLight light;
    light.PositionRange = asfloat(GSPClusterLights[base]);
    light.DirectionOuter = asfloat(GSPClusterLights[base + 1u]);
    light.Radiance = asfloat(GSPClusterLights[base + 2u]);
    uint4 params = GSPClusterLights[base + 3u];
    light.InnerCosine = asfloat(params.x);
    light.LayerMask = params.y;
    light.ShadowSlot = GSPClusterDraw.z != 0u ? params.z : 0u;
    return light;
}
uint GSPClusterSlice(float reverseDepth)
{
    float4 z = asfloat(GSPClusterLights[1]);
    float d = GSPClusterLights[3].x != 0u ? (z.y - reverseDepth) / z.x : z.y / (z.x + reverseDepth);
    return uint(clamp((log2(max(d, 1e-30)) - z.z) * z.w, 0.0, 63.0));
}
// Resolve the tile and the log depth slice only once per fragment. A
// zero-light binding has no mask storage and no valid tile dimensions.
struct GSPClusterAddress
{
    uint2 Base;
    uint Words;
};
GSPClusterAddress GSPClusterAt(float4 svPosition)
{
    uint4 grid = GSPClusterLights[0];
    GSPClusterAddress address;
    address.Words = grid.z;
    address.Base = 0u;
    if (grid.z == 0u) return address;
    uint2 tile = min(uint2(svPosition.xy) / grid.w, grid.xy - 1u);
    uint tiles = grid.x * grid.y;
    uint xy = tile.y * grid.x + tile.x + (GSPClusterDraw.y != 0u ? tiles : 0u);
    uint z = tiles * 2u + GSPClusterSlice(svPosition.z);
    address.Base = uint2(xy, z) * grid.z;
    return address;
}
uint GSPClusterMask(GSPClusterAddress address, uint word)
{
    if (word >= address.Words) return 0u;
    return GSPClusterMasks[address.Base.x + word] & GSPClusterMasks[address.Base.y + word];
}
#endif
