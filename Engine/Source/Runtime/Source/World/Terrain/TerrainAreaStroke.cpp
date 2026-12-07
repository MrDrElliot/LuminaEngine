#include "RuntimePCH.h"
#include "TerrainAreaStroke.h"
#include "Core/Templates/NumericLimits.h"
#include "World/Subsystems/TerrainSculptSystem.h"

namespace Lumina
{
    namespace
    {
        constexpr float kDegToRad = 0.017453292f;

        // Even-odd test of a point against a closed world space outline on XZ.
        bool InsideOutline(TSpan<const FSplineSample> Outline, const FVector2& P)
        {
            bool bInside = false;
            for (int32 i = 0, j = (int32)Outline.Num() - 1; i < (int32)Outline.Num(); j = i++)
            {
                const FVector2 A(Outline[i].Position.x, Outline[i].Position.z);
                const FVector2 B(Outline[j].Position.x, Outline[j].Position.z);
                if ((A.y > P.y) != (B.y > P.y) && P.x < (B.x - A.x) * (P.y - A.y) / (B.y - A.y) + A.x)
                {
                    bInside = !bInside;
                }
            }
            return bInside;
        }
    }

    bool FTerrainAreaStroke::Place(const FMatrix4& LocalToWorld, const FTerrainModifierGrid& Grid)
    {
        const FVector2 X(LocalToWorld[0].x, LocalToWorld[0].z);
        const FVector2 Z(LocalToWorld[2].x, LocalToWorld[2].z);
        const float LengthX = Math::Length(X);
        const float LengthZ = Math::Length(Z);
        if (LengthX < 1e-6f || LengthZ < 1e-6f)
        {
            return false;
        }
        Center   = FVector3(LocalToWorld[3]);
        AxisX    = X / LengthX;
        AxisZ    = Z / LengthZ;
        HalfSize = FVector2(Shape.Size.x * LengthX, Shape.Size.y * LengthZ) * 0.5f;

        Priority = Shape.Priority;
        Pass     = 1;
        bPaints  = TerrainModifier::CanPaint(Grid, Shape.PaintLayer, Shape.PaintAmount);

        const float Margin = Shape.Falloff + Shape.EdgeNoise;
        if (Shape.Shape == ETerrainAreaShape::Spline)
        {
            if (Outline.Num() < 3)
            {
                return false;
            }
            FVector2 Low(TNumericLimits<float>::Max());
            FVector2 High(-TNumericLimits<float>::Max());
            for (const FSplineSample& Sample : Outline)
            {
                Low  = Math::Min(Low,  FVector2(Sample.Position.x, Sample.Position.z));
                High = Math::Max(High, FVector2(Sample.Position.x, Sample.Position.z));
            }
            return SetRect(Grid, Low - FVector2(Margin), High + FVector2(Margin));
        }
        const FVector2 CenterXZ(Center.x, Center.z);
        const float    Reach = Math::Length(HalfSize) + Margin;
        return SetRect(Grid, CenterXZ - FVector2(Reach), CenterXZ + FVector2(Reach));
    }

    void FTerrainAreaStroke::Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>*) const
    {
        LUMINA_PROFILE_SCOPE();
        const int32 Count = RectSize.x * RectSize.y;
        if (Count <= 0 || Shape.Strength <= 0.0f)
        {
            return;
        }
        const float Margin = Shape.Falloff + Shape.EdgeNoise;
        const bool  bSpline = Shape.Shape == ETerrainAreaShape::Spline;

        TVector<float> NearestSq;
        TVector<float> NearestKey;
        if (bSpline)
        {
            // Far enough to reach every sample of the rect, since one deep inside the outline is still part of the area.
            const float Far = Math::Length(FVector2(Grid.Resolution, Grid.Resolution)) * Grid.Spacing;
            TerrainModifier::NearestOnPath(Grid, RectMin, RectSize, Outline, Far, NearestSq, NearestKey);
        }

        const ETerrainBrushFalloff Curve = (ETerrainBrushFalloff)Shape.FalloffShape;
        const bool     bPaint     = Weights != nullptr && TerrainModifier::CanPaint(Grid, Shape.PaintLayer, Shape.PaintAmount);
        const float    NoiseScale = 1.0f / Math::Max(Shape.EdgeNoiseScale, 0.25f);
        const float    Grade      = std::tan(Shape.Slope * kDegToRad);
        const FVector2 CenterXZ(Center.x, Center.z);

        for (int32 Index = 0; Index < Count; ++Index)
        {
            const FVector2 P      = Grid.OriginXZ + FVector2(float(RectMin.x + Index % RectSize.x), float(RectMin.y + Index / RectSize.x)) * Grid.Spacing;
            const FVector2 Offset = P - CenterXZ;
            const FVector2 Local(Math::Dot(Offset, AxisX), Math::Dot(Offset, AxisZ));

            // Distance past the outline, negative inside it.
            float Outside = 0.0f;
            switch (Shape.Shape)
            {
            case ETerrainAreaShape::Spline:
                Outside = std::sqrt(NearestSq[Index]) * (InsideOutline(Outline, P) ? -1.0f : 1.0f);
                break;
            case ETerrainAreaShape::Ellipse:
                Outside = (Math::Length(Local / Math::Max(HalfSize, FVector2(1e-4f))) - 1.0f) * Math::Min(HalfSize.x, HalfSize.y);
                break;
            default:
            {
                const FVector2 Past = Math::Abs(Local) - HalfSize;
                Outside = Math::Length(Math::Max(Past, FVector2(0.0f))) + Math::Min(Math::Max(Past.x, Past.y), 0.0f);
                break;
            }
            }
            if (Outside > Margin)
            {
                continue;
            }
            if (Shape.EdgeNoise > 0.0f)
            {
                Outside += (TerrainModifier::Noise(P * NoiseScale).x * 2.0f - 1.0f) * Shape.EdgeNoise;
            }

            const float Weight = Outside <= 0.0f ? 1.0f : FTerrainSculptSystem::FalloffWeight(Outside, Shape.Falloff, 1.0f, Curve);
            if (Weight <= 0.0f)
            {
                continue;
            }

            if (Shape.HeightMode != ETerrainSplineHeight::PaintOnly)
            {
                const float Ground  = Grid.OriginY + Heights[Index] * Grid.MaxHeight;
                const float Surface = Center.y + Shape.HeightOffset + Local.y * Grade;
                float Target = Surface;
                switch (Shape.HeightMode)
                {
                case ETerrainSplineHeight::Cut:    Target = Math::Min(Ground, Surface); break;
                case ETerrainSplineHeight::Fill:   Target = Math::Max(Ground, Surface); break;
                case ETerrainSplineHeight::Offset: Target = Ground + Shape.HeightOffset; break;
                default: break;
                }
                const float Moved = Math::Mix(Ground, Target, Weight * Math::Saturate(Shape.Strength));
                Heights[Index] = Math::Saturate((Moved - Grid.OriginY) / Math::Max(Grid.MaxHeight, 1e-4f));
            }
            if (bPaint)
            {
                TerrainModifier::PaintLayer(Weights[Index], Shape.PaintLayer, Weight * Shape.PaintAmount);
            }
        }
    }
}
