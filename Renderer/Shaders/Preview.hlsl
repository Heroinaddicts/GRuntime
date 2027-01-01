// Authored world: Unity-compatible, Y up, +Z forward. GPU view space is RH,
// camera forward -Z; canonical projection NDC depth is [0,1].
// CPU matrices are column-major and multiply column vectors: P * V * M * position.
cbuffer DrawUniform : register(b0, space1)
{
    column_major float4x4 Model;
    column_major float4x4 ViewProjection;
    column_major float4x4 NormalMatrix;
    float4 BaseColor;
    float4 TextureST;
    float4 ProjectionOrigin;
    float4 CardEye;
    float4 VegetationWind;
};

struct MeshInput {
    [[vk::location(0)]] float3 Position : TEXCOORD0;
    [[vk::location(1)]] float3 Normal : TEXCOORD1;
    [[vk::location(2)]] float4 Color : TEXCOORD2;
    [[vk::location(3)]] float2 UV : TEXCOORD3;
};
struct MeshNoUVInput {
    [[vk::location(0)]] float3 Position : TEXCOORD0;
    [[vk::location(1)]] float3 Normal : TEXCOORD1;
    [[vk::location(2)]] float4 Color : TEXCOORD2;
};
struct MeshNoColorInput {
    [[vk::location(0)]] float3 Position : TEXCOORD0;
    [[vk::location(1)]] float3 Normal : TEXCOORD1;
    [[vk::location(3)]] float2 UV : TEXCOORD3;
};
struct MeshNoUVNoColorInput {
    [[vk::location(0)]] float3 Position : TEXCOORD0;
    [[vk::location(1)]] float3 Normal : TEXCOORD1;
};
struct MeshOutput {
    float4 Position : SV_Position;
    float3 Normal : TEXCOORD0;
    float4 Color : TEXCOORD1;
    float2 UV : TEXCOORD2;
    float3 WorldPosition : TEXCOORD3;
    float2 NormalUV : TEXCOORD4;
    nointerpolation float4 CardOrigin : TEXCOORD5; // XY coverage interval or XYZ origin, W fade * 2 + top flag.
};
// Side images form an authored fan. Quantize normals to its sectors so that
// both adjacent faces use exactly the same split even with noisy normals.
// Do this per vertex, in object space, before the lighting normal is changed.
float4 CardCoverage(float3 origin, float3 normal, float3 localEye, uint fade)
{
    bool top = normal.y > 0.5;
    float tag = float(fade * 2u + (top ? 1u : 0u));
    float mode = ProjectionOrigin.w;
    if (mode < 2.0) return float4(origin, tag);
    float3 delta = CardEye.xyz - origin;
    float elevation = dot(delta, delta) > 1e-12 ? abs(delta.y) * rsqrt(dot(delta, delta)) : 1.0;
    float upper = smoothstep(0.4, 0.8, min(elevation, CardEye.w));
    if (top) return float4(0, upper, 0, tag);
    float count = floor(mode);
    float scale = (count == 2.0 ? 4.0 : count) / 6.28318530718;
    float phase = count == 2.0 ? 0.0 : (frac(mode) - 0.5) * 2.0;
    float angle = dot(localEye.xz, localEye.xz) > 1e-12 ? atan2(localEye.x, localEye.z) : 0.0;
    float view = angle * scale - phase;
    float face = floor(atan2(normal.x, normal.z) * scale - phase + 0.5);
    // Separate crossed planes have no atlas face beyond their silhouette.
    // Restrict their overlap to the 36-54 degree band around the diagonal.
    float fraction = count == 2.0 ? (frac(view) - 0.4) * 5.0 : frac(view);
    float split = lerp(upper, 1.0, smoothstep(0.0, 1.0, fraction));
    float index = face - floor(view);
    index -= count * floor(index / count);
    if (index == 0.0) return float4(split, 1, 0, tag);
    if (index == 1.0) return float4(upper, split, 0, tag);
    return float4(0, 0, 0, tag);
}
MeshOutput TransformVertex(float3 position, float3 normal, float4 color, float2 uv)
{
    MeshOutput output;
    float4 worldPosition = mul(Model, float4(position, 1.0));
    // For a single object the CPU supplies its directly composed object-to-clip matrix.
    output.Position = mul(ViewProjection, float4(position, 1.0));
    float3 transformed = mul((float3x3)NormalMatrix, normal);
    float lengthSquared = dot(transformed, transformed);
    output.Normal = lengthSquared > 1e-12 ? transformed * rsqrt(lengthSquared) : float3(0, 1, 0);
    output.Color = color * BaseColor;
    output.UV = uv * TextureST.xy + TextureST.zw;
    output.WorldPosition = worldPosition.xyz;
    output.NormalUV = uv;
    float3 origin = mul(Model, float4(0, 0, 0, 1)).xyz;
    output.CardOrigin = CardCoverage(origin, normal, mul(CardEye.xyz - origin, (float3x3)NormalMatrix), 0u);
    return output;
}
MeshOutput MeshVertex(MeshInput input) {
    return TransformVertex(input.Position, input.Normal, input.Color, input.UV);
}
// Separate entry point and layout: no attempt to read UV bytes absent from the mesh.
MeshOutput MeshNoUVVertex(MeshNoUVInput input) {
    return TransformVertex(input.Position, input.Normal, input.Color, float2(0, 0));
}
MeshOutput MeshNoColorVertex(MeshNoColorInput input) {
    return TransformVertex(input.Position, input.Normal, float4(1, 1, 1, 1), input.UV);
}
MeshOutput MeshNoUVNoColorVertex(MeshNoUVNoColorInput input) {
    return TransformVertex(input.Position, input.Normal, float4(1, 1, 1, 1), float2(0, 0));
}

