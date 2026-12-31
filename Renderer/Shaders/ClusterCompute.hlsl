// SDL compute bindings: inputs in set 0, outputs in set 1, uniforms in set 2.
// Every dispatch writes its entire destination; pass boundaries order the levels.
RWStructuredBuffer<uint> Output : register(u0, space1);
cbuffer Reduction : register(b0, space2) { uint4 Size; }; // source extent, destination extent
Texture2D<float> SceneDepth : register(t0, space0);
SamplerState DepthSampler : register(s0, space0);
StructuredBuffer<uint> Previous : register(t0, space0);

// A diagnostic can outlive the prepass attachment contents when transparent
// shaders write depth during color. Keep the very same samples as FirstHiZ.
[numthreads(8,8,1)]
void CopyPrepass(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= Size.xy)) return;
    float z = SceneDepth.SampleLevel(DepthSampler, (float2(id.xy) + 0.5) / float2(Size.xy), 0);
    Output[id.y * Size.x + id.x] = asuint(z);
}

[numthreads(8,8,1)]
#ifdef GSP_FIRST_LEVEL
void FirstHiZ(uint3 id : SV_DispatchThreadID)
#else
void BuildHiZ(uint3 id : SV_DispatchThreadID)
#endif
{
    if (any(id.xy >= Size.zw)) return;
    // Reverse Z. A clear sample keeps the far end open. The first plane
    // remains the min pyramid sampled by the depth debugger, the second
    // stores the nearest covered depth. Replicate odd trailing edges.
    float farthest = 1.0;
    float nearest = 0.0;
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        uint2 p = min(2u * id.xy + uint2(i & 1u, i >> 1u), Size.xy - 1u);
#ifdef GSP_FIRST_LEVEL
        float z = SceneDepth.SampleLevel(DepthSampler, (float2(p) + 0.5) / float2(Size.xy), 0);
        nearest = max(nearest, z);
#else
        uint offset = p.y * Size.x + p.x;
        float z = asfloat(Previous[offset]);
        nearest = max(nearest, asfloat(Previous[offset + Size.x * Size.y]));
#endif
        farthest = min(farthest, z);
    }
    uint destination = id.y * Size.z + id.x;
    Output[destination] = asuint(farthest);
    Output[destination + Size.z * Size.w] = asuint(nearest);
}

StructuredBuffer<uint4> Lights : register(t0, space0);
StructuredBuffer<uint> TileDepth : register(t1, space0);
cbuffer Culling : register(b0, space2)
{
    float4 AxisX, AxisY, AxisZ, AxisW;
    uint4 Extent; // pixels, local light count, base word
};
groupshared uint FullMask;
groupshared uint OpaqueMask;

bool MayReach(float4 lhs, float4 rhs, float4 sphere)
{
    float4 plane = lhs - rhs;
    float support = sphere.w * length(plane.xyz);
    float4 center = float4(sphere.xyz, 1.0);
    // Bound the terms before subtraction. In a distant oblique view the
    // projected Z and depth*W can nearly cancel even for a small light.
    float guard = (dot(abs(lhs) + abs(rhs), abs(center)) + support + 1.0) * 0.00001;
    return !(dot(plane, center) + support < -guard);
}

// A sphere can overlap each face in isolation yet miss a tile's edge or
// corner. Every nonnegative combination of the six inward planes also
// contains every possible receiver. Test one such separating plane using
// the projected violations as weights. A degenerate sum never rejects.
bool MayReachCorner(float2 lo, float2 hi, float farthest, float nearest, float4 sphere)
{
    float4 center = float4(sphere.xyz, 1.0);
    float4 combined = 0;
    float error = 0;
    [unroll] for (uint i = 0; i < 3; ++i)
    {
        float4 axis = i == 0 ? AxisX : i == 1 ? -AxisY : AxisZ;
        float lower = i == 0 ? lo.x : i == 1 ? lo.y : farthest;
        float upper = i == 0 ? hi.x : i == 1 ? hi.y : nearest;
        bool below = dot(axis - 0.5 * (lower + upper) * AxisW, center) < 0.0;
        float4 bound = (below ? lower : upper) * AxisW;
        float4 plane = below ? axis - bound : bound - axis;
        float weight = max(0.0, -dot(plane, center)) / max(dot(plane.xyz, plane.xyz), 1e-20);
        combined += weight * plane;
        float4 scale = abs(axis) + abs(bound);
        error += weight * (dot(scale, abs(center)) + sphere.w * length(scale.xyz) + 1.0);
    }
    float support = sphere.w * length(combined.xyz);
    // Every input bound already includes a unit guard. Keep the tolerance
    // homogeneous in the weights, even for small lights next to a corner.
    return !(dot(combined, center) + support < -error * 0.00002);
}

// Slice boundaries use the same monotonic reverse-Z mapping as shading.
// Plane tests operate on the actual clip rows, including an oblique mirror.
float Boundary(uint index)
{
    float4 p = asfloat(Lights[1]);
    float d = exp2(float(index) / p.w + p.z);
    return Lights[3].x != 0u ? p.y - p.x * d : p.y / d - p.x;
}
[numthreads(32,1,1)]
void CullClusters(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint4 grid = Lights[0];
    uint tiles = grid.x * grid.y;
    uint cell = group.y * grid.x + group.x;
    if (cell >= tiles + 64u) return;
    uint word = group.z + Extent.w;
    uint index = word * 32u + lane;
    if (lane == 0u) { FullMask = 0; OpaqueMask = 0; }
    GroupMemoryBarrierWithGroupSync();
    if (index < Extent.z)
    {
        float4 sphere = asfloat(Lights[4u + 4u * index]);
        uint bit = 1u << lane;
        if (cell < tiles)
        {
            // Planes face inwards. A range sphere encloses the entire point
            // or spot contribution, including cones crossing the camera plane.
            float2 lo = float2(group.xy * grid.w) * 2.0 / float2(Extent.xy) - 1.0;
            float2 hi = float2((group.xy + 1u) * grid.w) * 2.0 / float2(Extent.xy) - 1.0;
            if (MayReach(AxisX, lo.x * AxisW, sphere) && MayReach(hi.x * AxisW, AxisX, sphere) &&
                MayReach(-AxisY, lo.y * AxisW, sphere) && MayReach(hi.y * AxisW, -AxisY, sphere))
            {
                InterlockedOr(FullMask, bit);
                float farthest = asfloat(TileDepth[cell]);
                float nearest = asfloat(TileDepth[cell + tiles]);
                if ((farthest == 0.0 || MayReach(AxisZ, farthest * AxisW, sphere)) &&
                    MayReach(nearest * AxisW, AxisZ, sphere) &&
                    MayReachCorner(lo, hi, farthest, nearest, sphere))
                    InterlockedOr(OpaqueMask, bit);
            }
        }
        else
        {
            uint z = cell - tiles;
            if ((z == 0u || MayReach(Boundary(z) * AxisW, AxisZ, sphere)) &&
                (z == 63u || MayReach(AxisZ, Boundary(z + 1u) * AxisW, sphere)))
                InterlockedOr(FullMask, bit);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0u)
    {
        Output[(cell < tiles ? cell : cell + tiles) * grid.z + word] = FullMask;
        if (cell < tiles) Output[(cell + tiles) * grid.z + word] = OpaqueMask;
    }
}
