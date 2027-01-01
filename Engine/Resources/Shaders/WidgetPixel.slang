#pragma once
#include "Includes/Fog.slang"

struct FragmentInput
{
    float2 UV                           : TEXCOORD0;
    float4 Tint                         : TINT;
    nointerpolation uint TextureIndex   : TEXTURE_INDEX;
    nointerpolation uint EntityID       : ENTITY_ID;
    nointerpolation uint Flags          : WIDGET_FLAGS;
    float3 ViewPos                      : VIEW_POSITION;
};

// The scene behind is fogged and tone mapped already, so the page shows only as much as the fog in front lets through.
float SeenThroughFog(float3 ViewPos)
{
    const float4 Clip = mul(GetCameraProjection(), float4(ViewPos, 1.0));
    return Fog_EvaluateAtViewPos(ViewPos, Clip.xy / Clip.w * 0.5 + 0.5).a;
}

// Drawn after tone mapping onto the display-referred target, so the page's sRGB colors are written as they are.
[shader("fragment")]
float4 FragmentMain(FragmentInput Input) : SV_Target0
{
    float4 Texel = FTexture2D(Input.TextureIndex).Sample(Samplers::AnisoClamp, Input.UV) * Input.Tint;

    if (Texel.a < 0.01)
    {
        discard;
    }
    if ((Input.Flags & WIDGET_FLAG_FOG) != 0u)
    {
        Texel.a *= SeenThroughFog(Input.ViewPos);
    }

    return Texel;
}
