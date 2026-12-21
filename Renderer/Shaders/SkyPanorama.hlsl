#include "Preview.hlsl"

// Same equirectangular orientation as Tools/Environment/BakeEnvironment.py.
float3 SampleSkyPanorama(Texture2D<float4> panorama, SamplerState sampler, float3 ray)
{
    const float inversePi = 0.3183098861837907;
    const float longitude = any(abs(ray.xz) > 1e-7) ? atan2(ray.z, ray.x) : 0.0;
    const float2 uv = float2(0.5 - longitude * (0.5 * inversePi), acos(clamp(ray.y, -1.0, 1.0)) * inversePi);
    float2 dx = ddx(uv);
    float2 dy = ddy(uv);
    // Longitude wraps at the seam. Keep the gradients continuous across it.
    dx.x -= round(dx.x);
    dy.x -= round(dy.x);
    return panorama.SampleGrad(sampler, uv, dx, dy).rgb;
}

Texture2D<float4> SkyPanorama : register(t0, space2);
SamplerState SkyPanoramaSampler : register(s0, space2);
Texture2D<float4> WeatherSkyPanorama : register(t1, space2);
SamplerState WeatherSkyPanoramaSampler : register(s1, space2);

float4 PanoramaSkyFragment(SkyOutput input) : SV_Target0
{
    float3 ray = InverseSkyYaw(normalize(input.RayDirection), SkyCubeParameters.xy);
    return float4(SampleSkyPanorama(SkyPanorama, SkyPanoramaSampler, ray) * SkyCubeParameters.z, 1.0);
}

float4 WeatherPanoramaSkyFragment(SkyOutput input) : SV_Target0
{
    float3 ray = normalize(input.RayDirection);
    float3 panoramaRay = InverseSkyYaw(ray, WeatherSkyCubeParameters.xy);
    float3 base = SampleSkyPanorama(WeatherSkyPanorama, WeatherSkyPanoramaSampler, panoramaRay) * WeatherSkyCubeParameters.z;
    return float4(EvaluateWeatherSky(ray, base), 1.0);
}
