#include "RuntimePCH.h"
#include "TerrainSplineStroke.h"
#include "Core/Templates/NumericLimits.h"
#include "World/Subsystems/TerrainSculptSystem.h"

namespace Lumina
{
    namespace
    {
        // The bed's paint feathers over this share of the falloff, so a road's surface ends just past its edge.
        constexpr float kBedFeatherShare = 0.3f;

        float EdgeNoise2D(float X, float Y)
        {
            return TerrainModifier::Noise(FVector2(X, Y)).x * 2.0f - 1.0f;
        }
    }

    float FTerrainSplineStroke::Reach() const
    {
        float WidthScale   = 0.0f;
        float FalloffScale = 0.0f;
        for (const FSplineSample& Sample : Samples)
        {
            WidthScale   = Math::Max(WidthScale, Sample.Scale.x);
            FalloffScale = Math::Max(FalloffScale, Sample.Scale.z);
        }
        return 0.5f * Shape.Width * WidthScale + Shape.Falloff * FalloffScale + Shape.EdgeNoise;
    }

    bool FTerrainSplineStroke::ComputeRect(const FTerrainModifierGrid& Grid)
    {
        if (Samples.Num() < 2)
        {
            return false;
        }
        FVector2 Low(TNumericLimits<float>::Max());
        FVector2 High(-TNumericLimits<float>::Max());
        for (const FSplineSample& Sample : Samples)
        {
            Low  = Math::Min(Low,  FVector2(Sample.Position.x, Sample.Position.z));
            High = Math::Max(High, FVector2(Sample.Position.x, Sample.Position.z));
        }
        Priority = Shape.Priority;
        Pass     = 1;
        bPaints  = TerrainModifier::CanPaint(Grid, Shape.BedLayer, Shape.BedPaint) || TerrainModifier::CanPaint(Grid, Shape.BankLayer, Shape.BankPaint);
        return SetRect(Grid, Low - FVector2(Reach()), High + FVector2(Reach()));
    }

