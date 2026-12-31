// Relocate the public include after zero material textures and uniforms.
#define t23 t0
#define s23 s0
#define t24 t1
#define t25 t2
#define b11 b0
#define b12 b1
#include "../../Api/Shaders/ClusteredLighting.hlsl"

cbuffer GameSproutDraw : register(b0, space1)
{
    column_major float4x4 Model;
    column_major float4x4 ViewProjection;
    column_major float4x4 NormalMatrix;
    column_major float4x4 ObjectToClip;
};
struct Varyings
{
    float4 Position : SV_Position;
    float3 World : TEXCOORD0;
};
Varyings DisplacedVertex([[vk::location(0)]] float3 position : TEXCOORD0)
{
    float4 displaced = float4(position - float3(8, 0, 0), 1);
    Varyings o;
    o.Position = mul(ObjectToClip, displaced);
    o.World = mul(Model, displaced).xyz;
    return o;
}
float4 DisplacedFragment(Varyings input) : SV_Target0
{
    return float4(GameSproutLocalLighting(input.Position, input.World, float3(0,0,1)), 1);
}
void DisplacedDepth() {}