// The vertex stream holds only visible slots. Each slot addresses two
// column-major Mat4s kept in the resident storage buffer across frames.
struct InstanceTransform {
    float4 Model0;
    float4 Model1;
    float4 Model2;
    float4 Model3;
    float4 Normal0;
    float4 Normal1;
    float4 Normal2;
    float4 Normal3;
};
StructuredBuffer<InstanceTransform> InstanceTransforms : register(t0, space0);
// Translation is split on the CPU. Model3 is relative to its cell and Normal3
// stores the exactly representable cell origin. Subtract before adding vertices.
float3 InstancePosition(InstanceTransform instance, float3 position, float3 passOrigin) {
    precise float3 anchor = instance.Normal3.xyz - passOrigin;
    precise float3 local = instance.Model0.xyz * position.x + instance.Model1.xyz * position.y
                         + instance.Model2.xyz * position.z + instance.Model3.xyz;
    return anchor + local;
}
// The per-plant anchor is shared by the trunk, leaves and all LODs. Only
// the phase changes with time. Instance matrices remain resident.
float2 VegetationShear(InstanceTransform instance, float4 wind)
{
    if (wind.w == 0.0) return 0.0;
    float phase = instance.Model1.w;
    return wind.xy * (0.8 * sin(wind.z + phase) + 0.2 * sin(2.0 * wind.z - phase));
}
float3 BentPosition(InstanceTransform instance, float3 position, float3 passOrigin, float2 shear)
{
    float3 world = InstancePosition(instance, position, passOrigin);
    float height = dot(position, float3(instance.Model0.y, instance.Model1.y, instance.Model2.y)) + instance.Model0.w;
    world.xz += shear * height;
    return world;
}
MeshOutput TransformInstanceVertex(float3 position, float3 normal, float4 color, float2 uv, uint slot)
{
    InstanceTransform instance = InstanceTransforms[slot & 0x01ffffffu];
    MeshOutput output;
    float2 shear = VegetationShear(instance, VegetationWind);
    float3 worldPosition = BentPosition(instance, position, ProjectionOrigin.xyz, shear);
    output.Position = mul(ViewProjection, float4(worldPosition, 1.0));
    float3 transformed = instance.Normal0.xyz * normal.x + instance.Normal1.xyz * normal.y
                       + instance.Normal2.xyz * normal.z;
    transformed.y -= dot(transformed.xz, shear);
    float lengthSquared = dot(transformed, transformed);
    output.Normal = lengthSquared > 1e-12 ? transformed * rsqrt(lengthSquared) : float3(0, 1, 0);
    output.Color = color * BaseColor;
    output.UV = uv * TextureST.xy + TextureST.zw;
    output.WorldPosition = worldPosition.xyz;
    output.NormalUV = uv;
    float3 origin = InstancePosition(instance, float3(0, 0, 0), ProjectionOrigin.xyz);
    float3 delta = CardEye.xyz - origin;
    float3 localEye = float3(dot(instance.Normal0.xyz, delta), dot(instance.Normal1.xyz, delta),
                             dot(instance.Normal2.xyz, delta));
    output.CardOrigin = CardCoverage(origin, normal, localEye, slot >> 25u);
    return output;
}
MeshOutput InstancedMeshVertex(MeshInput input, [[vk::location(4)]] uint slot : TEXCOORD4) {
    return TransformInstanceVertex(input.Position, input.Normal, input.Color, input.UV, slot);
}
MeshOutput InstancedMeshNoUVVertex(MeshNoUVInput input, [[vk::location(4)]] uint slot : TEXCOORD4) {
    return TransformInstanceVertex(input.Position, input.Normal, input.Color, float2(0, 0), slot);
}
MeshOutput InstancedMeshNoColorVertex(MeshNoColorInput input, [[vk::location(4)]] uint slot : TEXCOORD4) {
    return TransformInstanceVertex(input.Position, input.Normal, float4(1, 1, 1, 1), input.UV, slot);
}
MeshOutput InstancedMeshNoUVNoColorVertex(MeshNoUVNoColorInput input, [[vk::location(4)]] uint slot : TEXCOORD4) {
    return TransformInstanceVertex(input.Position, input.Normal, float4(1, 1, 1, 1), float2(0, 0), slot);
}

// Matches Renderer::SkinUniformBoneCount. Larger palettes use storage buffers.
cbuffer SkinUniform : register(b1, space1)
{
    column_major float4x4 SkinBones[128];
};

struct InstanceBoneMatrix {
    float4 Row0;
    float4 Row1;
    float4 Row2;
};
StructuredBuffer<uint> InstanceSkinOffsets : register(t1, space0);
StructuredBuffer<InstanceBoneMatrix> InstanceSkinMatrices : register(t2, space0);

float3x4 LoadInstanceBoneMatrix(uint index)
{
    InstanceBoneMatrix bone = InstanceSkinMatrices[index];
    return float3x4(bone.Row0, bone.Row1, bone.Row2);
}

float3x4 BlendInstanceSkin(uint slot, uint4 bones, float4 weights)
{
    uint4 indices = bones + InstanceSkinOffsets[slot];
    float3x4 skin = LoadInstanceBoneMatrix(indices.x) * weights.x;
    // Keep the same positive influences and summation order. A zero weight
    // does not need a storage fetch even when its validated index is nonzero.
    [branch] if (weights.y != 0.0) skin += LoadInstanceBoneMatrix(indices.y) * weights.y;
    [branch] if (weights.z != 0.0) skin += LoadInstanceBoneMatrix(indices.z) * weights.z;
    [branch] if (weights.w != 0.0) skin += LoadInstanceBoneMatrix(indices.w) * weights.w;
    return skin;
}

float3 TransformSkinNormal(float3x4 skin, float3 normal)
{
    // Inverse transpose of the blended linear deformation, including nonuniform bone scale.
    float3 a = float3(skin[0][0], skin[1][0], skin[2][0]);
    float3 b = float3(skin[0][1], skin[1][1], skin[2][1]);
    float3 c = float3(skin[0][2], skin[1][2], skin[2][2]);
    float determinant = dot(a, cross(b, c));
    float3 skinnedNormal = normal;
    if (abs(determinant) > 1e-12)
        skinnedNormal = (cross(b, c) * normal.x + cross(c, a) * normal.y + cross(a, b) * normal.z) / determinant;
    return skinnedNormal;
}

MeshOutput SkinVertex(float3 position, float3 normal, float4 color, float2 uv, uint4 bones, float4 weights)
{
    // The CPU validates every index and the normalized, nonnegative weights before uploading.
    // Each matrix maps the bind mesh's local space into this instance's current mesh local space.
    float4x4 skin = SkinBones[bones.x] * weights.x + SkinBones[bones.y] * weights.y
                 + SkinBones[bones.z] * weights.z + SkinBones[bones.w] * weights.w;
    return TransformVertex(mul(skin, float4(position, 1.0)).xyz, TransformSkinNormal((float3x4)skin, normal), color, uv);
}

MeshOutput InstancedSkinVertex(float3 position, float3 normal, float4 color, float2 uv,
    uint4 bones, float4 weights, uint slot)
{
    float3x4 skin = BlendInstanceSkin(slot, bones, weights);
    return TransformInstanceVertex(mul(skin, float4(position, 1.0)),
        TransformSkinNormal(skin, normal), color, uv, slot);
}
MeshOutput SkinnedMeshVertex(MeshInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5) {
    return SkinVertex(input.Position, input.Normal, input.Color, input.UV, bones, weights);
}
MeshOutput SkinnedMeshNoUVVertex(MeshNoUVInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5) {
    return SkinVertex(input.Position, input.Normal, input.Color, float2(0, 0), bones, weights);
}
MeshOutput SkinnedMeshNoColorVertex(MeshNoColorInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5) {
    return SkinVertex(input.Position, input.Normal, float4(1, 1, 1, 1), input.UV, bones, weights);
}
MeshOutput SkinnedMeshNoUVNoColorVertex(MeshNoUVNoColorInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5) {
    return SkinVertex(input.Position, input.Normal, float4(1, 1, 1, 1), float2(0, 0), bones, weights);
}
MeshOutput InstancedSkinnedMeshVertex(MeshInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6) {
    return InstancedSkinVertex(input.Position, input.Normal, input.Color, input.UV, bones, weights, slot);
}
MeshOutput InstancedSkinnedMeshNoUVVertex(MeshNoUVInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6) {
    return InstancedSkinVertex(input.Position, input.Normal, input.Color, float2(0, 0), bones, weights, slot);
}
MeshOutput InstancedSkinnedMeshNoColorVertex(MeshNoColorInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6) {
    return InstancedSkinVertex(input.Position, input.Normal, float4(1, 1, 1, 1), input.UV, bones, weights, slot);
}
MeshOutput InstancedSkinnedMeshNoUVNoColorVertex(MeshNoUVNoColorInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6) {
    return InstancedSkinVertex(input.Position, input.Normal, float4(1, 1, 1, 1), float2(0, 0), bones, weights, slot);
}

