// Three float4s per original render vertex. Metadata uses the spare P/N lanes.
StructuredBuffer<float4> Base : register(t0, space0);
StructuredBuffer<float4> Delta : register(t1, space0);
StructuredBuffer<float> Factor : register(t2, space0);
RWStructuredBuffer<float4> Result : register(u0, space1);
cbuffer Geometry : register(b0, space2) { uint4 Range; };

[numthreads(64,1,1)]
void MorphVertices(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x + id.y * Range.y;
    if (i >= Range.x) return;
    uint j = i * 3;
    precise float4 p = Base[j];
    float4 n = Base[j+1], t = Base[j+2];
    uint first = asuint(p.w), count = asuint(n.w);
    for (uint k = 0; k < count; ++k)
    {
        uint d = (first + k) * 3;
        float4 dp = Delta[d];
        float w = Factor[asuint(dp.w)];
        p.xyz += w * dp.xyz;
        n.xyz += w * Delta[d+1].xyz;
        t.xyz += w * Delta[d+2].xyz;
    }
    float3 normal = dot(n.xyz,n.xyz) > 1e-20 ? n.xyz : Base[j+1].xyz;
    float3 unit = dot(normal,normal) > 1e-20 ? normalize(normal) : float3(0,1,0);
    float3 axis = abs(unit.x) < 0.9 ? float3(1,0,0) : float3(0,1,0);
    float3 tangent = t.xyz - unit * dot(t.xyz,unit);
    if (dot(tangent,tangent) <= 1e-20) tangent = cross(axis,unit);
    Result[j] = float4(p.xyz,1);
    Result[j+1] = float4(unit,0);
    Result[j+2] = float4(normalize(tangent),t.w);
}

// Keep the CPU reference's rounded float edges. Scale both by one exact
// binary power so neither a large area nor a near-cancelling product is lost.
// Split 24-bit significands in half to recover each product's low part.
// The order here is significant even on devices that contract multiply-adds.
float3 SurfaceArea(float3 u, float3 v)
{
    precise float3 hiU = asfloat((asuint(u)+0x800u)&0xfffff000u);
    precise float3 hiV = asfloat((asuint(v)+0x800u)&0xfffff000u);
    precise float3 loU = u-hiU, loV = v-hiV;
    precise float3 p = u.yzx*v.zxy, q = u.zxy*v.yzx;
    precise float3 ep = (((hiU.yzx*hiV.zxy-p)+hiU.yzx*loV.zxy)+loU.yzx*hiV.zxy)+loU.yzx*loV.zxy;
    precise float3 eq = (((hiU.zxy*hiV.yzx-q)+hiU.zxy*loV.yzx)+loU.zxy*hiV.yzx)+loU.zxy*loV.yzx;
    precise float3 area = (p-q)+(ep-eq);
    return area;
}

// Surface records are eight float4s. Only the two optional computed input
// streams vary as weights change. All coordinates are pre-skin, mesh local.
float3 RotateSurface(float3 v, float3 t0, float3 n0, float3 t, float3 n)
{
    return t*dot(t0,v) + cross(n,t)*dot(cross(n0,t0),v) + n*dot(n0,v);
}
float3 MixDirection(float3 v, float3 rotated, float w)
{
    float3 mixed = v*(1-w)+rotated*w;
    return dot(mixed,mixed)<=1e-12 ? v : mixed;
}
float4 OwnVertex(uint j)
{
    return float4(Factor[j], Factor[j+1], Factor[j+2], Factor[j+3]);
}

[numthreads(64,1,1)]
void FollowSurface(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x + id.y * Range.y;
    if (i >= Range.x) return;
    uint k = i*8, j = i*3;
    float4 data = Base[k];
    float w = data.w;
    float3 rest = Base[k+5].xyz;
    float3 p = rest, n = Base[k+6].xyz;
    float4 tangent = Base[k+7];
    if (Range.w) {
        p = OwnVertex(j*4).xyz;
        n = OwnVertex(j*4+4).xyz;
        tangent = OwnVertex(j*4+8);
    }
    if (w>0) {
        float4 bary = Base[k+1], t0 = Base[k+2], n0 = Base[k+3];
        float3 offset = float3(bary.w,t0.w,n0.w);
        float3 t = t0.xyz, normal = n0.xyz, anchor = Base[k+4].xyz;
        if (Range.z) {
            uint3 indices = asuint(data.xyz)*3;
            float3 a = Delta[indices.x].xyz, b = Delta[indices.y].xyz, c = Delta[indices.z].xyz;
            anchor = a*bary.x + b*bary.y + c*bary.z;
            float3 u = b-a, v = c-a;
            float3 extent = max(abs(u),abs(v));
            float scale = max(extent.x,max(extent.y,extent.z));
            if (scale>0) {
                uint exponent = clamp(asuint(scale)>>23,1u,253u);
                float factor = asfloat((254u-exponent)<<23);
                precise float3 ab = u*factor, ac = v*factor;
                float3 area = SurfaceArea(ab,ac);
                precise float extentScale = scale*factor;
                precise float ss = extentScale*extentScale;
                precise float magnitude = area.x*area.x+area.y*area.y+area.z*area.z;
                if (magnitude>1e-12*(ss*ss)) {
                    t = normalize(ab);
                    // Match MakeSurfaceFrame for thin triangles, where the
                    // cross product can retain a component along the tangent.
                    normal = normalize(area-t*dot(t,area));
                }
            }
        }
        float3 moved = anchor + (t*offset.x+cross(normal,t)*offset.y+normal*offset.z)
                       + RotateSurface(p-rest,t0.xyz,n0.xyz,t,normal);
        p = p*(1-w)+moved*w;
        if (dot(n,n)>0) n = normalize(MixDirection(n,RotateSurface(n,t0.xyz,n0.xyz,t,normal),w));
        float3 d = tangent.xyz;
        if (dot(d,d)>0) {
            d = MixDirection(d,RotateSurface(d,t0.xyz,n0.xyz,t,normal),w);
            d -= n*dot(d,n);
            if (dot(d,d)<=1e-12) d = cross(abs(n.x)<.8 ? float3(1,0,0) : float3(0,1,0),n);
            tangent.xyz = normalize(d);
        }
    }
    Result[j] = float4(p,1);
    Result[j+1] = float4(n,0);
    Result[j+2] = tangent;
}
