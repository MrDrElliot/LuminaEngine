#pragma once
#include "Includes/SpriteCommon.slang"

struct VertexOutput
{
    float2 UV                            : TEXCOORD0;
    nointerpolation float4 Color         : COLOR0;
    nointerpolation uint EntityID        : ENTITY_ID;
    nointerpolation uint Flags           : SPRITE_FLAGS;
    nointerpolation float AlphaCut       : ALPHA_CUT;
    float4 Position                      : SV_Position;
};

[shader("vertex")]
VertexOutput VertexMain(uint VertexIndex : SV_VulkanVertexID, uint InstanceIndex : SV_VulkanInstanceID)
{
    FGPUSprite Sprite = Pass().Instances.Get(Pass().Order.Get(InstanceIndex));

    float3 Right = Sprite.Right;
    float3 Up    = Sprite.Up;
    if ((Sprite.Flags & SPRITE_FLAG_BILLBOARD) != 0u)
    {
        Right = GetCameraRight();
        Up    = GetCameraUp();
    }
    else if ((Sprite.Flags & SPRITE_FLAG_Y_BILLBOARD) != 0u)
    {
        Up = float3(0.0, 1.0, 0.0);
        float3 ToCamera = GetCameraPosition() - Sprite.Origin;
        ToCamera.y = 0.0;
        // Directly overhead leaves no yaw to resolve, so any stable axis will do.
        Right = dot(ToCamera, ToCamera) > 1e-8 ? normalize(cross(Up, ToCamera)) : GetCameraRight();
    }

    const float2 Corner = kSpriteQuadCorners[VertexIndex];

    const float2 Plane    = lerp(Sprite.PlaneMin, Sprite.PlaneMax, Corner);
    const float3 WorldPos = Sprite.Origin + Right * Plane.x + Up * Plane.y;

    // Texture row 0 is the top, so the plane-top corner maps to UVRect.y.
    const float U = lerp(Sprite.UVRect.x, Sprite.UVRect.z, Corner.x);
    const float V = lerp(Sprite.UVRect.w, Sprite.UVRect.y, Corner.y);

    VertexOutput Output;
    Output.UV       = float2(U, V);
    Output.Color    = UnpackColor(Sprite.Color);
    Output.EntityID = Sprite.EntityID;
    Output.Flags    = Sprite.Flags;
    Output.AlphaCut = Sprite.AlphaCutThreshold;
    Output.Position = WorldToClip(WorldPos);
    return Output;
}