// Only mixed-color batches consume this additional instance stream.
MeshOutput TintedInstancedMeshVertex(MeshInput input, [[vk::location(4)]] uint slot : TEXCOORD4,
    [[vk::location(5)]] float4 tint : TEXCOORD5) {
    MeshOutput result = TransformInstanceVertex(input.Position, input.Normal, input.Color, input.UV, slot);
    result.Color *= tint;
    return result;
}
MeshOutput TintedInstancedMeshNoUVVertex(MeshNoUVInput input, [[vk::location(4)]] uint slot : TEXCOORD4,
    [[vk::location(5)]] float4 tint : TEXCOORD5) {
    MeshOutput result = TransformInstanceVertex(input.Position, input.Normal, input.Color, float2(0, 0), slot);
    result.Color *= tint;
    return result;
}
MeshOutput TintedInstancedMeshNoColorVertex(MeshNoColorInput input, [[vk::location(4)]] uint slot : TEXCOORD4,
    [[vk::location(5)]] float4 tint : TEXCOORD5) {
    MeshOutput result = TransformInstanceVertex(input.Position, input.Normal, float4(1, 1, 1, 1), input.UV, slot);
    result.Color *= tint;
    return result;
}
MeshOutput TintedInstancedMeshNoUVNoColorVertex(MeshNoUVNoColorInput input, [[vk::location(4)]] uint slot : TEXCOORD4,
    [[vk::location(5)]] float4 tint : TEXCOORD5) {
    MeshOutput result = TransformInstanceVertex(input.Position, input.Normal, float4(1, 1, 1, 1), float2(0, 0), slot);
    result.Color *= tint;
    return result;
}
MeshOutput TintedInstancedSkinnedMeshVertex(MeshInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6,
    [[vk::location(7)]] float4 tint : TEXCOORD7) {
    MeshOutput result = InstancedSkinVertex(input.Position, input.Normal, input.Color, input.UV, bones, weights, slot);
    result.Color *= tint;
    return result;
}
MeshOutput TintedInstancedSkinnedMeshNoUVVertex(MeshNoUVInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6,
    [[vk::location(7)]] float4 tint : TEXCOORD7) {
    MeshOutput result = InstancedSkinVertex(input.Position, input.Normal, input.Color, float2(0, 0), bones, weights, slot);
    result.Color *= tint;
    return result;
}
MeshOutput TintedInstancedSkinnedMeshNoColorVertex(MeshNoColorInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6,
    [[vk::location(7)]] float4 tint : TEXCOORD7) {
    MeshOutput result = InstancedSkinVertex(input.Position, input.Normal, float4(1, 1, 1, 1), input.UV, bones, weights, slot);
    result.Color *= tint;
    return result;
}
MeshOutput TintedInstancedSkinnedMeshNoUVNoColorVertex(MeshNoUVNoColorInput input,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6,
    [[vk::location(7)]] float4 tint : TEXCOORD7) {
    MeshOutput result = InstancedSkinVertex(input.Position, input.Normal, float4(1, 1, 1, 1), float2(0, 0), bones, weights, slot);
    result.Color *= tint;
    return result;
}

Texture2D<float4> BaseTexture : register(t0, space2);
SamplerState BaseSampler : register(s0, space2);
// One opaque base pass followed by depth-equal passes in channel order.
// A positive mask selects this target. Negative entries select targets still
// to come, excluding missing layers. Divide after perspective interpolation
// so adjacent vertices with different weight sums blend linearly per pixel.
float4 SampleSurfaceColor(MeshOutput input, float4 layerTint, float4 layerMask)
{
    float4 texel = BaseTexture.Sample(BaseSampler, input.UV);
    if (layerTint.w == 0.0) return texel * input.Color;
    float weight = dot(input.Color, max(layerMask, 0.0));
    float remaining = 1.0 + dot(input.Color, min(layerMask, 0.0));
    return float4(texel.rgb * layerTint.rgb, saturate(weight / max(remaining, 1e-7)));
}

// Each projected pixel has a fixed rank. Adjacent LODs share a threshold
// with opposite inequalities. No time, instance order or depth enters the test.
uint CoverageRank(float2 pixel)
{
    uint2 p = uint2(pixel);
    uint a = p.x ^ p.y;
    return ((a & 1u) << 5u) | ((p.y & 1u) << 4u) | ((a & 2u) << 2u) |
           ((p.y & 2u) << 1u) | ((a & 4u) >> 1u) | ((p.y & 4u) >> 2u);
}
void ClipLOD(MeshOutput input)
{
    uint fade = uint(input.CardOrigin.w) >> 1u;
    if (fade == 0u) return;
    uint rank = CoverageRank(input.Position.xy);
    if (fade < 64u ? rank < fade : rank >= fade - 64u) discard;
}
// Authored cards already contain their final world-facing geometry. Choose
// faces from the original normals, before applying the lighting normal map.
// Use the same deterministic test for the camera and every shadow projection.
void ClipLitSurface(MeshOutput input, float alpha, float3 cameraPosition, float4 mask, float4 aa)
{
    ClipLOD(input);
    if (mask.x >= 0.0)
    {
        // The output pixel contains four samples on the high-quality path.
        // Every 2x2 quad gets all four quartiles. Do not permute the cutoffs
        // across output pixels: a flat alpha field must resolve uniformly.
        // The shadow atlas stays single-sampled with its own coverage ranks.
        float cutoff = mask.x;
        if (aa.z > 0.0)
        {
            float ramp = smoothstep(aa.x, aa.y, distance(input.WorldPosition, cameraPosition));
            float radius = min(cutoff, 1.0 - cutoff) * ramp * aa.z;
            uint rank = CoverageRank(input.Position.xy);
            float threshold = (float((rank * 19u + 23u) & 63u) + 0.5) / 32.0 - 1.0;
            if (aa.w > 0.0)
            {
                threshold = aa.w > 1.0 ? (float(rank >> 4u) + 0.5) * 0.5 - 1.0
                                       : float(uint(input.Position.x) & 1u) - 0.5;
                // Preserve contrast of alpha-tested, coverage-corrected mips.
                radius *= 0.25;
            }
            cutoff += threshold * radius;
        }
        if (alpha < cutoff) discard;
    }
    if (mask.y >= 2.0)
    {
        float r = (float((CoverageRank(input.Position.xy) * 37u + 11u) & 63u) + 0.5) / 64.0;
        if (r < input.CardOrigin.x || r >= input.CardOrigin.y) discard;
        return;
    }
    if (mask.y > 0.5)
    {
        float3 delta = cameraPosition - input.CardOrigin.xyz;
        float len2 = dot(delta, delta);
        float tilt = len2 > 1e-12 ? abs(delta.y) * rsqrt(len2) : 1.0;
        float elevation = min(tilt, mask.z);
        float exposure = smoothstep(0.4, 0.8, elevation);
        if ((uint(input.CardOrigin.w) & 1u) == 0u)
        {
            float2 lateral = delta.xz * rsqrt(max(dot(delta.xz, delta.xz), 1e-12));
            float alignment = abs(dot(lateral, input.Normal.xz));
            exposure = smoothstep(0.78532, 0.975, alignment) * (1.0 - smoothstep(0.4, 1.0, elevation));
        }
        if (exposure < 0.1) discard;
    }
}
#include "MaskedShadows.hlsl"
// The coverage blend ignores source color. Preserve all built-in discards.
float4 OverdrawFragment(MeshOutput input) : SV_Target0
{
    MaskedShadowFragment(input);
    return 0.0;
}
cbuffer PreviewLayerUniform : register(b0, space3)
{
    float4 PreviewLayerTint;
    float4 PreviewLayerMask;
};
float4 EvaluatePreview(MeshOutput input, float4 layerTint, float4 layerMask)
{
    float lengthSquared = dot(input.Normal, input.Normal);
    float3 normal = lengthSquared > 1e-12 ? input.Normal * rsqrt(lengthSquared) : float3(0, 1, 0);
    float3 lightDirection = normalize(float3(0.35, 0.8, 0.6));
    float lighting = 0.28 + 0.72 * max(dot(normal, lightDirection), 0.0);
    float4 color = SampleSurfaceColor(input, layerTint, layerMask);
    return float4(color.rgb * lighting, color.a);
}
float4 MeshFragment(MeshOutput input) : SV_Target0
{
    if (!all(isfinite(input.WorldPosition)) || !all(isfinite(input.NormalUV))) discard;
    ClipLOD(input);
    return EvaluatePreview(input, 0.0, 0.0);
}
float4 TerrainPreviewFragment(MeshOutput input) : SV_Target0
{
    return EvaluatePreview(input, PreviewLayerTint, PreviewLayerMask);
}