    void FTerrainSplineStroke::Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>*) const
    {
        LUMINA_PROFILE_SCOPE();
        const int32 NumSamples = Samples.Num();
        const int32 Count      = RectSize.x * RectSize.y;
        if (NumSamples < 2 || Count <= 0 || Shape.Strength <= 0.0f)
        {
            return;
        }

        const float Far = Reach();
        TVector<float> NearestSq;
        TVector<float> NearestKey;
        if (!TerrainModifier::NearestOnPath(Grid, RectMin, RectSize, Samples, Far, NearestSq, NearestKey))
        {
            return;
        }

        const ETerrainBrushFalloff Curve = (ETerrainBrushFalloff)Shape.FalloffShape;
        const bool  bBed  = Weights != nullptr && TerrainModifier::CanPaint(Grid, Shape.BedLayer, Shape.BedPaint);
        const bool  bBank = Weights != nullptr && TerrainModifier::CanPaint(Grid, Shape.BankLayer, Shape.BankPaint);
        const float NoiseScale = 1.0f / Math::Max(Shape.EdgeNoiseScale, 0.25f);

        for (int32 Index = 0; Index < Count; ++Index)
        {
            if (NearestSq[Index] > Far * Far)
            {
                continue;
            }
            const int32 Segment = Math::Min(int32(NearestKey[Index]), NumSamples - 2);
            const float T       = NearestKey[Index] - float(Segment);
            const FSplineSample& From = Samples[Segment];
            const FSplineSample& To   = Samples[Segment + 1];
            const FVector3 Scale = Math::Max(Math::Mix(From.Scale, To.Scale, FVector3(T)), FVector3(0.0f));

            const float HalfWidth = 0.5f * Shape.Width * Scale.x;
            const float Soft      = Shape.Falloff * Scale.z;
            const float Distance  = std::sqrt(NearestSq[Index]);

            const int32    X = RectMin.x + Index % RectSize.x;
            const int32    Y = RectMin.y + Index / RectSize.x;
            const FVector2 P = Grid.OriginXZ + FVector2(float(X), float(Y)) * Grid.Spacing;

            // Two octaves push the edges in and out, and the bed's own profile below still reads the true distance.
            float EdgeDistance = Distance;
            if (Shape.EdgeNoise > 0.0f)
            {
                const float Wander = EdgeNoise2D(P.x * NoiseScale, P.y * NoiseScale) * 0.7f + EdgeNoise2D(P.x * NoiseScale * 2.7f + 31.0f, P.y * NoiseScale * 2.7f - 17.0f) * 0.3f;
                EdgeDistance = Math::Max(Distance + Wander * Shape.EdgeNoise, 0.0f);
            }

            const float Outer  = HalfWidth + Soft;
            const float Weight = Outer > 0.0f ? FTerrainSculptSystem::FalloffWeight(EdgeDistance, Outer, Soft / Outer, Curve) : 0.0f;
            if (Weight <= 0.0f)
            {
                continue;
            }

            if (Shape.HeightMode != ETerrainSplineHeight::PaintOnly)
            {
                const float Ground  = Grid.OriginY + Heights[Index] * Grid.MaxHeight;
                const float Across  = HalfWidth > 1e-4f ? Math::Min(Distance / HalfWidth, 1.0f) : 1.0f;
                const float Channel = Shape.ChannelDepth * Scale.y * (1.0f - Across * Across);
                const float Bed     = Math::Mix(From.Position.y, To.Position.y, T) + Shape.HeightOffset - Channel;

                float Target = Bed;
                switch (Shape.HeightMode)
                {
                case ETerrainSplineHeight::Cut:    Target = Math::Min(Ground, Bed); break;
                case ETerrainSplineHeight::Fill:   Target = Math::Max(Ground, Bed); break;
                case ETerrainSplineHeight::Offset: Target = Ground + Shape.HeightOffset - Channel; break;
                default: break;
                }

                const float Moved = Math::Mix(Ground, Target, Weight * Math::Saturate(Shape.Strength));
                Heights[Index] = Math::Saturate((Moved - Grid.OriginY) / Math::Max(Grid.MaxHeight, 1e-4f));
            }

            if (bBank)
            {
                TerrainModifier::PaintLayer(Weights[Index], Shape.BankLayer, Weight * Shape.BankPaint);
            }
            if (bBed)
            {
                const float Feather = Math::Max(Math::Min(Soft * kBedFeatherShare, Math::Max(HalfWidth, Grid.Spacing)), Grid.Spacing);
                const float BedEdge = HalfWidth + Feather;
                TerrainModifier::PaintLayer(Weights[Index], Shape.BedLayer, FTerrainSculptSystem::FalloffWeight(EdgeDistance, BedEdge, Feather / BedEdge, ETerrainBrushFalloff::Smooth) * Shape.BedPaint);
            }
        }
    }

    uint64 TerrainModifier::HashPath(const SSplineComponent& Spline, const FMatrix4& LocalToWorld, float Step)
    {
        const auto Add = [](uint64 Seed, const auto& Value) { return Containers::CombineHash(Seed, Containers::HashBytes(&Value, sizeof(Value))); };
        uint64 Hash = Containers::HashBytes(&LocalToWorld, sizeof(FMatrix4));
        for (const SSplinePoint& Point : Spline.Points)
        {
            Hash = Add(Hash, Point.Location);
            Hash = Add(Hash, Point.ArriveTangent);
            Hash = Add(Hash, Point.LeaveTangent);
            Hash = Add(Hash, Point.Scale);
        }
        Hash = Add(Hash, Spline.bClosedLoop);
        return Add(Hash, Step);
    }

    void TerrainModifier::SamplePath(const SSplineComponent& Spline, const FMatrix4& LocalToWorld, float Step, TVector<FSplineSample>& Out)
    {
        SSplineComponent Dense = Spline;
        Dense.UpdateTangents();
        const float Length = BuildSplineSamples(Dense, LocalToWorld, Out);
        const int32 Wanted = Math::Clamp(int32(std::ceil(Length / (Math::Max(Step, 0.1f) * float(Math::Max(Dense.GetNumSegments(), 1))))), 2, 256);
        if (Wanted != Dense.SamplesPerSegment)
        {
            Dense.SamplesPerSegment = Wanted;
            BuildSplineSamples(Dense, LocalToWorld, Out);
        }
    }
}
