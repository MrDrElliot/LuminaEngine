#include "RuntimePCH.h"
#include "WaterComponent.h"
#include "TerrainComponent.h"
#include "World/Subsystems/TerrainSculptSystem.h"

namespace Lumina
{
    FMatrix4 WaterToWorld(const SWaterComponent& Water, const FMatrix4& EntityWorld)
    {
        return Math::Scale(EntityWorld, FVector3(Math::Max(Water.Extent.x, 0.01f), 1.0f, Math::Max(Water.Extent.y, 0.01f)));
    }

    int32 WaterGeometryWaveCount(const SWaterComponent& Water)
    {
        return Math::Clamp(Water.WaveCount, 1, 8) * 3;
    }

    void BuildWaterWaves(const SWaterComponent& Water, TSpan<FWaterWave> OutWaves)
    {
        const float WindLength = Math::Sqrt(Water.WindDirection.x * Water.WindDirection.x + Water.WindDirection.y * Water.WindDirection.y);
        const FVector2 Wind = WindLength > 1e-4f
            ? FVector2(Water.WindDirection.x / WindLength, Water.WindDirection.y / WindLength)
            : FVector2(1.0f, 0.0f);

        constexpr float MaxSteepness = 0.42f;
        constexpr float LengthRatio  = 0.86f;

        // Amplitude falls a little faster than wavelength, so fine ripples are gentler than the swell as on a real sea.
        constexpr float AmplitudePower = 1.25f;

        const int32 GeometryCount = WaterGeometryWaveCount(Water);
        const float WindFactor    = 0.5f + 0.5f * Math::Clamp(Water.WindSpeed * 0.1f, 0.0f, 1.0f);
        const float Choppiness    = Math::Clamp(Water.Choppiness, 0.0f, 1.0f);
        const int32 Count         = (int32)OutWaves.Num();

        for (int32 i = 0; i < Count; ++i)
        {
            const float Ratio = Math::Pow(LengthRatio, (float)i);

            // Hashed directions and phases, since a regular fan of waves interferes into visible stripes.
            const float Spread = 1.0f + 1.6f * Math::Clamp((float)i / 15.0f, 0.0f, 1.0f);
            const float Angle  = (Math::Fract((float)i * 0.6180339887f + 0.13f) - 0.5f) * Spread;
            const float Ca = Math::Cos(Angle);
            const float Sa = Math::Sin(Angle);

            FWaterWave& Wave = OutWaves[i];
            Wave.Direction = FVector2(Wind.x * Ca - Wind.y * Sa, Wind.x * Sa + Wind.y * Ca);
            Wave.K         = Math::TwoPi<float>() / (Math::Max(Water.WaveLength, 0.5f) * Ratio);
            Wave.Amplitude = Math::Min(Water.WaveAmplitude * Math::Pow(Ratio, AmplitudePower), MaxSteepness / Wave.K);
            Wave.Omega     = Math::Sqrt(9.81f * Wave.K) * WindFactor;
            Wave.Phase     = Math::Fract((float)i * 0.7548776662f + 0.31f) * Math::TwoPi<float>();

            // Normalized over the geometry waves so their summed crests never loop back on themselves.
            Wave.Chop = i < GeometryCount ? Choppiness / Math::Max(Wave.K * Wave.Amplitude * (float)GeometryCount, 1e-3f) : 0.0f;
        }

        // Slope variance of every shorter wave, which a pixel too coarse for them adds to its roughness in one read.
        float Tail = 0.0f;
        for (int32 i = Count - 1; i >= 0; --i)
        {
            OutWaves[i].TailVariance = Tail;
            const float Slope = OutWaves[i].K * OutWaves[i].Amplitude;
            Tail += 0.5f * Slope * Slope;
        }
    }

    namespace
    {
        float SumWaveHeight(TSpan<const FWaterWave> Waves, float WorldX, float WorldZ, float Time)
        {
            float Height = 0.0f;
            for (const FWaterWave& Wave : Waves)
            {
                Height += Wave.Amplitude * Math::Sin(Wave.K * (Wave.Direction.x * WorldX + Wave.Direction.y * WorldZ) - Wave.Omega * Time + Wave.Phase);
            }
            return Height;
        }
    }

    float WaterWaveHeight(const SWaterComponent& Water, float WorldX, float WorldZ, float Time)
    {
        FWaterWave Waves[kWaterMaxWaves];
        const TSpan<FWaterWave> Geometry(Waves, (uint32)WaterGeometryWaveCount(Water));
        BuildWaterWaves(Water, Geometry);
        return SumWaveHeight(Geometry, WorldX, WorldZ, Time);
    }

    FVector3 WaterWaveNormal(const SWaterComponent& Water, float WorldX, float WorldZ, float Time)
    {
        FWaterWave Waves[kWaterMaxWaves];
        const TSpan<FWaterWave> Geometry(Waves, (uint32)WaterGeometryWaveCount(Water));
        BuildWaterWaves(Water, Geometry);

        constexpr float Eps = 0.5f;
        const float HxL = SumWaveHeight(Geometry, WorldX - Eps, WorldZ, Time);
        const float HxR = SumWaveHeight(Geometry, WorldX + Eps, WorldZ, Time);
        const float HzL = SumWaveHeight(Geometry, WorldX, WorldZ - Eps, Time);
        const float HzR = SumWaveHeight(Geometry, WorldX, WorldZ + Eps, Time);
        return Math::Normalize(FVector3(-(HxR - HxL) / (2.0f * Eps), 1.0f, -(HzR - HzL) / (2.0f * Eps)));
    }

    float WaterShoalDepth(const SWaterComponent& Water)
    {
        return Math::Max(Water.ShoalDepthScale, 0.0f) * Math::Max(Water.WaveAmplitude, 0.0f);
    }

    float WaterShoreSwell(const SWaterComponent& Water, float BedDepth)
    {
        const float Shoal = WaterShoalDepth(Water);
        if (Shoal <= 0.0f)
        {
            return 1.0f;
        }
        const float T = Math::Clamp(BedDepth / Shoal, 0.0f, 1.0f);
        return T * T * (3.0f - 2.0f * T);
    }

    void FWaterBeds::Add(const STerrainComponent& Terrain, const FVector3& Origin)
    {
        Beds.Add({ &Terrain, Origin });
    }

    float FWaterBeds::Swell(const SWaterComponent& Water, float PlaneY, float WorldX, float WorldZ) const
    {
        const float Shoal = WaterShoalDepth(Water);
        float Depth = Shoal;
        for (const FBed& Bed : Beds)
        {
            float Height = 0.0f;
            if (Shoal > 0.0f && FTerrainSculptSystem::SampleHeight(*Bed.Terrain, Bed.Origin, WorldX, WorldZ, Height))
            {
                Depth = Math::Min(Depth, PlaneY - Height);
            }
        }
        return WaterShoreSwell(Water, Depth);
    }
}
