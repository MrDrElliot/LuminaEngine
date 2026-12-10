#define MATERIAL_SHADOW_PASS 1
#include "Includes/SurfaceShading.slang"

// Plain cutoff rather than hashed since PCF already filters the shadow map; never name the material token above its one real site.

float ShadowMaskedOpacity(FMaskedVertexOutput Input)
{
    uint EntityID           = MaskedEntityID(Input);
    uint MaterialIndex      = Input.MaterialIndex;
    bool bReceiveShadow     = (MaskedInstanceFlags(Input) & (uint)EInstanceFlags::ReceiveShadow) != 0u;
    float3 WorldNormal      = MaskedWorldNormal(Input);
    float3 ViewPosition     = MaskedShadowViewPosition(Input);
    float3 WorldPosition    = mul(GetInverseCameraView(), float4(ViewPosition, 1.0)).xyz;
    float3 WorldPositionExcludingOffsets = MaskedWorldPosNoWPO(Input, WorldPosition);
    float2 UV0              = Input.UV;
    float2 UV1              = MaskedUV1(Input);
    float4 VertexColor      = MaskedVertexColor(Input);
    float4 WorldTangent     = MaskedWorldTangent(Input);
    float2 UV1_DDX          = ddx(UV1);
    float2 UV1_DDY          = ddy(UV1);
    float2 UV0_DDX          = ddx(UV0);
    float2 UV0_DDY          = ddy(UV0);
    float3 WorldPosition_DDX = ddx(WorldPosition);
    float3 WorldPosition_DDY = ddy(WorldPosition);
    float3 WorldPositionExcludingOffsets_DDX = ddx(WorldPositionExcludingOffsets);
    float3 WorldPositionExcludingOffsets_DDY = ddy(WorldPositionExcludingOffsets);
    float4 VertexColor_DDX   = ddx(VertexColor);
    float4 VertexColor_DDY   = ddy(VertexColor);

    $MATERIAL_INPUTS

    return Material.Opacity;
}

[shader("fragment")]
void FragmentMain(FMaskedVertexOutput Input, uint ViewportIndex : SV_ViewportArrayIndex)
{
    const uint CullViewIndex = MeshletPass().CullViewIndex + (IsMultiViewShadowDraw() ? ViewportIndex : 0u);
    // A close caster rasters its whole meshlet at the finest level, so texels outside this frame's pages skip the opacity graph.
    if (IsVirtualShadowFragmentSkipped(CullViewIndex, Input.Position))
    {
        discard;
    }
    if (ShadowMaskedOpacity(Input) < GetMaterialOpacityClip(Input.MaterialIndex))
    {
        discard;
    }

    // A virtual shadow level has no depth target, so a kept fragment writes its own depth into the page pool.
    WriteVirtualShadowDepth(CullViewIndex, Input.Position);
}
