cbuffer GameSproutDraw : register(b0, space1) {
    column_major float4x4 Model;
    column_major float4x4 ViewProjection;
    column_major float4x4 NormalMatrix;
    column_major float4x4 ObjectToClip;
};
struct Varyings {
    float4 Position : SV_Position;
    float3 World : TEXCOORD0;
};
Varyings LayerVertex([[vk::location(0)]] float3 position : TEXCOORD0) {
    Varyings o;
    float4 world = mul(Model, float4(position, 1));
    o.Position = mul(ObjectToClip, float4(position, 1));
    o.World = world.xyz;
    return o;
}
cbuffer GameSproutFrame : register(b0, space3) {
    float4 Time;
    float4 CameraPosition;
    float4 MainLightDirection;
    float4 MainLightColor;
};
cbuffer TestExpectation : register(b1, space3) {
    float4 Origin;
};
float4 LayerFragment(Varyings input) : SV_Target0 {
    // Absolute positions remain observable even with a camera-relative clip transform.
    bool validWorld = all(abs(input.World-Origin.xyz) < float3(4, 2, 0.5));
    bool validEye = all(abs(CameraPosition.xyz-(Origin.xyz+float3(-3,1,-8))) < 0.02);
    return validWorld && validEye ? float4(0,1,0,Origin.w) : float4(0,0,1,1);
}
