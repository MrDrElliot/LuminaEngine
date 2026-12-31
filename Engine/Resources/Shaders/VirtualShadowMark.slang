#include "Includes/VirtualShadow.slang"

// Every opaque pixel asks for the pages its shadow filter will read, in the level its distance picks, and a second dispatch asks for those the fog reads.

struct FPushConstants
{
    // The camera the depth was drawn from, which for an editor view is its last frame's.
    float4x4                    ScreenToWorld;
    float4                      CameraPosition;
    GPUSpan<FVirtualShadowPage> Pages;
    FTexture2D                  Depth;
    uint                        ScreenW;
    uint                        ScreenH;
    uint                        Frame;
    // Texels past the filter's own reach a request covers, for the normal offset the lighting adds.
    float                       MarginTexels;
    // Pixels between neighboring threads, one for the surfaces and more for the fog's rays.
    uint                        Stride;
    // How far along a ray fog reads the sun's shadow, zero in the surface dispatch.
    float                       FogReach;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

void RequestPages(uint Level, float3 WorldPos)
{
    const FVirtualShadowLevel Lv = VirtualShadowLevel(Level);
    float2 Texel;
    float  ShadowDepth;
    if (!ProjectToVirtualShadow(Lv, WorldPos, Texel, ShadowDepth))
    {
        return;
    }

    const float Margin = Pass().MarginTexels;
    const int2  Lo = clamp(int2(floor(Texel - Margin)) >> int(VSM_PAGE_SHIFT), int2(0, 0), int2(VSM_LEVEL_PAGES - 1u, VSM_LEVEL_PAGES - 1u));
    const int2  Hi = clamp(int2(floor(Texel + Margin)) >> int(VSM_PAGE_SHIFT), int2(0, 0), int2(VSM_LEVEL_PAGES - 1u, VSM_LEVEL_PAGES - 1u));
    for (int y = Lo.y; y <= Hi.y; ++y)
    {
        for (int x = Lo.x; x <= Hi.x; ++x)
        {
            const uint Index = VirtualShadowPageIndex(Level, Lv.PageOrigin + int2(x, y));
            // Voted on by every lane, since a short circuit would leave the first lane's page out of what the others compare.
            const bool bWaveAgrees = WaveActiveAllEqual(Index);
            // Identical stores from every pixel of the page, so no atomic is needed, and a wave writes each page once.
            if (WaveIsFirstLane() || !bWaveAgrees)
            {
                Pass().Pages.At(Index).LastRequested = Pass().Frame;
            }
        }
    }
}

// Close enough together that the margin around each sample reaches the next.
static const uint kFogSamplesPerLevel = 3u;

// Sky has no surface to unproject, so its rays are aimed through a point this far down the depth range.
static const float kSkyRayDepth = 1.0e-4;

// Walks a view ray up to its surface, asking for the coarsest level a fog lookup falls back to, which is far fewer pages and as fine as a froxel.
void RequestFogPages(float3 RayDir, float Reach)
{
    const uint Last = LightData().SunShadow.LastLevel;
    [loop]
    for (uint Level = LightData().SunShadow.FirstLevel; Level <= Last; ++Level)
    {
        for (uint i = 1u; i <= kFogSamplesPerLevel; ++i)
        {
            const float Position = float(Level) - 1.0 + float(i) / float(kFogSamplesPerLevel);
            const float Distance = exp2(Position) / LightData().SunShadow.FootprintScale;
            RequestPages(min(Level + kVirtualShadowFallbackLevels, Last), Pass().CameraPosition.xyz + RayDir * min(Distance, Reach));
            if (Distance >= Reach)
            {
                return;
            }
        }
    }
}

[shader("compute")]
[numthreads(VSM_MARK_GROUP_SIZE, VSM_MARK_GROUP_SIZE, 1)]
void ComputeMain(uint3 DTid : SV_DispatchThreadID)
{
    const uint2 Pixel = DTid.xy * Pass().Stride + Pass().Stride / 2u;
    if (Pixel.x >= Pass().ScreenW || Pixel.y >= Pass().ScreenH)
    {
        return;
    }

    // Reverse Z, so the sky is the zero the clear left.
    const float Depth = Pass().Depth.Load(int2(Pixel)).r;
    const bool  bFog  = Pass().FogReach > 0.0;
    if (Depth <= 0.0 && !bFog)
    {
        return;
    }

    const float2 UV       = (float2(Pixel) + 0.5) / float2(Pass().ScreenW, Pass().ScreenH);
    const float4 World    = mul(Pass().ScreenToWorld, float4(UV * 2.0 - 1.0, Depth > 0.0 ? Depth : kSkyRayDepth, 1.0));
    const float3 WorldPos = World.xyz / World.w;
    const float  Distance = length(WorldPos - Pass().CameraPosition.xyz);
    if (bFog)
    {
        RequestFogPages((WorldPos - Pass().CameraPosition.xyz) / max(Distance, 1.0e-6), Depth > 0.0 ? min(Distance, Pass().FogReach) : Pass().FogReach);
        return;
    }

    const int    Wanted   = VirtualShadowLevelForDistance(Distance);
    if (Wanted > (int)LightData().SunShadow.LastLevel)
    {
        return;
    }

    const uint Level = ClampVirtualShadowLevel(Wanted);
    RequestPages(Level, WorldPos);

    // The blend band samples the next level as well, so it has to be resident there.
    if (Level == (uint)Wanted && Level < LightData().SunShadow.LastLevel && VirtualShadowLevelBlend(Distance) > 0.0)
    {
        RequestPages(Level + 1u, WorldPos);
    }
}
