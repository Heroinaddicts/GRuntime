// A small author-independent fixture. Both variants consume P/N/T, the same
// coverage function, and the same original mesh UV/color, including defaults.
cbuffer Draw : register(b0,space1) {
    float4x4 Model, ViewProjection, Normal, ObjectToClip;
};
struct Bone {float4 Row0, Row1, Row2;};
StructuredBuffer<uint> Offsets : register(t0,space0);
StructuredBuffer<Bone> Palette : register(t1,space0);
struct Vertex {
    [[vk::location(0)]] float3 P : TEXCOORD0;
    [[vk::location(1)]] float3 N : TEXCOORD1;
    [[vk::location(2)]] float4 C : TEXCOORD2;
    [[vk::location(3)]] float2 UV : TEXCOORD3;
    [[vk::location(7)]] float4 T : TEXCOORD7;
};
struct Varying {float4 P:SV_Position;float4 C:TEXCOORD0;float Coverage:TEXCOORD1;};
Varying TestVertex(Vertex v) {
    Varying o;
    o.P=mul(ObjectToClip,float4(v.P,1));
    o.C=v.C*float4(.5+.4*v.N.x,.5+.4*v.T.y,.5+.4*v.T.w,1);
    o.Coverage=v.UV.x-.3;
    return o;
}
Varying TestSkin(Vertex v, [[vk::location(4)]] uint4 indices:TEXCOORD4,
    [[vk::location(5)]] float4 weights:TEXCOORD5, [[vk::location(6)]] uint slot:TEXCOORD6) {
    Bone b=Palette[Offsets[slot]+indices.x];
    v.P=mul(float3x4(b.Row0,b.Row1,b.Row2),float4(v.P,1))*weights.x;
    return TestVertex(v);
}
// Probe the actual computed stream before skinning. Report any offending
// vertex in red, so even subpixel displacement errors survive rasterization.
float4 CheckVertex(Vertex v) {
    float3 p=float3((v.UV-.5)*.5,0)+float3(.75,0,0);
    float3 n=float3(.6,0,.8);
    float3 t=normalize(float3(.64,.75,-.48));
    // A chord of 0.0017453 on the unit sphere is just under 0.1 degrees.
    bool ok=length(v.P-p)<=.0001 && length(v.N-n)<=.0017453 &&
        length(v.T.xyz-t)<=.0017453 && v.T.w==-1;
    return float4(ok?float3(0,1,0):float3(1,0,0),v.C.a);
}
Varying PrecisionVertex(Vertex v) {
    Varying o=TestVertex(v);
    o.C=CheckVertex(v);
    o.Coverage=1;
    return o;
}
Varying PrecisionSkin(Vertex v, [[vk::location(4)]] uint4 indices:TEXCOORD4,
    [[vk::location(5)]] float4 weights:TEXCOORD5, [[vk::location(6)]] uint slot:TEXCOORD6) {
    Varying o=TestSkin(v,indices,weights,slot);
    o.C=CheckVertex(v);
    o.Coverage=1;
    return o;
}
float4 TestColor(Varying v):SV_Target {clip(min(v.Coverage,v.C.a));return float4(v.C.rgb,v.C.a*.5);}
void TestDepth(Varying v) {clip(min(v.Coverage,v.C.a));}
