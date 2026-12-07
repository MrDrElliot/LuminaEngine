#pragma once
#include "Includes/TextCommon.slang"

struct VertexOutput
{
    float2 UV                       : TEXCOORD0;
    nointerpolation float4 Color    : COLOR0;
    nointerpolation uint EntityID   : ENTITY_ID;
    float4 Position                 : SV_Position;
};

[shader("vertex")]
VertexOutput VertexMain(uint VertexIndex : SV_VulkanVertexID, uint InstanceIndex : SV_VulkanInstanceID)
{
    FGPUGlyph Glyph = Pass().Glyphs.Get(InstanceIndex);

    const float2 Corner = kTextQuadCorners[VertexIndex];

    // Lerp the quad bounds in the text plane, then map into world via the plane basis.
    const float2 Plane    = lerp(Glyph.PlaneMin, Glyph.PlaneMax, Corner);
    // A billboard carries only its em size in the axes, and faces the camera here so nothing is resent as the view turns.
    const bool   bBillboard = (Glyph.Flags & GLYPH_FLAG_BILLBOARD) != 0u;
    const float3 Right      = bBillboard ? GetCameraRight() * length(Glyph.Right) : Glyph.Right;
    const float3 Up         = bBillboard ? GetCameraUp() * length(Glyph.Up) : Glyph.Up;
    const float3 WorldPos   = Glyph.Origin + Right * Plane.x + Up * Plane.y;

    // Atlas row 0 is the top, so the plane-top corner (Corner.y == 1) maps to UVRect.y.
    const float U = lerp(Glyph.UVRect.x, Glyph.UVRect.z, Corner.x);
    const float V = lerp(Glyph.UVRect.w, Glyph.UVRect.y, Corner.y);

    VertexOutput Output;
    Output.UV       = float2(U, V);
    Output.Color    = UnpackColor(Glyph.Color);
    Output.Color.rgb *= Glyph.Intensity;
    Output.EntityID = Glyph.EntityID;
    Output.Position = WorldToClip(WorldPos);
    return Output;
}
