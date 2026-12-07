#pragma once
#include "SceneGlobals.slang"
#include "TerrainHeightfield.slang"

// Must stay byte-identical to FGPUWater in SceneRenderTypes.h.
struct FGPUWater
{
    float4x4   WaterToWorld;     // local [-0.5,0.5] XZ plane to world, extent baked into the XZ scale
    float4x4   WorldToWater;
    float4     ShallowColor;
    float4     DeepColor;
    float4     FoamColor;
    float4     WindAndWave;      // xy = wind dir, z = wind speed, w = wave amplitude
    float4     WaveParams;       // x = choppiness, y = wave scale, z = wave count, w = detail strength
    float4     RefractReflect;   // x = refraction, y = reflection, z = roughness, w = fresnel power
    float4     FoamAbsorb;       // x = shoreline foam width, y = crest foam amount, z = depth fade, w = absorption
    float4     SSRSpecOpacity;   // x = ssr max dist, y = ssr step count, z = specular intensity, w = opacity
    float4     DetailParams;     // x = detail tile size in meters, y = detail scroll speed, z = foam tiling, w = foam intensity
    float4     InteractionParams; // x = interaction ripple scale, y = interaction foam scale, z = rain ripple scale, w = caustic strength
    float4     ShoreParams;      // x = shoal depth, y = breaker height, z = breaker wavenumber per meter of depth, w = breaker angular frequency
    FTexture2D DetailNormal;
    FTexture2D FoamTexture;
    uint       GridResolution;
    float      HorizonScale;     // outer ring's distance as a multiple of the body's, 1 when it has no horizon skirt
};

// One wave of a body's series, built by BuildWaterWaves in WaterComponent.cpp, which floating bodies read too.
struct FWaterWave
{
    float2 Direction;
    float  K;            // wavenumber
    float  Amplitude;
    float  Omega;        // angular frequency, deep-water dispersion
    float  Phase;
    float  Chop;         // Gerstner Q, zero for the detail waves that only shade
    float  TailVariance; // slope variance of every shorter wave in the series
};

// Must stay byte-identical to FWaterBodyGPU in SceneRecordSources.h.
struct FGPUWaterBody
{
    FGPUWater  Surface;
    FWaterWave Waves[40];        // WATER_MAX_WAVES, longest first
};

// Shared by VS and PS, and the water-body index comes from SV_VulkanInstanceID (FirstInstance) rather than this.
struct FWaterPushConstants
{
    GPUSpan<FGPUWaterBody> Waters;
    FTexture2D          SceneColor;   // HDR scene copy (refraction + SSR color)
    FTexture2D          SceneDepth;   // raw reverse-Z

    // The in-scatter volume is invalid when the view has no aerial perspective.
    FTexture3D AerialInScatter;
    FTexture3D AerialTransmittance;
    float      AerialRange;
    float      AerialIntensity;
};
FWaterPushConstants* Pass() { return GetPassArgs<FWaterPushConstants>(); }

static const uint  WATER_INVALID_TEX = 0xFFFFFFFFu;

// Matches kWaterMaxWaves in WaterComponent.h.
static const uint  WATER_MAX_WAVES = 40u;

// The waves the mesh carries; the ones after these only add ripples to the shading normal.
uint WaterGeometryWaveCount(FGPUWater W)
{
    return uint(clamp(W.WaveParams.z, 1.0, 8.0)) * 3u;
}

// Read through the pointer, so only the surface is loaded and the waves stay where they are.
FGPUWater GetWater(uint WaterIndex)
{
    return Pass().Waters.At(min(WaterIndex, Pass().Waters.Count - 1u)).Surface;
}

FWaterWave GetWaterWave(uint WaterIndex, uint Index)
{
    return Pass().Waters.At(min(WaterIndex, Pass().Waters.Count - 1u)).Waves[min(Index, WATER_MAX_WAVES - 1u)];
}

float WaterWavePhase(FWaterWave Wave, float2 WorldXZ, float Time)
{
    return Wave.K * dot(Wave.Direction, WorldXZ) - Wave.Omega * Time + Wave.Phase;
}

// Water column over the terrain bed under a point of the plane, capped at twice the shoal depth, which is also what open water reads.
float WaterBedDepth(FGPUWater W, float3 PlanePos, float Footprint)
{
    const float Open = W.ShoreParams.x * 2.0;
    float Depth = Open;
    const GPUSpan<FTerrainRecord> Terrains = GetSceneRoot().Terrains;
    for (uint i = 0u; i < Terrains.Count && W.ShoreParams.x > 0.0; ++i)
    {
        FTerrainRecord* Terrain = Terrains.At(i);
        if (!Terrain.PageTable.IsEmpty() && TerrainCovers(Terrain, PlanePos.xz))
        {
            Depth = min(Depth, PlanePos.y - TerrainWorldHeight(Terrain, PlanePos.xz, Footprint));
        }
    }
    return Depth;
}

// Share of the open-water swell left over a bed this deep, since a wave taller than its water column has broken.
float ShoreSwell(FGPUWater W, float BedDepth)
{
    return W.ShoreParams.x > 0.0 ? smoothstep(0.0, W.ShoreParams.x, BedDepth) : 1.0;
}