struct UIInput {
    [[vk::location(0)]] float2 ClipPosition : TEXCOORD0;
    [[vk::location(1)]] float2 UV : TEXCOORD1;
    [[vk::location(2)]] float4 Color : TEXCOORD2;
};
struct UIOutput {
    float4 Position : SV_Position;
    float2 UV : TEXCOORD0;
    float4 Color : TEXCOORD1;
};
UIOutput UIVertex(UIInput input)
{
    UIOutput output;
    output.Position = float4(input.ClipPosition, 0.0, 1.0);
    output.UV = input.UV;
    output.Color = input.Color;
    return output;
}
float4 UIFragment(UIOutput input) : SV_Target0
{
    return BaseTexture.Sample(BaseSampler, input.UV) * input.Color;
}

// Built-in Lit. Local light visibility is computed on the GPU per view.
// Colors and output are linear. An sRGB render target applies the output transfer
// function; a linear offscreen target intentionally returns linear UNorm pixels.
cbuffer LitUniform : register(b0, space3)
{
    float4 CameraPosition; // XYZ world camera position; W enables direct specular highlights.
    float4 LightDirections[4];
    float4 LightRadiances[4];
    float4 LitParameters; // Metallic, perceptual roughness, normal scale, has normal map.
    float4 Emission;
    float4 NormalTextureST;
    float4 StyleParameters; // Strength, light threshold, transition softness, saturation.
    float4 StylizedShadowTint;
    uint4 GSPClusterDraw;
    float4 PlanarReflection;
    float4 LitLayerTint;
    float4 LitLayerMask;
    float4 LitCoverage;
    float4 LitVegetationAA;
#ifdef GAMESPROUT_MAPPED_LIT
    float4 ORMTextureST;
    float4 TransmissionTextureST;
    float4 SurfaceMapFlags; // Has ORM, has transmission, transmission strength, reserved.
    float4 TransmissionTint;
    float4 ORMTextureRemapScale;
    float4 ORMTextureRemapBias;
#endif
};
struct IndirectVolume
{
    float4 MinimumAndInvBlend;
    float4 InvSizeAndIntensity;
    float4 GridAndAtlasRow;
};
cbuffer EnvironmentUniform : register(b1, space3)
{
    float4 EnvironmentInfo;
    float4 AmbientColor;
    float4 SkyColor;
    float4 EquatorColor;
    float4 GroundColor;
    float4 EnvironmentSH[9];
    float4 AtmosphereParameters;
    float4 AtmosphereFogColor;
    float4 AtmosphereZenithColor;
    float4 AtmosphereHorizonColor;
    float4 SkyTransform;
    float4 ProbeCenter;
    float4 ProbeExtent;
    float4 ProbePosition;
    float4 IndirectInfo;
    IndirectVolume IndirectVolumes[8];
    float4 WeatherLighting; // Diffuse and prefiltered reflection radiance scales.
    float4 WeatherFlashPosition; // XYZ local flash centre; W radius.
    float4 WeatherFlashRadiance;
};
#include "IndirectLighting.hlsl"
#include "Atmosphere.hlsl"
#include "Weather.hlsl"
#include "ToneMapping.hlsl"
// Canonical light clip -> top-first atlas UV. This block is independent from
// scene ambient diffuse; shadows only attenuate the selected direct light.
cbuffer ShadowUniform : register(b2, space3)
{
    float4x4 WorldToShadow[4];
    float4x4 ShadowCameraView;
    float4 CascadeSplits;
    float4 ShadowInfo; // Cascade count, strength, maximum distance, fade start distance.
    float4 CascadeBias[4]; // Depth bias, normal bias, filter tier (hard/low/medium/high). Entry 0 W enables dynamic sampling.
    float4 CascadeAtlas[4];
    float4 DynamicDepth[4]; // Clip Z row for each dynamic cascade.
    float4 DynamicDepthBias;
    float4 StaticScroll[4]; // XY offsets in logical tile UV, wrapped to [0,1).
    float4 CascadeBlendStarts; // Positive for perspective shells; zero for view-depth slices.
};
Texture2D<float> ShadowTexture : register(t2, space2);
SamplerState ShadowSampler : register(s2, space2);
Texture2D<float> DynamicShadowTexture : register(t3, space2);
SamplerState DynamicShadowSampler : register(s3, space2);
#define GSP_CLUSTER_BUILTIN
#ifndef GSP_LIGHT_REGISTER
#define GSP_LIGHT_REGISTER t11
#define GSP_MASK_REGISTER t12
#endif
#include "../../Api/Shaders/ClusterLighting.hlsl"
#include "LocalLighting.hlsl"
#include "PlanarReflection.hlsl"

float SampleShadowVisibility(float2 staticUV, float2 dynamicUV, float2 reference, bool sampleDynamic)
{
    // The layers share a tile but normalize Z independently. A tap is lit
    // only if neither depth test is occluded, before averaging PCF taps.
    float visibility = reference.x <= ShadowTexture.SampleLevel(ShadowSampler, staticUV, 0).r ? 1.0 : 0.0;
    if (sampleDynamic)
        visibility *= reference.y <= DynamicShadowTexture.SampleLevel(DynamicShadowSampler, dynamicUV, 0).r ? 1.0 : 0.0;
    return visibility;
}

float2 ScrollStaticShadowUV(float2 logicalUV, float4 tile, float2 offset)
{
    float2 staticUV = logicalUV + offset;
    return staticUV - step(tile.zw + tile.xy, staticUV) * tile.xy;
}

