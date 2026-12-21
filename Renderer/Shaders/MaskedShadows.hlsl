// A depth-only masked caster uses the regular mesh vertex variants so that
// UV transforms, vertex tint, skinning and instance normals match the lit pass.
cbuffer ShadowMaskUniform : register(b0, space3)
{
    float4 ShadowMaskCamera;
    float4 ShadowMaskParameters;
    float4 ShadowMaskAA;
};

void MaskedShadowFragment(MeshOutput input)
{
    // Keep the same varying layout as the lit pass. D3D12 packs CardOrigin
    // after the interpolated world position and the unscaled UVs.
    if (!all(isfinite(input.WorldPosition)) || !all(isfinite(input.NormalUV))) discard;
    float alpha = SampleSurfaceColor(input, 0.0, 0.0).a;
    ClipLitSurface(input, alpha, ShadowMaskCamera.xyz, ShadowMaskParameters, ShadowMaskAA);
}