struct FWaterBreaker
{
    float Height;
    float Slope;   // height change per meter of bed depth
    float Crest;   // 1 on the crest line, 0 in the trough
};

// A wave whose phase is the bed depth, so its crests lie along the depth contours and travel up the beach whatever way it faces.
FWaterBreaker EvaluateWaterBreaker(FGPUWater W, float2 WorldXZ, float BedDepth, float Time)
{
    FWaterBreaker Breaker = (FWaterBreaker)0;
    const float Shoal = W.ShoreParams.x;
    if (Shoal <= 0.0 || W.ShoreParams.y <= 0.0 || BedDepth <= 0.0 || BedDepth >= Shoal)
    {
        return Breaker;
    }

    // Slow drift along the shore, so the crest line arrives ragged instead of as one ruled front.
    const float2 Absolute = WorldXZ + GetRenderOrigin().xz;
    const float Drift    = sin(Absolute.x * 0.071 + Absolute.y * 0.043) + sin(Absolute.x * -0.037 + Absolute.y * 0.089 + 1.7);
    const float Depth01  = BedDepth / Shoal;
    const float Envelope = smoothstep(0.0, 0.2, Depth01) * (1.0 - smoothstep(0.45, 1.0, Depth01));
    const float Height   = min(W.ShoreParams.y, BedDepth * 0.5) * Envelope;

    float S, C;
    sincos(BedDepth * W.ShoreParams.z + Time * W.ShoreParams.w + Drift, S, C);
    const float Lift = 0.5 + 0.5 * S;

    Breaker.Height = Height * Lift * Lift;
    Breaker.Slope  = Height * Lift * C * W.ShoreParams.z;
    Breaker.Crest  = Envelope * Lift * Lift;
    return Breaker;
}

// Waves shorter than a few grid cells are left to the pixel shader, since a grid that cannot hold one aliases it into false swells.
float3 WaterDisplacement(float2 WorldXZ, FGPUWater W, uint WaterIndex, float Time, float CellSize)
{
    const uint Count = WaterGeometryWaveCount(W);
    float3 Disp  = float3(0.0, 0.0, 0.0);

    [loop]
    for (uint i = 0u; i < Count; ++i)
    {
        FWaterWave Wave = GetWaterWave(WaterIndex, i);
        float Fade = smoothstep(2.0, 4.0, (2.0 * PI / Wave.K) / max(CellSize, 1e-3));
        if (Fade <= 0.0)
        {
            break;
        }

        float S, C;
        sincos(WaterWavePhase(Wave, WorldXZ, Time), S, C);
        Disp += Fade * Wave.Amplitude * float3(Wave.Chop * Wave.Direction.x * C, S, Wave.Chop * Wave.Direction.y * C);
    }
    return Disp;
}

struct FWaterSurface
{
    float3 Normal;
    float  Jacobian;         // horizontal displacement determinant; < 1 compressing, < 0 folded over
    float  FilteredVariance; // slope variance of the waves too fine for this pixel, which widens the specular lobe
};

// Filtered to the pixel footprint, so a wave smaller than a pixel becomes roughness rather than noise.
FWaterSurface EvaluateWaterSurface(float2 WorldXZ, uint WaterIndex, float Time, float Footprint, float Swell)
{
    float3 Slope    = float3(0.0, 0.0, 0.0);
    float3 J        = float3(0.0, 0.0, 0.0);
    float  Variance = 0.0;

    [loop]
    for (uint i = 0u; i < WATER_MAX_WAVES; ++i)
    {
        FWaterWave Wave = GetWaterWave(WaterIndex, i);
        float      KA   = Wave.K * Wave.Amplitude;
        float      Fade = smoothstep(1.5, 3.0, (2.0 * PI / Wave.K) / max(Footprint, 1e-4));
        Variance += 0.5 * KA * KA * (1.0 - Fade);

        // The series runs longest first, so every wave after the first one this pixel cannot hold is variance alone.
        if (Fade <= 0.0)
        {
            Variance += Wave.TailVariance;
            break;
        }

        float S, C;
        sincos(WaterWavePhase(Wave, WorldXZ, Time), S, C);
        float WA  = KA * Fade;
        float QAk = Wave.Chop * WA * S;
        Slope += float3(Wave.Direction.x * WA * C, QAk, Wave.Direction.y * WA * C);
        J     += QAk * float3(Wave.Direction.x * Wave.Direction.x, Wave.Direction.y * Wave.Direction.y, Wave.Direction.x * Wave.Direction.y);
    }

    // Ripples outlive the swell in the shallows, so the surface there calms without going glassy.
    Slope *= Swell;
    J     *= Swell;

    FWaterSurface Surface;
    Surface.Normal = normalize(float3(-Slope.x, 1.0 - Slope.y, -Slope.z));
    Surface.Jacobian = (1.0 - J.x) * (1.0 - J.y) - J.z * J.z;
    Surface.FilteredVariance = Variance;
    return Surface;
}
