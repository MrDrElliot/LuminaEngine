#pragma once
#include "Includes/SceneGlobals.slang"
#include "Includes/GlobalRHI.slang"
#include "Includes/Sky.slang"

// The sky's own atmosphere integrated outward from the camera per slice, so distance is tinted the way the horizon is.

// Matches FAerialLUTPushConstants in SceneRenderer_Atmosphere.cpp.
struct FPushConstants
{
    Ptr<FEnvironmentParams> Env;
    FRWTexture3D InScatter;       // rgb = in-scattered radiance
    FRWTexture3D Transmittance;   // rgb = per-channel transmittance

    float3       SunDirection;    // surface -> sun
    float        Range;           // world distance the LUT's W axis spans

    FTexture2D   TransmittanceLut;
    FTexture2D   MultiScatterLut;
    uint         _Pad0;
    uint         _Pad1;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

// One thread per slice and two LUT columns a group, so the march runs as a scan instead of 32 serial steps on 1024 threads.
#define AP_SLICES  32
#define AP_COLUMNS 2

groupshared float3 GLuminance[AP_SLICES * AP_COLUMNS];
groupshared float3 GThroughput[AP_SLICES * AP_COLUMNS];

[shader("compute")]
[numthreads(AP_SLICES, AP_COLUMNS, 1)]
void ComputeMain(uint3 GTid : SV_GroupThreadID, uint3 Gid : SV_GroupID)
{
    FRWTexture3D uInScatter     = Pass().InScatter;
    FRWTexture3D uTransmittance = Pass().Transmittance;
    FTexture2D   TransmittanceLut = Pass().TransmittanceLut;
    FTexture2D   MultiScatterLut  = Pass().MultiScatterLut;

    uint LutW, LutH, LutD;
    uInScatter.GetDimensions(LutW, LutH, LutD);

    const uint  Slice  = GTid.x;
    const uint  Index  = GTid.y * AP_SLICES + Slice;
    const uint2 Texel  = uint2(Gid.x * AP_COLUMNS + GTid.y, Gid.y);
    // Out of range threads still run the scan, since every lane has to reach its barriers.
    const bool  bValid = Texel.x < LutW && Texel.y < LutH && Slice < LutD;

    FEnvironmentParams Env = *Pass().Env;

    float2 UV     = (float2(Texel) + 0.5) / float2(LutW, LutH);
    float3 RayDir = GetCameraWorldRayDir(UV);

    float3 SunDir  = normalize(Pass().SunDirection);
    float3 MoonDir = Sky_MoonDirection(Env, SunDir);
    float  MieG    = clamp(Env.Misc.w, -0.99, 0.99);
    float  Aerosol = Env.AtmosphereParams.x;

    // The same lights the sky view LUT was built with, or the haze drifts off the horizon it should melt into.
    float3 SunIlluminance  = Env.SunTint.rgb * kSolarIrradiance;
    float3 MoonIlluminance = Env.SunTint.rgb * Env.AtmosphereParams.z;
    bool   bMoon           = any(MoonIlluminance > 0.0);

    float SunCos   = dot(RayDir, SunDir);
    float SunPhaseR = Sky_RayleighPhase(SunCos);
    float SunPhaseM = Sky_MiePhaseCS(SunCos, MieG);
    float MoonCos   = dot(RayDir, MoonDir);
    float MoonPhaseR = Sky_RayleighPhase(MoonCos);
    float MoonPhaseM = Sky_MiePhaseCS(MoonCos, MieG);

    float3 Origin = float3(0.0, Sky_ViewRadius(GetCameraPosition().y), 0.0);
    float  Exposure = max(Env.Misc.z, 1e-3);

    // Squared spacing, since even slices put the nearest sample 125m out and haze a whole street scene.
    const float Frac     = (float(Slice) + 0.5) / float(AP_SLICES);
    const float PrevFrac = Slice == 0u ? 0.0 : (float(Slice) - 0.5) / float(AP_SLICES);
    const float NextT    = Pass().Range * Frac * Frac;
    const float PrevT    = Pass().Range * PrevFrac * PrevFrac;
    const float Dt       = max(NextT - PrevT, 0.0);
    const float3 P       = Origin + RayDir * (PrevT + Dt * 0.5);

    // Clamped to the surface, not skipped, since skipping leaves a hard seam along the horizon.
    float  Radius = max(length(P), kPlanetR);
    float3 Up     = normalize(P);
    FSkyMedium M  = Sky_Medium(Radius - kPlanetR, Aerosol);
    float3 Scattering = M.ScatteringR + M.ScatteringM;
    float3 StepTrans  = exp(-M.Extinction * Dt);
    float3 InvExt     = 1.0 / max(M.Extinction, float3(1e-12, 1e-12, 1e-12));

    float  SunZenith    = dot(Up, SunDir);
    float  SunShadow    = (Sky_RaySphereIntersect(P + Up * 10.0, SunDir, kPlanetR).x > 0.0) ? 0.0 : 1.0;
    float3 S = (SunShadow * Sky_SampleTransmittance(TransmittanceLut, Radius, SunZenith) * (M.ScatteringR * SunPhaseR + M.ScatteringM * SunPhaseM)
             + Sky_SampleMultiScatter(MultiScatterLut, Radius, SunZenith) * Scattering) * SunIlluminance;

    if (bMoon)
    {
        float MoonZenith = dot(Up, MoonDir);
        float MoonShadow = (Sky_RaySphereIntersect(P + Up * 10.0, MoonDir, kPlanetR).x > 0.0) ? 0.0 : 1.0;
        S += (MoonShadow * Sky_SampleTransmittance(TransmittanceLut, Radius, MoonZenith) * (M.ScatteringR * MoonPhaseR + M.ScatteringM * MoonPhaseM)
            + Sky_SampleMultiScatter(MultiScatterLut, Radius, MoonZenith) * Scattering) * MoonIlluminance;
    }

    // Each slice's own light and transmittance, then an inclusive scan where a nearer segment dims every farther one.
    float3 Luminance  = bValid ? (S - S * StepTrans) * InvExt : float3(0.0, 0.0, 0.0);
    float3 Throughput = bValid ? StepTrans : float3(1.0, 1.0, 1.0);
    GLuminance[Index]  = Luminance;
    GThroughput[Index] = Throughput;

    [unroll]
    for (uint Offset = 1u; Offset < AP_SLICES; Offset <<= 1u)
    {
        GroupMemoryBarrierWithGroupSync();
        const bool bHasNearer = Slice >= Offset;
        float3 NearLuminance  = float3(0.0, 0.0, 0.0);
        float3 NearThroughput = float3(1.0, 1.0, 1.0);
        if (bHasNearer)
        {
            NearLuminance  = GLuminance[Index - Offset];
            NearThroughput = GThroughput[Index - Offset];
        }
        GroupMemoryBarrierWithGroupSync();
        Luminance  = NearLuminance + NearThroughput * Luminance;
        Throughput = NearThroughput * Throughput;
        GLuminance[Index]  = Luminance;
        GThroughput[Index] = Throughput;
    }

    if (bValid)
    {
        uint3 Coord = uint3(Texel, Slice);
        uInScatter[Coord]     = float4(SanitizeRadiance(Luminance * Exposure), 1.0);
        uTransmittance[Coord] = float4(saturate(Throughput), 1.0);
    }
}