float FilterShadowVisibility(float2 uv, float2 reference, bool sampleDynamic, float quality,
    float4 tile, float2 texel, float2 staticOffset)
{
    float2 lower = tile.zw + texel * 0.5;
    float2 upper = tile.zw + tile.xy - texel * 0.5;
    [branch] if (quality < 0.5)
    {
        float2 tap = clamp(uv, lower, upper);
        return SampleShadowVisibility(ScrollStaticShadowUV(tap, tile, staticOffset), tap, reference, sampleDynamic);
    }

    // Low bilinearly interpolates four comparisons. Medium and High interpolate
    // 3x3 and 5x5 box averages. Adjacent boxes share every interior tap, so the
    // separable weights are (1-f, 1, ..., 1, f) in each texel-centred axis.
    int radius = quality < 1.5 ? 0 : (quality < 2.5 ? 1 : 2);
    float width = 2 * radius + 1;
    float2 pos = uv / texel - 0.5;
    float2 phase = frac(pos);
    float2 first = (floor(pos) + 0.5 - radius) * texel;
    float2 staticFirst = ScrollStaticShadowUV(first, tile, staticOffset);
    float2 span = width * texel;
    bool contiguous = all(first >= lower) && all(first + span <= upper) && all(staticFirst + span <= upper);

    float visibility = 0.0;
    [loop] for (int y = 0; y <= radius; ++y)
    {
        float2 wy = float2(y == 0 ? 1.0 - phase.y : 1.0, y == radius ? phase.y : 1.0);
        [loop] for (int x = 0; x <= radius; ++x)
        {
            float2 wx = float2(x == 0 ? 1.0 - phase.x : 1.0, x == radius ? phase.x : 1.0);
            float2 offset = float2(x, y) * 2.0 * texel;
            float4 lit;
            [branch] if (contiguous)
            {
                // Gather at the shared corner. HLSL returns BL, BR, TR, TL.
                float2 corner = offset + 0.5 * texel;
                lit = step(reference.x, ShadowTexture.GatherRed(ShadowSampler, staticFirst + corner).wzxy);
                if (sampleDynamic)
                    lit *= step(reference.y, DynamicShadowTexture.GatherRed(DynamicShadowSampler, first + corner).wzxy);
            }
            else
            {
                // At a tile or toroidal cache seam, map each logical texel
                // separately. The dynamic layer always uses unscrolled UVs.
                float2 a = clamp(first + offset, lower, upper);
                float2 b = clamp(first + offset + texel, lower, upper);
                float2 sa = ScrollStaticShadowUV(a, tile, staticOffset);
                float2 sb = ScrollStaticShadowUV(b, tile, staticOffset);
                lit.x = SampleShadowVisibility(sa, a, reference, sampleDynamic);
                lit.y = SampleShadowVisibility(float2(sb.x, sa.y), float2(b.x, a.y), reference, sampleDynamic);
                lit.z = SampleShadowVisibility(float2(sa.x, sb.y), float2(a.x, b.y), reference, sampleDynamic);
                lit.w = SampleShadowVisibility(sb, b, reference, sampleDynamic);
            }
            visibility += dot(wx.xyxy * wy.xxyy, lit);
        }
    }
    return visibility / (width * width);
}

float SampleDirectionalCascade(int cascade, float3 worldPosition, float3 normal, float2 texel)
{
    float3 query = worldPosition + normal * CascadeBias[cascade].y;
    float4 worldQuery = float4(query, 1.0);
    float4 clip = mul(WorldToShadow[cascade], worldQuery);
    float3 ndc = clip.xyz / clip.w;
    float2 localUV = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (any(localUV < 0.0) || any(localUV > 1.0)) return 1.0;
    bool sampleStatic = ndc.z >= 0.0 && ndc.z <= 1.0;
    float dynamicZ = 0.0;
    bool sampleDynamic = CascadeBias[0].w > 0.5;
    if (sampleDynamic)
    {
        dynamicZ = dot(DynamicDepth[cascade], worldQuery) / clip.w;
        sampleDynamic = dynamicZ >= 0.0 && dynamicZ <= 1.0;
    }
    if (!sampleStatic && !sampleDynamic) return 1.0;
    float4 tile = CascadeAtlas[cascade];
    float2 uv = localUV * tile.xy + tile.zw;
    // A zero reference is always lit for a depth texture. This disables the
    // static test outside its fitted depth range without rejecting dynamic Z.
    float2 reference = float2(sampleStatic ? ndc.z - CascadeBias[cascade].x : 0.0,
                              dynamicZ - DynamicDepthBias[cascade]);
    float2 staticOffset = StaticScroll[cascade].xy * tile.xy;
    return FilterShadowVisibility(uv, reference, sampleDynamic, CascadeBias[cascade].z, tile, texel, staticOffset);
}

float DirectionalShadow(float3 worldPosition, float3 normal)
{
    if (ShadowInfo.x < 0.5) return 1.0;
    float3 viewPosition = mul(ShadowCameraView, float4(worldPosition, 1.0)).xyz;
    bool radial = CascadeBlendStarts.x > 0.0;
    float depth = radial ? length(viewPosition) : -viewPosition.z;
    if (depth < 0.0 || depth >= ShadowInfo.z) return 1.0;
    int cascade = 0;
    if (ShadowInfo.x > 1.5 && depth > CascadeSplits.x) cascade = 1;
    if (ShadowInfo.x > 2.5 && depth > CascadeSplits.y) cascade = 2;
    if (ShadowInfo.x > 3.5 && depth > CascadeSplits.z) cascade = 3;
    uint width, height; ShadowTexture.GetDimensions(width, height);
    float2 texel = 1.0 / float2(width, height);
    float blendStart = CascadeBlendStarts[cascade];
    bool inTransition = radial && cascade + 1 < (int)ShadowInfo.x && depth > blendStart;
    float blend = inTransition ? smoothstep(blendStart, CascadeSplits[cascade], depth) : 0.0;
    float visibility = 1.0;
    // Keep one copy of the PCF kernel. Only transition fragments visit two maps.
    [loop] for (int sampleIndex = 0; sampleIndex < (inTransition ? 2 : 1); ++sampleIndex)
    {
        float sampleVisibility = SampleDirectionalCascade(cascade + sampleIndex, worldPosition, normal, texel);
        visibility = sampleIndex == 0 ? sampleVisibility : lerp(visibility, sampleVisibility, blend);
    }
    // A fade starting at the maximum distance leaves the in-range shadow at full strength.
    float fade = 1.0;
    if (depth > ShadowInfo.w)
        fade = saturate((ShadowInfo.z - depth) / (ShadowInfo.z - ShadowInfo.w));
    return 1.0 - (1.0 - visibility) * ShadowInfo.y * fade;
}

Texture2D<float4> NormalTexture : register(t1, space2);
SamplerState NormalSampler : register(s1, space2);

#ifdef GAMESPROUT_MAPPED_LIT
Texture2D<float4> ORMTexture : register(GAMESPROUT_ORM_TEXTURE_REGISTER, space2);
SamplerState ORMSampler : register(GAMESPROUT_ORM_SAMPLER_REGISTER, space2);
Texture2D<float4> TransmissionTexture : register(GAMESPROUT_TRANSMISSION_TEXTURE_REGISTER, space2);
SamplerState TransmissionSampler : register(GAMESPROUT_TRANSMISSION_SAMPLER_REGISTER, space2);
#endif

