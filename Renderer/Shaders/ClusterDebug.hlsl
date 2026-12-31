// Separate diagnostic pass. The scene and shadow depths are sampled only
// after their attachments have been stored and unbound.
Texture2D<float4> DebugImage : register(t0, space2);
SamplerState DebugSampler : register(s0, space2);
cbuffer DebugUniform : register(b0, space3)
{
    uint4 GSPClusterDraw;
    uint4 Dimensions; // output size and scene size
    uint4 Level; // Hi-Z dimensions, number of lights, diagnostic image valid
};
#define GSP_LIGHT_REGISTER t1
#define GSP_MASK_REGISTER t2
#define GSP_CLUSTER_BUILTIN
#include "../../Api/Shaders/ClusterLighting.hlsl"
// The last binding is either one derived level or the prepass snapshot.
StructuredBuffer<uint> DebugDepth : register(t3, space2);

float4 Heat(float t)
{
    return float4(saturate(float3(2.0*t, 2.0-abs(4.0*t-2.0), 1.0-2.0*t)), 1.0);
}
float4 ClusterDebugFragment(float4 position : SV_Position) : SV_Target0
{
    float2 uv = position.xy / float2(Dimensions.xy);
    uint mode = GSPClusterDraw.w;
    uint2 pixel = min(uint2(uv * Dimensions.zw), Dimensions.zw - 1u);
    uint4 grid = GSPClusterLights[0];
    uint2 tile = pixel / grid.w;
    float value = 0.0;
    if (mode == 7u || mode == 8u) value = DebugImage.SampleLevel(DebugSampler, uv, 0).r;
    if (mode == 7u) return float4(value.xxx * float(Level.w), 1.0);
    if (mode == 8u)
    {
        // After n covered fragments the destination is (127/128)^(2^n).
        // Bound before taking logarithms in case the half target underflows.
        float hits = round(log2(max(1.0, log2(max(value, 1e-5)) / log2(0.9921875))));
        if (hits == 0.0) return float4(0,0,0,1);
        float t = min(hits, 8.0) / 8.0;
        float4 color = Heat(t);
        // Keep 4, 5 and 6 distinguishable on the yellow plateau of Heat.
        color.g = min(color.g, 2.0 * (1.0 - t));
        return color;
    }
    if (mode == 3u)
    {
        uint2 p = min(pixel >> GSPClusterDraw.z, Level.xy - 1u);
        value = asfloat(DebugDepth[p.y * Level.x + p.x]);
    }
    else if (mode != 5u) value = asfloat(DebugDepth[pixel.y * Dimensions.z + pixel.x]);
    if (mode == 3u || mode == 4u) return float4(pow(saturate(value), 0.25).xxx, 1.0);
    if (mode == 5u) return float4(frac(float2(tile) * 0.618), any(pixel % grid.w == 0u) ? 1.0 : 0.0, 1.0);
    if (mode == 2u) return Heat(float(GSPClusterSlice(value)) / 63.0);
    uint count = 0;
    GSPClusterAddress address = GSPClusterAt(float4(pixel, value, 1.0));
    [loop] for (uint word = 0; word < address.Words; ++word)
        count += countbits(GSPClusterMask(address, word));
    if (mode == 6u) return Heat(float(count) / max(float(Level.z), 1.0));
    return count == 0u ? float4(0,0,0,1) : Heat(log2(float(count) + 1.0) / 8.0);
}
