#include "Includes/SceneGlobals.slang"
#include "Includes/GlobalRHI.slang"
#include "Includes/ShadowSampling.slang"
#include "Includes/Fog.slang"
#include "Includes/Froxel.slang"
#include "Includes/CloudCommon.slang"

struct FPushConstants
{
    uint3  GridSize;
    float  NearPlane;

    float        FogRange;
    uint         bSunVolumetric;
    float        Time;
    FRWTexture3D Scatter;

    uint       LocalLightSamples;   // 0 skips local lights, 1 is the froxel center, 4 supersamples
    FTexture3D History;        // last frame's scatter volume, read only while HistoryWeight is above zero
    FTexture2D CloudShadow;    // invalid when no cloud shadow was built
    float      CloudShadowExtent;

    float2 CloudShadowCenter;
    GPUSpan<FFogVolume> FogVolumes;

    float3 Jitter;             // where inside each froxel this frame samples, the center when nothing accumulates
    float  HistoryWeight;      // share of the reprojected history kept, zero without one
    uint   SunShadowTaps;
    uint   _Pad0;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

static const float kUnbounded = 1.0e30;

// Share of a surface's distance a sample held in front of it keeps, enough to clear the surface's own shadow bias.
static const float kSurfaceStandoff = 0.98;

// View space is +Z forward, so visible rays have ViewRay.z > 0; slices match the clustered light grid.
float3 FroxelToWorld(uint3 Coord, float3 Jitter, float Reach = kUnbounded)
{
    float2 UV      = (float2(Coord.xy) + Jitter.xy) / float2(Pass().GridSize.xy);
    float3 ViewRay = GetCameraViewRay(UV);
    float  Dist    = min(Froxel_SliceDistance(float(Coord.z) + Jitter.z, float(Pass().GridSize.z), Pass().NearPlane, Pass().FogRange), Reach);
    float3 ViewPos = ViewRay * (Dist / max(ViewRay.z, 1e-4));
    return GetCameraRayOrigin(UV) + mul((float3x3)GetInverseCameraView(), ViewPos);
}

// Farthest this frame's samples may sit, which keeps a froxel a surface cuts lit from the camera's side so a wall's dark face takes no light from behind it.
float VisibleReach(uint3 Coord, float MaxTileDist)
{
    const float2 UV    = (float2(Coord.xy) + Pass().Jitter.xy) / float2(Pass().GridSize.xy);
    if (!Scene().CullData.DepthPyramid.IsValid())
    {
        return kUnbounded;
    }
    const float  Depth = Scene().CullData.DepthPyramid.SampleLevel(Samplers::MinReduction, UV, 0.0).x;
    if (Depth <= 0.0)
    {
        return kUnbounded;
    }

    const float Surface = ReconstructViewPos(UV, Depth, GetInverseCameraProjection()).z;
    const float Near    = Froxel_SliceDistance(float(Coord.z), float(Pass().GridSize.z), Pass().NearPlane, Pass().FogRange);
    // A froxel wholly behind this pixel's surface still shows beside it, unless the whole tile hides it.
    return (Near < Surface || Near > MaxTileDist) ? Surface * kSurfaceStandoff : kUnbounded;
}

// Shadow is the only high-frequency term across a froxel, so only it is supersampled.
float SampleCloudShadow(float3 WorldPos)
{
    return CloudShadow_Sample(Pass().CloudShadow, WorldPos, Pass().CloudShadowCenter, Pass().CloudShadowExtent);
}

static const uint kMaxSunShadowTaps = 4;

// Taps stratified across the slab's depth too, which smooths exponential-Z stepping in shafts without grain.
static const float3 kSunShadowOffsets[kMaxSunShadowTaps] = { float3(0.25, 0.25, 0.2), float3(0.75, 0.75, 0.8),
                                                             float3(0.75, 0.25, 0.4), float3(0.25, 0.75, 0.6) };

// The frame's jitter moves every tap, so an accumulating volume sees many more than it pays for each frame.
float SampleSunShadow(FLight Sun, uint3 Coord, float Reach)
{
    const float Rotation = FixedInterleavedGradientNoise(float2(Coord.xy) + float2(Coord.z * 7.0, Coord.z * 3.0));
    const uint  Taps     = clamp(Pass().SunShadowTaps, 1u, kMaxSunShadowTaps);

    float S = 0.0;
    // Each copy holds a whole virtual shadow lookup plus a cloud shadow tap live.
    [loop]
    for (uint i = 0; i < Taps; ++i)
    {
        float3 P = FroxelToWorld(Coord, frac(kSunShadowOffsets[i] + Rotation + Pass().Jitter), Reach);
        S += SampleSunShadowPoint(Sun, P) * SampleCloudShadow(P);
    }
    return S / float(Taps);
}

// How far last frame's value at a froxel can be trusted, zero where it was off screen, out of range or hidden.
float4 BlendHistory(uint3 Coord, float4 Current)
{
    if (Pass().HistoryWeight <= 0.0)
    {
        return Current;
    }

    // The froxel's center rather than its jittered sample, or the reprojection would wander with the jitter.
    const float3 Center   = FroxelToWorld(Coord, float3(0.5, 0.5, 0.5));
    const float4 PrevClip  = mul(GetPrevViewProjection(), float4(Center, 1.0));
    const float  PrevDepth = ClipToViewDepth(PrevClip);
    if (PrevDepth <= Pass().NearPlane || PrevDepth >= Pass().FogRange)
    {
        return Current;
    }

    const float2 PrevUV = PrevClip.xy / PrevClip.w * 0.5 + 0.5;
    if (any(PrevUV <= 0.0) || any(PrevUV >= 1.0))
    {
        return Current;
    }

    const float  PrevW = Froxel_DistanceToW(PrevDepth, Pass().NearPlane, Pass().FogRange);
    const float4 Past  = Pass().History.SampleLevel(Samplers::LinearClamp, float3(PrevUV, PrevW), 0.0);

    // A froxel that was behind geometry last frame was written empty, which reads as far less medium than is here now.
    const float Agreement = Current.a > 1.0e-7 ? smoothstep(0.1, 0.4, Past.a / Current.a) : 1.0;
    return lerp(Current, Past, Pass().HistoryWeight * Agreement);
}

static const uint kMaxLocalSamples = 4;

// Share of the fog between a lamp and a froxel that dims the lamp there, the rest being light other bounces carry on.
static const float kLocalPathScale = 0.5;

static const float2 kLocalSampleOffsets[kMaxLocalSamples] = { float2(-0.25, -0.25), float2(0.25, -0.25),
                                                               float2(-0.25,  0.25), float2(0.25,  0.25) };

// Every sample shares one walk of the cluster list, so a supersampled froxel fetches each light once.
float3 LocalLightsInScatter(FExponentialHeightFogParams Fog, FLightCell Cell, float3 Center, float3 AxisX, float3 AxisY, uint NumSamples)
{
    float  G         = Fog.VolumetricParams.y;
    float3 InScatter = float3(0.0);

    const uint2 Words     = GetLightCellWords(Cell);
    uint NumLights  = GetNumLights();
    for (uint Word = Words.x; Word < Words.y; ++Word)
    {
        uint Pending = GetLightCellMaskWord(Cell, Word);
        while (Pending != 0u)
        {
            uint LightIndex = Word * 32u + firstbitlow(Pending);
            Pending &= Pending - 1u;
            // Cluster contents go stale across a scene switch and the array holds exactly NumLights entries.
            if (LightIndex >= NumLights)
            {
                continue;
            }

            FLight L = GetLightAt(LightIndex);
            if (!HasFlag(L.Flags, ELightFlags::Volumetric))
            {
                continue;
            }

            // The soft core spreads near-light glow over several froxels, and an area light uses its rectangle's own half size.
            const bool   bArea = HasFlag(L.Flags, ELightFlags::Area);
            const float  R0    = bArea ? max(L.Angles.x, L.Angles.y) : L.Radius * L.VolumetricScatteringRadius;
            const float3 LC    = UnpackColor(L.Color).rgb * (L.Intensity * L.VolumetricIntensity);
            const bool   bSpot = HasFlag(L.Flags, ELightFlags::Spot);
            const float3 SF    = (bSpot || bArea) ? normalize(L.Direction) : float3(0.0);

            for (uint s = 0; s < NumSamples; ++s)
            {
                const float2 O        = NumSamples == 1 ? float2(0.0, 0.0) : kLocalSampleOffsets[s];
                const float3 WorldPos = Center + AxisX * O.x + AxisY * O.y;
                float3 ToL  = L.Position - WorldPos;
                float  Dist = length(ToL);
                if (Dist > L.Radius)
                {
                    continue;
                }
                float3 Ldir  = ToL / max(Dist, 1e-4);
                float  Atten = 1.0 / max(Dist * Dist + R0 * R0, 1e-6);
                float  DistR = Dist / L.Radius;
                Atten *= 1.0 - smoothstep(clamp(L.Falloff, 0.0, 1.0), 1.0, DistR);
                // Dense fog scatters a lamp's light out before it gets far, which is what holds the glow close around the lamp.
                Atten *= exp(-Fog_OpticalDepth(Fog, WorldPos, Ldir, Dist) * kLocalPathScale);

                float Cone = 1.0;
                if (bArea)
                {
                    Cone = saturate(dot(SF, Ldir));
                    if (Cone <= 0.0)
                    {
                        continue;
                    }
                }
                else if (bSpot)
                {
                    float CosAt = dot(SF, Ldir);
                    Cone = saturate((CosAt - L.Angles.y) / max(L.Angles.x - L.Angles.y, 1e-3));
                    if (Cone <= 0.0)
                    {
                        continue;
                    }
                }

                float Shadow = SampleLocalShadowPoint(L, WorldPos);

                // Negated because Ldir points at the light while the photon travels away from it, as the sun's phase expects.
                float PhaseShadow = Fog_MultiScatterPhaseShadow(Fog, dot(-Ldir, GetDirectionToCamera(WorldPos)), G, Shadow);
                InScatter += LC * Atten * Cone * PhaseShadow * LightFunctionMask(L, Ldir, WorldPos);
            }
        }
    }
    return InScatter / float(max(NumSamples, 1u));
}

// The light grid's depth bins are log-spaced over the camera's whole range, which a froxel's slice depth lands in directly.
FLightCell FroxelLightCell(uint3 Coord)
{
    float2 UV        = (float2(Coord.xy) + 0.5) / float2(Pass().GridSize.xy);
    float2 ScreenPos = UV * float2(Scene().ScreenSize.xy);
    float  ViewZ     = Froxel_SliceDistance(float(Coord.z) + 0.5, float(Pass().GridSize.z), Pass().NearPlane, Pass().FogRange);
    return GetLightCell(ViewZ, ScreenPos);
}

[shader("compute")]
[numthreads(4, 4, 4)]
void ComputeMain(uint3 DispatchID : SV_DispatchThreadID)
{
    if (any(DispatchID >= Pass().GridSize))
    {
        return;
    }

    // Froxels behind opaque geometry (with a 2-slice margin for the apply pass's filter) are never sampled.
    float MaxTileDist = kUnbounded;
    if (Scene().CullData.DepthPyramid.IsValid())
    {
        float2 TileUV  = (float2(DispatchID.xy) + 0.5) / float2(Pass().GridSize.xy);
        float  TexelsX = Scene().CullData.PyramidWidth / float(Pass().GridSize.x);
        float  TexelsY = Scene().CullData.PyramidHeight / float(Pass().GridSize.y);
        float  Level   = max(ceil(log2(max(TexelsX, TexelsY))), 0.0);
        float  TileDepth = Scene().CullData.DepthPyramid.SampleLevel(Samplers::MinReduction, TileUV, Level).x;
        if (TileDepth > 0.0)   // 0 means sky somewhere in the tile, so nothing to skip
        {
            MaxTileDist = ReconstructViewPos(TileUV, TileDepth, GetInverseCameraProjection()).z;
            if (Froxel_SliceDistance(float(DispatchID.z) - 2.0, float(Pass().GridSize.z), Pass().NearPlane, Pass().FogRange) > MaxTileDist)
            {
                Pass().Scatter[DispatchID] = float4(0.0);
                return;
            }
        }
    }

    FExponentialHeightFogParams uFog = Scene().FogParams;

    const float Reach = VisibleReach(DispatchID, MaxTileDist);
    float3 WorldPos = FroxelToWorld(DispatchID, Pass().Jitter, Reach);
    float3 ToCam    = GetDirectionToCamera(WorldPos);
    float  CamDist  = dot(GetCameraPosition() - WorldPos, ToCam);

    // The tint applies whenever a directional light exists, matching the analytic far fog's albedo.
    bool bHasSun = HasSunLight();
    // Negated so CosSun is +1 when looking straight at the sun.
    float CosSun = bHasSun ? dot(-normalize(GetLightAt(0).Direction), ToCam) : -1.0;

    // Global height profile times its noise, plus any local volumes, ramped past FogStartDistance.
    FFogMedium Medium = Fog_BeginMedium(uFog, WorldPos, Pass().Time, CamDist);
    const float HeightExtinction = Medium.Extinction;

    // Volume noise rides the height fog's wind, so the banks and the fog around them drift together.
    const float3 Drift = uFog.NoiseWind.xyz * Pass().Time;
    uint NumVolumes = min(Pass().FogVolumes.Count, (uint)FOG_MAX_VOLUMES);
    for (uint vi = 0; vi < NumVolumes; ++vi)
    {
        Fog_AddVolume(Medium, Pass().FogVolumes.Get(vi), WorldPos, Drift);
    }
    Fog_FinalizeMedium(Medium);

    float  Ramp      = Fog_StartRamp(uFog, CamDist);
    float  SigmaT    = Medium.Extinction * Ramp;
    float  G         = uFog.VolumetricParams.y;
    float  Intensity = uFog.VolumetricParams.x * Medium.ScatterIntensity;

    // Volume albedo replaces the fog's own base albedo, then the sun-facing tint rides on top of both.
    float3 SigmaS = Fog_AlbedoFrom(uFog, Medium.ScatterAlbedo, CosSun, CamDist) * SigmaT;

    // The skylight's own first bounce, kept out of the octave loop since the octaves model the directional light and would double-count it.
    float3 InScatter = GetVolumetricAmbientRadiance();

    if (Pass().bSunVolumetric != 0)
    {
        FLight Sun      = GetLightAt(0);
        float  Shadow   = SampleSunShadow(Sun, DispatchID, Reach);
        float3 SunColor = UnpackColor(Sun.Color).rgb;
        InScatter += SunColor * Sun.Intensity * Fog_MultiScatterPhaseShadow(uFog, CosSun, G, Shadow) * Sun.VolumetricIntensity
                   * LightFunctionMask(Sun, Sun.Direction, WorldPos);
    }

    // Supersampled because one center sample aliases the near-light core and cone edge into froxel-sized blocks.
    const uint NumSamples = min(Pass().LocalLightSamples, kMaxLocalSamples);
    float3 Lamps = float3(0.0);
    if (NumSamples > 0)
    {
        const float3 AxisX = FroxelToWorld(DispatchID, float3(1.0, 0.5, 0.5)) - FroxelToWorld(DispatchID, float3(0.0, 0.5, 0.5));
        const float3 AxisY = FroxelToWorld(DispatchID, float3(0.5, 1.0, 0.5)) - FroxelToWorld(DispatchID, float3(0.5, 0.0, 0.5));
        Lamps = LocalLightsInScatter(uFog, FroxelLightCell(DispatchID), WorldPos, AxisX, AxisY, NumSamples);
    }

    // Emissive volumes glow on their own, so it rides outside the extinction-weighted scattering term.
    const float3 LampSigmaS = Fog_LampAlbedo(uFog, Medium, HeightExtinction) * SigmaT;
    float3 Scatter = (SigmaS * InScatter + LampSigmaS * Lamps) * Intensity + Medium.Emissive * Ramp;
    Pass().Scatter[DispatchID] = BlendHistory(DispatchID, float4(Scatter, SigmaT));
}