float3 SafeDirection(float3 value, float3 fallback)
{
    float lengthSquared = dot(value, value);
    return lengthSquared > 1e-12 ? value * rsqrt(lengthSquared) : fallback;
}
float3 SurfaceNormal(MeshOutput input)
{
    float3 normal = SafeDirection(input.Normal, float3(0, 1, 0));
    if (LitParameters.w < 0.5) return normal;

    // Differentiate before adding the texture offset. Keep these gradients
    // for the sampler even when adjacent pixels take different fallbacks.
    float2 uv = input.NormalUV * NormalTextureST.xy + NormalTextureST.zw;
    float3 dx = ddx(input.WorldPosition), dy = ddy(input.WorldPosition);
    float2 rawX = ddx(input.NormalUV), rawY = ddy(input.NormalUV);
    float2 tx = rawX * NormalTextureST.xy, ty = rawY * NormalTextureST.xy;
    float2 uvScale = max(abs(rawX), abs(rawY));
    float3 extent = max(abs(dx), abs(dy));
    float worldScale = max(extent.x, max(extent.y, extent.z));
    if (!all(isfinite(uv)) || !all(isfinite(tx)) || !all(isfinite(ty)) ||
        !all(uvScale > 0.0) || !all(abs(NormalTextureST.xy) > 0.0) ||
        !isfinite(worldScale) || !(worldScale > 0.0)) return normal;

    // Normalize U and V independently. The determinant now tests only the
    // angle between their screen gradients, not UV density or pixel area.
    float2 inverseScale = 1.0 / uvScale;
    float2 signedScale = inverseScale * sign(NormalTextureST.xy);
    float2 x = rawX * signedScale, y = rawY * signedScale;
    float orientation = x.x * y.y - x.y * y.x;
    // Subtracting two rounded interpolants can turn collinear UVs with a
    // large common offset into a spurious frame of either handedness. Bound
    // the error of each normalized difference, then of the two products.
    const float floatEpsilon = 1.1920928955078125e-7;
    float2 error = (2.0 * floatEpsilon * abs(input.NormalUV)) * inverseScale;
    float uncertainty = dot(error, abs(x.yx) + abs(y.yx)) + 2.0 * error.x * error.y;
    if (!(abs(orientation) > max(1e-6, uncertainty))) return normal;

    // Only the sign of the inverse determinant affects the normalized frame.
    // Use a common world scale to preserve shear and non-uniform transforms.
    dx /= worldScale;
    dy /= worldScale;
    float mirror = orientation < 0.0 ? -1.0 : 1.0;
    float3 tangent = (dx * y.y - dy * x.y) * mirror;
    float3 bitangent = (dy * x.x - dx * y.x) * mirror;
    float tangentLengthSq = dot(tangent, tangent);
    tangent -= normal * dot(normal, tangent);
    float projectedLengthSq = dot(tangent, tangent);
    if (!(projectedLengthSq > 1e-12 * tangentLengthSq)) return normal;
    tangent *= rsqrt(projectedLengthSq);
    float3 perpendicular = cross(normal, tangent);
    float alignment = dot(perpendicular, bitangent);
    if (!(alignment * alignment > 1e-12 * dot(bitangent, bitangent))) return normal;
    bitangent = alignment < 0.0 ? -perpendicular : perpendicular;
    float3 mapped = NormalTexture.SampleGrad(NormalSampler, uv, tx, ty).xyz * 2.0 - 1.0;
    mapped.xy *= LitParameters.z;
    mapped = SafeDirection(mapped, float3(0, 0, 1));
    return SafeDirection(tangent * mapped.x + bitangent * mapped.y + normal * mapped.z, normal);
}
float3 DiffuseEnvironment(float3 normal)
{
    int mode = (int)EnvironmentInfo.x;
    if (mode == 1) return AmbientColor.rgb;
    if (mode == 2)
    {
        float y = clamp(normal.y, -1.0, 1.0);
        return y >= 0.0 ? lerp(EquatorColor.rgb, SkyColor.rgb, y) : lerp(EquatorColor.rgb, GroundColor.rgb, -y);
    }
    if (mode == 3 || mode == 4)
    {
        if (mode == 4) normal = InverseSkyYaw(normal, SkyTransform.xy);
        // Public coefficients already contain diffuse convolution E/pi and
        // basis scaling. Preserve signed terms until
        // the complete sum; applying SH constants or pi here would double-scale.
        float basis[9] = {1.0, normal.y, normal.z, normal.x, normal.x * normal.y,
            normal.y * normal.z, 3.0 * normal.z * normal.z - 1.0,
            normal.x * normal.z, normal.x * normal.x - normal.y * normal.y};
        float3 irradiance = 0.0;
        [unroll] for (int index = 0; index < 9; ++index) irradiance += EnvironmentSH[index].rgb * basis[index];
        return max(irradiance, 0.0);
    }
    return 0.0;
}
TextureCube<float4> SpecularEnvironment : register(t5, space2);
SamplerState SpecularEnvironmentSampler : register(s5, space2);
#include "ReflectionProbes.hlsl"

float3 ReflectedEnvironment(float3 world, float3 normal, float3 view, float nDotV, float3 f0,
    float perceptualRoughness, bool spatial)
{
    const float roughness = saturate(perceptualRoughness);
    const float3 ray = reflect(-view, normal);
    const float weight = spatial ? ReflectionProbeWeight(world) : 0.0;
    float3 radiance = 0.0;
    if (weight < 1.0 && SkyTransform.w > 0.0)
    {
        float3 skyRay = InverseSkyYaw(ray, SkyTransform.xy);
        radiance = SpecularEnvironment.SampleLevel(SpecularEnvironmentSampler, skyRay, roughness * SkyTransform.z).rgb * SkyTransform.w;
    }
    if (spatial && weight > 0.0)
        radiance = lerp(radiance, SampleReflectionProbe(world, ray, roughness), weight);

    // Analytic integrated GGX fit (Karis) for the split sum with the prefiltered cube.
    float4 fit = roughness * float4(-1.0, -0.0275, -0.572, 0.022) + float4(1.0, 0.0425, 1.04, -0.04);
    float a = min(fit.x * fit.x, exp2(-9.28 * nDotV)) * fit.x + fit.y;
    float2 scaleBias = float2(-1.04, 1.04) * a + fit.zw;
    return radiance * WeatherLighting.y * max(f0 * scaleBias.x + scaleBias.y, 0.0);
}
void AccumulateDirectLight(float3 light, float3 radiance, float shadow, float stylizedScale, float nDotL, float3 normal,
    float3 view, float nDotV, float alphaSquared, float3 f0, float3 diffuse,
    inout float3 color, inout float3 stylizedDirect, inout float stylizedIllumination)
{
    const float pi = 3.141592653589793;
    float3 halfway = SafeDirection(light + view, normal);
    float nDotH = saturate(dot(normal, halfway));
    float vDotH = saturate(dot(view, halfway));
    float distributionDenominator = nDotH * nDotH * (alphaSquared - 1.0) + 1.0;
    float distribution = alphaSquared / max(pi * distributionDenominator * distributionDenominator, 1e-8);
    // Height-correlated Smith visibility, including the 1/(4 NoL NoV) factor.
    float visibilityL = nDotV * sqrt(nDotL * nDotL * (1.0 - alphaSquared) + alphaSquared);
    float visibilityV = nDotL * sqrt(nDotV * nDotV * (1.0 - alphaSquared) + alphaSquared);
    float visibility = 0.5 / max(visibilityL + visibilityV, 1e-6);
    float fresnelWeight = pow(1.0 - vDotH, 5.0);
    float3 fresnel = f0 + (1.0 - f0) * fresnelWeight;
    float3 specular = CameraPosition.w >= 0.5 ? distribution * visibility * fresnel * pi : 0.0;
    color += (diffuse + specular) * radiance * nDotL * shadow;
    if (StyleParameters.x > 0.0)
    {
        // A soft light band preserves broad painted forms. Screen-space
        // filtering keeps a near-hard author threshold from shimmering.
        float width = max(max(StyleParameters.z, fwidth(nDotL)), 0.001);
        float band = smoothstep(StyleParameters.y - width, StyleParameters.y + width, nDotL);
        float illumination = lerp(nDotL, band, 0.9) * shadow;
        stylizedIllumination = max(stylizedIllumination, illumination * stylizedScale);
        // Keep shiny surfaces legible without tiny, clipped white GGX peaks.
        float3 softSpecular = min(specular, 0.25) * 0.25;
        stylizedDirect += (diffuse * illumination + softSpecular * nDotL * shadow) * radiance;
    }
}

