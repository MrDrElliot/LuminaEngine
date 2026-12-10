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

    float3 LocalPosition;
    float3 LocalNormal;
    SolidVertex(Shape, Pass().Shape, VertexID, LocalPosition, LocalNormal);

    const float3 RenderPosition = WorldToRender(ShapeToWorld(Shape, LocalPosition));

    float4 Color = UnpackColor(Shape.Color);
    Color.rgb = HeadlightShade(Color.rgb, ShapeNormalToWorld(Shape, LocalNormal), RenderPosition);

    FDebugShapeVSOutput Output;
    Output.Position = RenderToClip(RenderPosition);
    Output.Color = Color;
    Output.Edge = float2(0.0, 0.0);
    return Output;
}
