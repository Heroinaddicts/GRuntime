Texture2D<float4> HDRSceneColor : register(t0, space2);
SamplerState HDRSceneSampler : register(s0, space2);
Texture2D<float4> GradingLookup : register(t1, space2);
SamplerState GradingSampler : register(s1, space2);
cbuffer HDRResolveUniform : register(b0, space3)
{
    float4 GradingParameters; // Strip height, SSAA sample rows.
    float4 ResolveParameters; // Exposure, operator, inverse framebuffer size XY.
};

float4 HDRResolveVertex(uint vertexID : SV_VertexID) : SV_Position
{
    float2 corner = float2((vertexID << 1) & 2, vertexID & 2);
    return float4(corner * 2.0 - 1.0, 1.0, 1.0);
}

float3 NeutralToneMap(float3 color)
{
    // Khronos PBR Neutral curve. Apply a shared highlight scale so RGB
    // ratios stay stable until bright colors roll toward white.
    float darkest = min(color.r, min(color.g, color.b));
    float offset = darkest < 0.08 ? darkest - 6.25 * darkest * darkest : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    const float compressionStart = 0.76;
    if (peak < compressionStart) return color;
    const float remaining = 1.0 - compressionStart;
    float compressed = 1.0 - remaining * remaining / (peak + remaining - compressionStart);
    color *= compressed / peak;
    float desaturation = 1.0 - rcp(1.0 + 0.15 * (peak - compressed));
    return lerp(color, compressed.xxx, desaturation);
}

float3 ACESToneMap(float3 color)
{
    // Narkowicz's analytic fit of the ACES response. Limit the input so the fit
    // remains finite for a very bright source or a high exposure EV.
    color = min(color, 4096.0);
    return saturate((color * (2.51 * color + 0.03)) / (color * (2.43 * color + 0.59) + 0.14));
}

float3 HableCurve(float3 x)
{
    return (x * (0.15 * x + 0.05) + 0.004) / (x * (0.15 * x + 0.50) + 0.06) - 0.02 / 0.30;
}

float3 GradeDisplayColor(float3 linearColor, float size)
{
    float3 c = saturate(linearColor);
    float3 display = lerp(12.92*c, 1.055*pow(c,1.0/2.4)-0.055, step(0.0031308,c));
    float3 index = floor(saturate(display)*255.0) * ((size-1.0)/255.0);
    float slice = floor(index.b);
    float2 uv = (index.rg + 0.5) / float2(size*size,size);
    float3 a = GradingLookup.SampleLevel(GradingSampler,uv + float2(slice/size,0),0).rgb;
    float3 b = GradingLookup.SampleLevel(GradingSampler,uv + float2(min(slice+1,size-1)/size,0),0).rgb;
    float3 graded = lerp(a,b,frac(index.b));
    return lerp(graded/12.92, pow((graded+0.055)/1.055,2.4),step(0.04045,graded));
}

float4 ResolveDisplay(float4 source)
{
    float3 color = min(max(source.rgb, 0.0), 65504.0) * ResolveParameters.x;
    int toneMapping = (int)ResolveParameters.y;
    if (toneMapping == 1) color = NeutralToneMap(color);
    else if (toneMapping == 2) color = ACESToneMap(color);
    else if (toneMapping == 3) color = HableCurve(color)/HableCurve(1.0);
    if (GradingParameters.x > 1.0) color = GradeDisplayColor(color,GradingParameters.x);
    return float4(color, source.a);
}

float4 HDRResolveFragment(float4 position : SV_Position) : SV_Target0
{
    return ResolveDisplay(HDRSceneColor.SampleLevel(HDRSceneSampler, position.xy * ResolveParameters.zw, 0.0));
}

Texture2D<float> SupersampledDepth : register(t2, space2);
SamplerState SupersampledDepthSampler : register(s2, space2);

float4 SSAADepthResolveFragment(float4 position : SV_Position, out float depth : SV_Depth) : SV_Target0
{
    // Linear filtering at the exact centre integrates the independently
    // shaded, depth-tested samples before tone mapping. Keep the closest
    // reverse-Z sample for the native-resolution editor overlay.
    float2 texel = ResolveParameters.zw;
    float2 uv = position.xy * (float2(2.0, GradingParameters.y) * texel);
    float2 d = float2(0.5, GradingParameters.y > 1.0 ? 0.5 : 0.0) * texel;
    depth = max(max(SupersampledDepth.SampleLevel(SupersampledDepthSampler, uv - d, 0.0),
                    SupersampledDepth.SampleLevel(SupersampledDepthSampler, uv + d, 0.0)),
                max(SupersampledDepth.SampleLevel(SupersampledDepthSampler, uv + float2(-d.x, d.y), 0.0),
                    SupersampledDepth.SampleLevel(SupersampledDepthSampler, uv + float2(d.x, -d.y), 0.0)));
    return ResolveDisplay(HDRSceneColor.SampleLevel(HDRSceneSampler, uv, 0.0));
}