float4 EvaluateLit(MeshOutput input, bool useReflections, bool useSpatialLighting)
{
    float4 base = SampleSurfaceColor(input, LitLayerTint, LitLayerMask);
    ClipLitSurface(input, base.a, CameraPosition.xyz, LitCoverage, LitVegetationAA);
    float3 albedo = saturate(base.rgb);
    float metallic = saturate(LitParameters.x);
    float perceptualRoughness = LitParameters.y;
    float occlusion = 1.0;
#ifdef GAMESPROUT_MAPPED_LIT
    if (SurfaceMapFlags.x > 0.5)
    {
        const float2 uv = input.NormalUV * ORMTextureST.xy + ORMTextureST.zw;
        const float3 sampledORM = ORMTexture.Sample(ORMSampler, uv).rgb;
        const float3 orm = saturate(sampledORM * ORMTextureRemapScale.rgb + ORMTextureRemapBias.rgb);
        occlusion = orm.r;
        perceptualRoughness = orm.g;
        metallic = orm.b;
    }
    float transmission = 0.0;
    if (SurfaceMapFlags.y > 0.5 && SurfaceMapFlags.z > 0.0)
    {
        const float2 uv = input.NormalUV * TransmissionTextureST.xy + TransmissionTextureST.zw;
        transmission = saturate(TransmissionTexture.Sample(TransmissionSampler, uv).r) * saturate(SurfaceMapFlags.z);
    }
#endif
    // The UI roughness is perceptual; GGX alpha is its square. The floor avoids
    // singular, subpixel ideal mirrors without changing the stored author value.
    float alpha = max(perceptualRoughness * perceptualRoughness, 0.0025);
    float alphaSquared = alpha * alpha;
    float3 normal = SurfaceNormal(input);
    // Zero-weight terrain overlays contribute to neither blend channel.
    // Finish the surface derivatives first. Stylized light bands below
    // still need their neighbours for fwidth, even at zero paint weight.
    [branch] if (LitLayerTint.w != 0.0 && base.a == 0.0 && StyleParameters.x <= 0.0)
        return 0.0;
    float3 view = SafeDirection(CameraPosition.xyz - input.WorldPosition, normal);
    float nDotV = max(saturate(dot(normal, view)), 0.0001);
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float3 diffuse = albedo * (0.96 * (1.0 - metallic));
    float3 color = max(Emission.rgb, 0.0);
    // URP's metallic workflow keeps the dielectric 4% reflected fraction out of
    // the diffuse lobe: oneMinusReflectivity = .96 * (1 - metallic). Diffuse
    // irradiance remains independent of the viewing camera.
    float3 irradiance = DiffuseEnvironment(normal);
    if (useSpatialLighting) irradiance = DiffuseIndirectLighting(input.WorldPosition, normal, irradiance);
    irradiance *= WeatherLighting.x;
    float3 ambient = irradiance * diffuse * occlusion;
    color += ambient;
    float3 stylizedDirect = 0.0;
    float stylizedIllumination = 0.0;
    float3 geometricNormal = SafeDirection(input.Normal, float3(0, 1, 0));
    // Orient the geometric normal toward the viewer on either face of thin sheets.
    const float3 viewerSideNormal = dot(geometricNormal, view) < 0.0 ? -geometricNormal : geometricNormal;
    float3 transmittedColor = 0.0;
    [unroll] for (int index = 0; index < 4; ++index)
    {
        float3 light = LightDirections[index].xyz;
        float nDotL = saturate(dot(normal, light));
        const float viewThrough = saturate(dot(-light, view));
        float3 transmissionColor = LitCoverage.w * albedo;
#ifdef GAMESPROUT_MAPPED_LIT
        transmissionColor += transmission * saturate(TransmissionTint.rgb);
#endif
        const float backlight = any(transmissionColor > 0.0) ?
            saturate(dot(-viewerSideNormal, light)) * viewThrough * viewThrough : 0.0;
        if (LightDirections[index].w < 0.5 || max(nDotL, backlight) <= 0.0) continue;
        const float3 shadowNormal = backlight > 0.0 ? -viewerSideNormal : geometricNormal;
        float shadow = LightDirections[index].w > 1.5 ? DirectionalShadow(input.WorldPosition, shadowNormal) : 1.0;
        transmittedColor += transmissionColor * LightRadiances[index].rgb * (backlight * shadow);
        if (nDotL <= 0.0) continue;
        AccumulateDirectLight(light, LightRadiances[index].rgb, shadow, 1.0, nDotL, normal, view, nDotV,
            alphaSquared, f0, diffuse, color, stylizedDirect, stylizedIllumination);
    }
    GSPClusterAddress address = GSPClusterAt(input.Position);
    bool diffuseOnly = CameraPosition.w < 0.5 && StyleParameters.x <= 0.0 && LitCoverage.w == 0.0;
    // Fetch adjacent words together without changing the accumulation order.
    // GSPClusterMask returns zero for an absent high word in the last pair.
    [loop] for (uint first = 0u; first < address.Words; first += 2u)
    {
        uint2 masks = uint2(GSPClusterMask(address, first), GSPClusterMask(address, first + 1u));
        if ((masks.x | masks.y) == 0u) continue;
        [unroll] for (uint lane = 0u; lane < 2u; ++lane)
        {
            uint word = first + lane;
            uint bits = masks[lane];
            if (bits == 0u) continue;
            // The same mask and light order apply. For an entire word of
            // matching diffuse point lights we need only position and radiance,
            // and no divergent BRDF, cone, layer or shadow tests per light.
            [branch] if (diffuseOnly && GSPPointWordMatchesLayer(word))
            {
                [loop] while (bits != 0u)
                {
                    GSPClusterLight pointLight = GSPGetClusterLight(32u * word + uint(firstbitlow(bits)));
                    bits &= bits - 1u;
                    float3 delta = pointLight.PositionRange.xyz - input.WorldPosition;
                    float d2 = dot(delta, delta);
                    float3 toLight = delta * rsqrt(max(d2, 1e-12));
                    float cosine = d2 > 1e-12 ? saturate(dot(normal, toLight)) : saturate(dot(normal, normal));
                    float attenuation = LocalLightAttenuation(delta, d2, pointLight.PositionRange.w);
                    color += diffuse * (pointLight.Radiance.rgb * attenuation) * cosine;
                }
                continue;
            }
            [loop] while (bits != 0u)
            {
                GSPClusterLight local = GSPGetClusterLight(32u * word + uint(firstbitlow(bits)));
                bits &= bits - 1u;
                if (!GSPMatchesLayer(local)) continue;
                float3 delta = local.PositionRange.xyz - input.WorldPosition;
                float distanceSquared = dot(delta, delta);
                float3 light = SafeDirection(delta, normal);
                float nDotL = saturate(dot(normal, light));
                float viewThrough = saturate(dot(-light, view));
                float backlight = LitCoverage.w * saturate(dot(-viewerSideNormal, light)) * viewThrough * viewThrough;
                if (max(nDotL, backlight) <= 0.0) continue;
                float attenuation = LocalLightAttenuation(delta, distanceSquared, local.PositionRange.w);
                float outer = local.DirectionOuter.w;
                if (outer >= 0.0)
                {
                    float cosine = dot(-light, local.DirectionOuter.xyz);
                    float width = local.InnerCosine - outer;
                    float cone = width > 0.0 ? saturate((cosine - outer) / width) : step(outer, cosine);
                    attenuation *= cone * cone;
                }
                if (attenuation <= 0.0) continue;
                int shadowSlot = int(local.ShadowSlot) - 1;
                float3 shadowNormal = backlight > 0.0 ? -viewerSideNormal : geometricNormal;
                float shadow = shadowSlot >= 0 ? SpotShadow(shadowSlot, input.WorldPosition, shadowNormal) : 1.0;
                transmittedColor += albedo * local.Radiance.rgb * (attenuation * backlight * shadow);
                if (nDotL <= 0.0) continue;
                AccumulateDirectLight(light, local.Radiance.rgb * attenuation, shadow, saturate(attenuation), nDotL, normal, view, nDotV,
                    alphaSquared, f0, diffuse, color, stylizedDirect, stylizedIllumination);
            }
        }
    }
    if (WeatherFlashRadiance.w > 0.5)
    {
        float3 delta = WeatherFlashPosition.xyz - input.WorldPosition;
        float3 flashDirection = SafeDirection(delta, normal);
        float fade = saturate(1.0 - dot(delta, delta) / (WeatherFlashPosition.w * WeatherFlashPosition.w));
        float facing = saturate(dot(normal, flashDirection));
        if (fade > 0.0 && facing > 0.0)
            AccumulateDirectLight(flashDirection, WeatherFlashRadiance.rgb * (fade * fade), 1.0, fade, facing,
                normal, view, nDotV, alphaSquared, f0, diffuse, color, stylizedDirect, stylizedIllumination);
    }
    if (StyleParameters.x > 0.0)
    {
        // Occluded and back-facing regions retain real ambient light, tinted
        // by the material. No ambient or direct illumination is fabricated.
        float3 ambientTint = lerp(StylizedShadowTint.rgb, float3(1, 1, 1), saturate(stylizedIllumination));
        float3 stylized = max(Emission.rgb, 0.0) + ambient * ambientTint + stylizedDirect;
        float luminance = dot(stylized, float3(0.2126, 0.7152, 0.0722));
        stylized = max(lerp(luminance.xxx, stylized, StyleParameters.w), 0.0);
        color = lerp(color, stylized, StyleParameters.x);
    }
    color += transmittedColor;
    if (useSpatialLighting)
        color = ApplyPlanarReflection(color,
            ReflectedEnvironment(input.WorldPosition, normal, view, nDotV, f0, perceptualRoughness, true) * occlusion,
            input.Position.xy, input.WorldPosition.y, normal, view, saturate(perceptualRoughness), f0);
    else if (useReflections)
        color += ReflectedEnvironment(input.WorldPosition, normal, view, nDotV, f0, perceptualRoughness, false) * occlusion;
    return float4(ApplySceneFog(color, input.WorldPosition), base.a);
}

