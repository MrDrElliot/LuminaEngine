#pragma once
#include "Includes/SceneGlobals.slang"
#include "Includes/GlobalRHI.slang"
#include "Includes/WorldDistanceField.slang"
#include "Includes/TerrainHeightfield.slang"

// Sun occlusion the virtual shadow levels cannot hold, marched per pixel from the depth buffer and read back by the lighting.

// Mirror of Lumina::FSunFarShadowArgs.
struct FPushConstants
{
    uint2                ScreenSize;
    FTexture2D           Depth;
    FRWTexture2D         Output;
    float3               ToSun;
    float                TanHalfAngle;
    float                TerrainMaxDistance;
    uint                 TerrainSteps;
    uint2                _Pad;
    FWorldDistanceField  Field;
    float                DFNear;
    float                DFFar;
    float                DFMaxTrace;
    uint                 bDistanceField;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

// Steps toward the sun through the world field, at least half a voxel at a time so a grazing ray still leaves.
static const uint kSunFieldSteps = 64u;

// Starts a voxel and a half toward the sun, past the receiver's own surface in the field, since a depth normal on distant foliage is only noise.
float TraceSunField(FWorldDistanceField* Field, float3 P, float3 ToSun, float TanHalfAngle, float MaxTrace)
{
    const uint ReceiverLevel = WorldDFLevelAt(Field, P);
    if (ReceiverLevel >= kWorldDFLevels)
    {
        return 1.0;
    }

    float Visibility = 1.0;
    float t = 1.5 * WorldDFVoxelSize(Field, ReceiverLevel);
    uint  Level = ReceiverLevel;
    [loop]
    for (uint Step = 0u; Step < kSunFieldSteps && t < MaxTrace; ++Step)
    {
        const float Distance = WorldDFSample(Field, P + ToSun * t, Level);
        if (Level >= kWorldDFLevels)
        {
            break;
        }
        const float Voxel = WorldDFVoxelSize(Field, Level);
        Visibility = min(Visibility, saturate(Distance / max(t * TanHalfAngle, 0.5 * Voxel)));
        if (Visibility <= 0.0)
        {
            break;
        }
        t += max(Distance, 0.5 * Voxel);
    }
    return Visibility;
}

// Entry and exit distances of a ray through the terrain's square footprint, empty when it misses.
float2 TerrainFootprintRange(FTerrainRecord* T, float3 Origin, float3 Dir)
{
    const float  Extent = T.Params.TileWorldSize;
    const float2 D  = float2(abs(Dir.x) < 1e-6 ? 1e-6 : Dir.x, abs(Dir.z) < 1e-6 ? 1e-6 : Dir.z);
    const float2 T0 = (T.Params.OriginXZ - Origin.xz) / D;
    const float2 T1 = (T.Params.OriginXZ + Extent - Origin.xz) / D;
    const float2 Near = min(T0, T1);
    const float2 Far  = max(T0, T1);
    return float2(max(Near.x, Near.y), min(Far.x, Far.y));
}

// Unreal's distance-field penumbra applied to a height field, the closest the ray passes over the ground relative to its cone.
float TraceTerrainShadow(FTerrainRecord* T, float3 P, float ViewDistance)
{
    const float3 Dir    = Pass().ToSun;
    const float  Stride = T.Params.SampleSpacing;
    const float  TopY   = T.Params.WorldOriginY.x + max(T.Params.MaxHeight, 0.0);
    if (P.y >= TopY)
    {
        return 1.0;
    }

    const float2 Footprint = TerrainFootprintRange(T, P, Dir);
    const float  TopExit   = (TopY - P.y) / max(Dir.y, 1e-4);

    // Bilinear heights sit a little off the triangulated surface, so the march starts past a texel and a hair above it.
    const float StartBias = max(Stride, ViewDistance * 0.002);
    const float TStart    = max(Footprint.x, StartBias);
    const float TEnd      = min(min(Footprint.y, TopExit), Pass().TerrainMaxDistance);
    if (TStart >= TEnd)
    {
        return 1.0;
    }

    const float HeightBias = Stride * 0.25;
    const uint  Steps      = Pass().TerrainSteps;
    const float BaseY      = T.Params.WorldOriginY.x;

    // Everything a step needs that is linear or logarithmic in t is set up once, so a step costs one exp2 and one log2.
    const float  LogRatio   = log2(TEnd / TStart);
    const float  InvSteps   = 1.0 / float(Steps);
    const float  InvStride  = 1.0 / Stride;
    const float2 SampleBase = TerrainSamplePos(T, P.xz);
    const float2 SampleStep = Dir.xz * InvStride;
    const float3 FromCamera = P - GetCameraPosition();
    // TerrainFootprintMip of the view footprint, as half the log of the squared distance plus the log of the texels per meter.
    const float  LogTexelsPerMeter = log2(TerrainViewFootprint(1.0) * InvStride);

    FTerrainPage Cache = (FTerrainPage)0;
    float Visibility = 1.0;
    [loop]
    for (uint i = 0; i < Steps; ++i)
    {
        const float  t      = TStart * exp2(LogRatio * ((float(i) + 0.5) * InvSteps));
        const float3 Q      = P + Dir * t;
        const float3 Seen   = FromCamera + Dir * t;
        const uint   Mip    = (uint)max(0.5 * log2(dot(Seen, Seen)) + LogTexelsPerMeter, 0.0);
        const float2 Sample = SampleBase + SampleStep * t;
        const float  Cone   = t * Pass().TanHalfAngle + HeightBias;
        // Most steps pass well above their node's highest ground, which already rules out a darker step without reading the page.
        if (Q.y + HeightBias - TerrainMaxHeightAt(T, Sample, Mip) >= Visibility * Cone)
        {
            continue;
        }
        const float  Ground = BaseY + TerrainHeightAt(T, Sample, Mip, Cache);
        const float  Clearance = Q.y + HeightBias - Ground;
        Visibility = min(Visibility, saturate(Clearance / Cone));
        if (Visibility <= 0.0)
        {
            break;
        }
    }
    return Visibility;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ComputeMain(uint3 DTid : SV_DispatchThreadID)
{
    const uint2 Pixel = DTid.xy;
    if (any(Pixel >= Pass().ScreenSize))
    {
        return;
    }

    // Reversed Z clears to zero, so the sky stays lit.
    const float Raw = Pass().Depth.Load(int3(Pixel, 0)).r;
    float Visibility = 1.0;
    if (Raw > 0.0 && Pass().ToSun.y > 0.0)
    {
        const float2 UV = (float2(Pixel) + 0.5) / float2(Pass().ScreenSize);
        const float3 P  = LiftOntoTerrains(ReconstructWorldPos(UV, Raw));
        const float  ViewDistance = length(P - GetCameraPosition());

        const GPUSpan<FTerrainRecord> Terrains = GetSceneRoot().Terrains;
        [loop]
        for (uint i = 0; i < Terrains.Count && Pass().TerrainSteps > 0u && Visibility > 0.0; ++i)
        {
            FTerrainRecord* Terrain = Terrains.At(i);
            if (TerrainIsHeightfield(Terrain))
            {
                Visibility = min(Visibility, TraceTerrainShadow(Terrain, P, ViewDistance));
            }
        }

        // Meshes take over from the virtual shadow levels here and dissolve over the last tenth of their range.
        if (Pass().bDistanceField != 0u && Visibility > 0.0 && ViewDistance >= Pass().DFNear && ViewDistance <= Pass().DFFar)
        {
            const float  Traced  = TraceSunField(&Pass().Field, P, Pass().ToSun, Pass().TanHalfAngle, Pass().DFMaxTrace);
            const float Fade   = saturate((ViewDistance - Pass().DFFar * 0.9) / (Pass().DFFar * 0.1));
            Visibility = min(Visibility, lerp(Traced, 1.0, Fade));
        }
    }

    Pass().Output[Pixel] = float4(Visibility, 0.0, 0.0, 0.0);
}
