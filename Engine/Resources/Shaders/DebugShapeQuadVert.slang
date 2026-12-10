#pragma once
#include "Includes/DebugShapes.slang"

// Two triangles per segment, ordered start-left, start-right, end-left, end-left, start-right, end-right.
static const uint kSegmentCorner[6] = { 0, 1, 2, 2, 1, 3 };

[shader("vertex")]
FDebugShapeVSOutput VertexMain(uint VertexID : SV_VulkanVertexID, uint InstanceID : SV_VulkanInstanceID)
{
    const FDebugShape Shape = Pass().Shapes.Get(InstanceID);
    if (IsPadShape(Shape))
    {
        return CulledShapeVertex();
    }

    float3 A;
    float3 B;
    WireSegment(Shape, Pass().Shape, VertexID / 6u, A, B);

    float4 ClipA = RenderToClip(WorldToRender(ShapeToWorld(Shape, A)));
    float4 ClipB = RenderToClip(WorldToRender(ShapeToWorld(Shape, B)));
    if (ClipA.w < 1e-4 && ClipB.w < 1e-4)
    {
        return CulledShapeVertex();
    }
    ClipSegmentToEye(ClipA, ClipB);

    const float2 HalfViewport = Pass().ViewportSize * 0.5;
    const float2 ScreenA = ClipA.xy / ClipA.w * HalfViewport;
    const float2 ScreenB = ClipB.xy / ClipB.w * HalfViewport;
    float2 Along = ScreenB - ScreenA;
    const float LengthPx = length(Along);
    Along = LengthPx > 1e-4 ? Along / LengthPx : float2(1.0, 0.0);
    const float2 Across = float2(-Along.y, Along.x);

    const float HalfWidth = max(Shape.Thickness, 1.0) * 0.5;
    // One pixel past the edge, so the coverage ramp has room to fade.
    const float Reach = HalfWidth + 1.0;

    const uint Corner = kSegmentCorner[VertexID % 6u];
    const bool bEnd = Corner >= 2u;
    const float Side = (Corner & 1u) != 0u ? 1.0 : -1.0;

    float4 Clip = bEnd ? ClipB : ClipA;
    const float2 OffsetPx = Across * (Side * Reach) + Along * (bEnd ? HalfWidth : -HalfWidth);
    Clip.xy += OffsetPx / HalfViewport * Clip.w;

    float4 Color = UnpackColor(Shape.Color);

    FDebugShapeVSOutput Output;
    Output.Position = Clip;
    Output.Color = Color;
    Output.Edge = float2(Side * Reach, HalfWidth);
    return Output;
}