#ifdef GAMESPROUT_MAPPED_LIT
float4 LitMappedFragment(MeshOutput input) : SV_Target0
{
    return EvaluateLit(input, false, false);
}

float4 LitMappedEnvironmentFragment(MeshOutput input) : SV_Target0
{
    return EvaluateLit(input, true, false);
}

float4 LitMappedSpatialFragment(MeshOutput input) : SV_Target0
{
    return EvaluateLit(input, false, true);
}
#else
float4 LitFragment(MeshOutput input) : SV_Target0
{
    return EvaluateLit(input, false, false);
}

float4 LitEnvironmentFragment(MeshOutput input) : SV_Target0
{
    return EvaluateLit(input, true, false);
}

float4 LitSpatialFragment(MeshOutput input) : SV_Target0
{
    return EvaluateLit(input, false, true);
}
#endif

struct GridInput {
    [[vk::location(0)]] float3 Position : TEXCOORD0;
    [[vk::location(1)]] float4 Color : TEXCOORD1;
};
struct GridOutput {
    float4 Position : SV_Position;
    float4 Color : TEXCOORD0;
};
GridOutput GridVertex(GridInput input) {
    GridOutput output;
    output.Position = mul(ViewProjection, float4(input.Position, 1.0));
    output.Color = input.Color;
    return output;
}
float4 GridFragment(GridOutput input) : SV_Target0 {
    return input.Color;
}

// SDL GPU requires a fragment stage even for a depth-only graphics pipeline.
// Depth draws do not need the material inputs or color-pass interpolants.
cbuffer ShadowDrawUniform : register(b0, space1)
{
    column_major float4x4 ShadowModel;
    column_major float4x4 ShadowViewProjection;
    float4 ShadowRenderOrigin;
    float4 ShadowWind;
};

float4 ShadowVertex([[vk::location(0)]] float3 position : TEXCOORD0) : SV_Position
{
    return mul(ShadowViewProjection, mul(ShadowModel, float4(position, 1.0)));
}

float4 InstancedShadowVertex([[vk::location(0)]] float3 position : TEXCOORD0,
    [[vk::location(4)]] uint slot : TEXCOORD4) : SV_Position
{
    InstanceTransform instance = InstanceTransforms[slot & 0x01ffffffu];
    return mul(ShadowViewProjection, float4(BentPosition(instance, position, ShadowRenderOrigin.xyz,
        VegetationShear(instance, ShadowWind)), 1.0));
}

float4 SkinnedShadowVertex([[vk::location(0)]] float3 position : TEXCOORD0,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5) : SV_Position
{
    float4x4 skin = SkinBones[bones.x] * weights.x + SkinBones[bones.y] * weights.y
                 + SkinBones[bones.z] * weights.z + SkinBones[bones.w] * weights.w;
    float3 skinnedPosition = mul(skin, float4(position, 1.0)).xyz;
    return mul(ShadowViewProjection, mul(ShadowModel, float4(skinnedPosition, 1.0)));
}

float4 InstancedSkinnedShadowVertex([[vk::location(0)]] float3 position : TEXCOORD0,
    [[vk::location(4)]] uint4 bones : TEXCOORD4, [[vk::location(5)]] float4 weights : TEXCOORD5,
    [[vk::location(6)]] uint slot : TEXCOORD6) : SV_Position
{
    float3 skinned = mul(BlendInstanceSkin(slot, bones, weights), float4(position, 1.0));
    InstanceTransform instance = InstanceTransforms[slot];
    return mul(ShadowViewProjection, float4(InstancePosition(instance, skinned, ShadowRenderOrigin.xyz), 1.0));
}

void ShadowFragment() {}
