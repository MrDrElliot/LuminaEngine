// No rasterizer in a compute entry point, so nothing reached from here may use ddx/ddy.
#define SHADING_COMPUTE 1

#include "Includes/SceneGlobals.slang"
#include "Includes/Fog.slang"
#include "Includes/GlobalRHI.slang"

// The scene light the fog scatters out of the view, at half resolution, which a blur chain then returns as a glow around its source.

struct FPushConstants
{
    FTexture2D   HDR;            // the lit scene before any fog was composited over it
    FTexture2D   Depth;
    FRWTexture2D Output;
    FTexture2D   GroundFog;      // invalid when no ground fog layer is in view

    uint2 OutputSize;
    uint2 ScreenSize;

    float3 Tint;                 // albedo of the medium, which scattered light takes on
    float  _Pad0;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

// A lone very bright pixel would otherwise alias into a glow that flickers as it crosses texels.
float FireflyWeight(float3 Color)
{
    return 1.0 / (1.0 + Luminance(Color) * 0.25);
}

// Share of the light knocked off its path that each unit of optical depth keeps from ever reaching the eye.
static const float kDiffusionLoss = 0.19;

// Sky is left out, since the fog's own lighting already carries the light the sky and sun scatter into it.
float3 ScatteredOut(int2 Pixel)
{
    const int2  P     = min(Pixel, int2(Pass().ScreenSize) - 1);
    const float Depth = Pass().Depth.Load(int3(P, 0)).r;
    if (Depth <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const float2 PixelPos = float2(P) + 0.5;
    const float2 UV       = PixelPos / float2(Pass().ScreenSize);
    const float3 ViewPos  = ReconstructViewPos(UV, Depth, GetInverseCameraProjection());
    const float  Length   = max(length(ViewPos), 1e-4);
    const float3 RayDir   = mul(GetInverseCameraView(), float4(ViewPos / Length, 0.0)).xyz;
    const float  ViewDist = max(ViewPos.z, Scene().FogNearPlane);

    float Kept = Fog_EvaluateAtPoint(GetCameraPosition(), RayDir, ViewDist, max(ViewDist / Length, 1e-4), UV).a;
    if (Pass().GroundFog.IsValid())
    {
        Kept *= Pass().GroundFog.SampleLevel(Samplers::LinearClamp, UV, 0.0).a;
    }
    if (Kept >= 0.999)
    {
        return float3(0.0, 0.0, 0.0);
    }

    // What still arrives after many bounces, less the part that came straight through, so deep fog returns a faint veil and thin fog a halo.
    const float Diffused = 1.0 / (1.0 - kDiffusionLoss * log(max(Kept, 1.0e-4))) - Kept;
    return SanitizeRadiance(Pass().HDR.Load(int3(P, 0)).rgb) * max(Diffused, 0.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ComputeMain(uint3 DTid : SV_DispatchThreadID)
{
    if (any(DTid.xy >= Pass().OutputSize))
    {
        return;
    }

    const int2 Base = int2(DTid.xy) * 2;

    float3 Sum       = float3(0.0, 0.0, 0.0);
    float  WeightSum = 0.0;
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        const float3 Lost   = ScatteredOut(Base + int2(i & 1, i >> 1));
        const float  Weight = FireflyWeight(Lost);
        Sum       += Lost * Weight;
        WeightSum += Weight;
    }

    Pass().Output[int2(DTid.xy)] = float4(Sum / WeightSum * Pass().Tint, 0.0);
}
