#pragma once
#include "Includes/DebugShapes.slang"

[shader("fragment")]
float4 FragmentMain(FDebugShapeVSOutput Input) : SV_Target0
{
    float Coverage = 1.0;
    if (Input.Edge.y > 0.0)
    {
        Coverage = saturate(Input.Edge.y + 0.5 - abs(Input.Edge.x));
        if (Coverage <= 0.0)
        {
            discard;
        }
    }
    return float4(Input.Color.rgb, Input.Color.a * Coverage);
}
