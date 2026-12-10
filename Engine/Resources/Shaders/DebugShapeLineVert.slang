#pragma once
#include "Includes/DebugShapes.slang"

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
    WireSegment(Shape, Pass().Shape, VertexID >> 1u, A, B);

    float4 Color = UnpackColor(Shape.Color);

    FDebugShapeVSOutput Output;
    Output.Position = RenderToClip(WorldToRender(ShapeToWorld(Shape, (VertexID & 1u) != 0u ? B : A)));
    Output.Color = Color;
    Output.Edge = float2(0.0, 0.0);
    return Output;
}
