#include "Includes/SceneGlobals.slang"
#include "Includes/GlobalRHI.slang"
#include "Includes/WeatherInteraction.slang"
#include "Includes/RainCommon.slang"
#include "Includes/WaveAtomics.slang"

struct FPushConstants
{
    GPUSpan<FRainSplash> Splashes;
    GPUSpan<uint>        Visible;
    GPUSpan<uint>        Args;
    // Set for footfalls and plunges, clear for raindrops.
    uint                 bImpact;
    uint                 _Pad0;
    uint                 _Pad1;
    uint                 _Pad2;
};

FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

// Farther than any part of a splash gets from where it landed.
static const float kSplashReach = 1.0;

// One bit for each of a raindrop splash's quads that would show something now.
uint RainElements(FRainSplash Splash, float Distance)
{
    const FWeatherData W = GetWeather();
    const float Age    = W.Surface2.z - Splash.SpawnTime;
    const float Puddle = saturate(UnpackHalf(Splash.PackedLightB >> 16u));
    if (Age < 0.0 || Age > kSplashMistLifetime)
    {
        return 0u;
    }

    uint Mask = 0u;
    if (Age <= kSplashLifetime)
    {
        Mask |= 1u | (Puddle > 0.0 && Age >= kSplashLifetime * kSplashSecondRingDelay ? 2u : 0u);
        if (Distance < kSplashDropletReach)
        {
            // Water swallows most of the impact, so a puddle throws fewer droplets than stone.
            const uint Droplets = uint(lerp(float(kSplashDroplets), 3.0, Puddle) + 0.5);
            Mask |= ((1u << Droplets) - 1u) << kSplashFirstDroplet;
        }
    }
    // Thousands of splashes overlap within a few meters, so only a quarter throw the wind-drifted spray.
    const bool bThrows = (PCGHash(Splash.Seed ^ 0x68E31DA4u) & 3u) == 0u;
    if (bThrows && Distance < kSplashMistReach && W.RainOptics.w * W.RainDrops.x > 0.0)
    {
        Mask |= 4u;
    }
    return Mask;
}

// How many of an impact's quads are drawn, which run from its ring through the crown to the droplets.
uint ImpactElements(FRainSplash Splash)
{
    const float Scale = UnpackHalf(Splash.PackedLightB >> 16u);
    const float Age   = GetTime() - Splash.SpawnTime;
    return Age < 0.0 || Age > ImpactLifetime(Scale) ? 0u : kImpactFirstDroplet + ImpactDroplets(Scale);
}

// Lists the quads of every splash still in flight, so the draw never walks the slots that have run their course.
[shader("compute")]
[numthreads(64, 1, 1)]
void ComputeMain(uint3 DTid : SV_DispatchThreadID)
{
    if (DTid.x == 0u)
    {
        Pass().Args.Set(0u, 6u);
    }
    if (!Pass().Splashes.Contains(DTid.x))
    {
        return;
    }

    const FRainSplash Splash = Pass().Splashes.Get(DTid.x);
    if (Splash.Seed == 0u)
    {
        return;
    }
    const float3 Position = WorldToRender(Splash.WorldPosition);
    const float4 Clip     = WorldToClip(Position);
    const float2 Margin   = float2(abs(GetCameraProjection()[0][0]), abs(GetCameraProjection()[1][1])) * kSplashReach;
    if (Clip.w < -kSplashReach || any(abs(Clip.xy) > max(Clip.w, 0.0) + Margin))
    {
        return;
    }

    const bool bImpact = Pass().bImpact != 0u;
    uint Mask  = bImpact ? 0u : RainElements(Splash, length(Position - GetCameraPosition()));
    const uint Count = bImpact ? ImpactElements(Splash) : countbits(Mask);
    if (Count == 0u)
    {
        return;
    }

    const uint First = WaveInterlockedAdd(Pass().Args.At(1u), Count);
    for (uint i = 0u; i < Count; ++i)
    {
        const uint Element = bImpact ? i : firstbitlow(Mask);
        Mask &= Mask - 1u;
        Pass().Visible.Set(First + i, PackSplashQuad(DTid.x, Element));
    }
}
