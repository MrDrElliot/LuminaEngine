#include "RuntimePCH.h"
#include "TerrainLandformStroke.h"
#include "Core/Templates/NumericLimits.h"

namespace Lumina
{
    namespace
    {
        // Share of the radius over which Raise and Lower ease in from the foot, and the base layer's paint with them.
        constexpr float kEdgeShare    = 0.15f;
        // Lifts the detail back to about the height of the smooth shape it replaces.
        constexpr float kDetailGain   = 1.8f;
        constexpr float kRadToDeg     = 57.29578f;
        // Keeps the default Erosion from wearing away every octave past the first.
        constexpr float kErosionScale = 0.3f;
        // Share of the radius the summit can sit off center at full Irregularity, so a peak is not a cone about its entity.
        constexpr float kSummitDrift  = 0.25f;

        float Ease(float T)
        {
            return T * T * (3.0f - 2.0f * T);
        }
    }

    bool FTerrainLandformStroke::Place(const FMatrix4& LocalToWorld, const FTerrainModifierGrid& Grid)
    {
        const FVector2 AxisX(LocalToWorld[0].x, LocalToWorld[0].z);
        const FVector2 AxisZ(LocalToWorld[2].x, LocalToWorld[2].z);
        const float    Det = AxisX.x * AxisZ.y - AxisZ.x * AxisX.y;
        if (Math::Abs(Det) < 1e-8f)
        {
            return false;
        }
        Center      = FVector3(LocalToWorld[3]);
        ToLocalX    = FVector2(AxisZ.y, -AxisZ.x) / Det;
        ToLocalZ    = FVector2(-AxisX.y, AxisX.x) / Det;
        HeightScale = Math::Length(FVector3(LocalToWorld[1]));
        Reach       = Shape.Radius * (1.0f + Shape.Irregularity * (1.0f + kSummitDrift)) * Math::Max(Math::Length(AxisX), Math::Length(AxisZ));

        Priority = Shape.Priority;
        Pass     = 0;
        bPaints  = TerrainModifier::CanPaint(Grid, Shape.BaseLayer, 1.0f) || TerrainModifier::CanPaint(Grid, Shape.PeakLayer, 1.0f) || TerrainModifier::CanPaint(Grid, Shape.SlopeLayer, 1.0f);
        const FVector2 CenterXZ(Center.x, Center.z);
        if (Path.Num() >= 2)
        {
            FVector2 Low(TNumericLimits<float>::Max());
            FVector2 High(-TNumericLimits<float>::Max());
            float    Widest = 0.0f;
            for (const FSplineSample& Sample : Path)
            {
                Low    = Math::Min(Low,  FVector2(Sample.Position.x, Sample.Position.z));
                High   = Math::Max(High, FVector2(Sample.Position.x, Sample.Position.z));
                Widest = Math::Max(Widest, Sample.Scale.x);
            }
            Reach = Shape.Radius * (1.0f + Shape.Irregularity) * Widest;
            return SetRect(Grid, Low - FVector2(Reach), High + FVector2(Reach));
        }
        if (Stamp != nullptr)
        {
            Reach *= 1.4143f;
        }
        return SetRect(Grid, CenterXZ - FVector2(Reach), CenterXZ + FVector2(Reach));
    }

    FTerrainLandformStroke::FRelief FTerrainLandformStroke::Evaluate(const FVector2& NoisePoint, float R, float Scale, const float* StampLevel) const
    {
        FRelief Out;
        const float    Radius = Math::Max(Shape.Radius, 1.0f);
        const FVector2 Seeded = NoisePoint + FVector2(float(Shape.Seed) * 613.7f, float(Shape.Seed) * -271.3f);

        if (Shape.Irregularity > 0.0f && StampLevel == nullptr)
        {
            const float Lobes = TerrainModifier::Noise(Seeded / (Radius * 0.5f)).x * 0.65f + TerrainModifier::Noise(Seeded / (Radius * 0.19f) + FVector2(7.0f)).x * 0.35f;
            R /= 1.0f + Shape.Irregularity * (Lobes * 2.0f - 1.0f);
        }
        if (R >= 1.0f)
        {
            return Out;
        }
        Out.Edge = Ease(Math::Saturate((1.0f - R) / kEdgeShare));

        const float T     = Math::Saturate((1.0f - R) / Math::Max(1.0f - Shape.TopSize, 0.05f));
        float       Level = StampLevel != nullptr ? *StampLevel * Out.Edge : std::pow(Math::Mix(T, Ease(T), Math::Saturate(Shape.Roundness)), Math::Max(Shape.Sharpness, 0.1f));

        if (Shape.Ruggedness > 0.0f)
        {
            FVector2 Q = Seeded / Math::Max(Shape.FeatureSize, 1.0f);
            if (Shape.Warp > 0.0f)
            {
                const FVector2 Bend(TerrainModifier::Noise(Q * 0.5f + FVector2(17.3f, 5.1f)).x, TerrainModifier::Noise(Q * 0.5f - FVector2(31.7f, 9.2f)).x);
                Q += (Bend * 2.0f - FVector2(1.0f)) * (Shape.Warp / Math::Max(Shape.FeatureSize, 1.0f));
            }

            // Each octave counts for less where the octaves before it already slope, which leaves ridgelines sharp and flanks worn smooth.
            float    Sum    = 0.0f;
            float    Norm   = 0.0f;
            float    Amp    = 0.5f;
            FVector2 Slopes(0.0f);
            for (int32 Octave = 0; Octave < Math::Clamp(Shape.Octaves, 1, 8); ++Octave)
            {
                const FVector3 N     = TerrainModifier::Noise(Q);
                const float    Value = Math::Mix(N.x, 1.0f - Math::Abs(2.0f * N.x - 1.0f), Math::Saturate(Shape.Ridged));
                Slopes += FVector2(N.y, N.z);
                Sum    += Amp * Value / (1.0f + kErosionScale * Shape.Erosion * Math::Dot(Slopes, Slopes));
                Norm   += Amp;
                Amp    *= 0.5f;
                Q       = FVector2(0.8f * Q.x - 0.6f * Q.y, 0.6f * Q.x + 0.8f * Q.y) * 2.03f;
            }
            Level *= Math::Mix(1.0f, kDetailGain * Sum / Norm, Math::Saturate(Shape.Ruggedness));
        }

        if (Shape.CraterSize > 0.0f && R < Shape.CraterSize)
        {
            Level -= Shape.CraterDepth * Ease(1.0f - R / Shape.CraterSize);
        }

        if (Shape.Terraces > 0)
        {
            const float Steps = Level * float(Shape.Terraces);
            const float Bench = std::floor(Steps);
            const float Rise  = Math::Saturate((Steps - Bench - 0.5f) / Math::Max(1.0f - Shape.TerraceSharpness, 0.02f) + 0.5f);
            Level = (Bench + Ease(Rise)) / float(Shape.Terraces);
        }

        Out.Height = Shape.Height * Scale * Level;
        return Out;
    }

    void FTerrainLandformStroke::Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>* Kept) const
    {
        LUMINA_PROFILE_SCOPE();
        if (RectSize.x <= 0 || RectSize.y <= 0 || Shape.Strength <= 0.0f)
        {
            return;
        }
        const bool bBase  = Weights != nullptr && TerrainModifier::CanPaint(Grid, Shape.BaseLayer, 1.0f);
        const bool bPeak  = Weights != nullptr && TerrainModifier::CanPaint(Grid, Shape.PeakLayer, 1.0f);
        const bool bSlope = Weights != nullptr && TerrainModifier::CanPaint(Grid, Shape.SlopeLayer, 1.0f);

        // Steepness is read off the landform's own relief with a border of one sample, so a block's edge gets the same paint as its middle.
        const int32       Pad  = bSlope ? 1 : 0;
        const FIntVector2 Wide = RectSize + FIntVector2(2 * Pad);
        const FVector2    CenterXZ(Center.x, Center.z);
        const FIntVector2 WideMin = RectMin - FIntVector2(Pad);
        const float       Radius  = Math::Max(Shape.Radius, 1.0f);

        // The relief depends on where the samples are and never on the ground, so an unchanged landform reads back what it kept.
        const int32    Count = Wide.x * Wide.y;
        TVector<uint8> Own;
        TVector<uint8>& Bytes = Kept != nullptr ? *Kept : Own;
        const bool bFilled = (int32)Bytes.Num() == Count * int32(sizeof(FRelief));
        if (!bFilled)
        {
            Bytes.Reset();
            Bytes.SetNumZeroed(Count * int32(sizeof(FRelief)));
        }
        FRelief* Field = reinterpret_cast<FRelief*>(Bytes.GetData());

        TVector<float> NearestSq;
        TVector<float> NearestKey;
        const bool bPath = Path.Num() >= 2;
        const bool bNear = !bPath || bFilled || TerrainModifier::NearestOnPath(Grid, WideMin, Wide, Path, Reach, NearestSq, NearestKey);
        for (int32 Index = 0; bNear && !bFilled && Index < Count; ++Index)
        {
            const FVector2 Offset = Grid.OriginXZ + FVector2(float(WideMin.x + Index % Wide.x), float(WideMin.y + Index / Wide.x)) * Grid.Spacing - CenterXZ;
            if (bPath)
            {
                if (NearestSq[Index] > Reach * Reach)
                {
                    continue;
                }
                const int32    Segment = Math::Min(int32(NearestKey[Index]), (int32)Path.Num() - 2);
                const FVector3 Scale   = Math::Max(Math::Mix(Path[Segment].Scale, Path[Segment + 1].Scale, FVector3(NearestKey[Index] - float(Segment))), FVector3(0.0f));
                Field[Index] = Evaluate(Offset, std::sqrt(NearestSq[Index]) / Math::Max(Radius * Scale.x, 1e-3f), HeightScale * Scale.y);
            }
            else if (Math::Dot(Offset, Offset) < Reach * Reach)
            {
                const FVector2 Local(Math::Dot(ToLocalX, Offset), Math::Dot(ToLocalZ, Offset));
                if (Stamp != nullptr)
                {
                    const FVector2 Across = Local / Radius;
                    const float    Level  = Stamp->Sample(Across.x * 0.5f + 0.5f, Across.y * 0.5f + 0.5f);
                    Field[Index] = Evaluate(Local, Math::Max(Math::Abs(Across.x), Math::Abs(Across.y)), HeightScale, &Level);
                }
                else
                {
                    const FVector2 Seeded = Local + FVector2(float(Shape.Seed) * 613.7f, float(Shape.Seed) * -271.3f);
                    const FVector2 Drift(TerrainModifier::Noise(Seeded / (Radius * 0.8f) + FVector2(3.1f, 41.7f)).x, TerrainModifier::Noise(Seeded / (Radius * 0.8f) - FVector2(23.9f, 11.3f)).x);
                    const FVector2 Summit = Local + (Drift * 2.0f - FVector2(1.0f)) * (Radius * kSummitDrift * Shape.Irregularity);
                    Field[Index] = Evaluate(Local, Math::Length(Summit) / Radius, HeightScale);
                }
            }
        }
        if (!Algo::AnyOf(Field, Field + Count, [](const FRelief& Relief) { return Relief.Edge > 0.0f; }))
        {
            return;
        }

        const float Summit = Shape.Height * HeightScale;
        for (int32 Y = 0; Y < RectSize.y; ++Y)
        {
            for (int32 X = 0; X < RectSize.x; ++X)
            {
                const int32    At     = (Y + Pad) * Wide.x + X + Pad;
                const FRelief& Relief = Field[At];
                if (Relief.Edge <= 0.0f)
                {
                    continue;
                }
                const int32 Index  = Y * RectSize.x + X;
                const float Ground = Grid.OriginY + Heights[Index] * Grid.MaxHeight;

                float Target = Ground + Relief.Height;
                switch (Shape.Blend)
                {
                case ETerrainLandformBlend::Raise: Target = Math::Mix(Ground, Math::Max(Ground, Center.y + Relief.Height), Relief.Edge); break;
                case ETerrainLandformBlend::Lower: Target = Math::Mix(Ground, Math::Min(Ground, Center.y + Relief.Height), Relief.Edge); break;
                default: break;
                }
                const float Moved = Math::Mix(Ground, Target, Math::Saturate(Shape.Strength));
                Heights[Index] = Math::Saturate((Moved - Grid.OriginY) / Math::Max(Grid.MaxHeight, 1e-4f));

                // Where the ground already stood clear of a Raise or Lower, the landform is not there to paint.
                if (Shape.Blend != ETerrainLandformBlend::Add && Target == Ground)
                {
                    continue;
                }
                if (bBase)
                {
                    TerrainModifier::PaintLayer(Weights[Index], Shape.BaseLayer, Relief.Edge);
                }
                if (bPeak && Math::Abs(Summit) > 1e-4f)
                {
                    TerrainModifier::PaintLayer(Weights[Index], Shape.PeakLayer, Ease(Math::Saturate((Relief.Height / Summit - Shape.PeakStart) / Math::Max(Shape.PeakBlend, 0.01f))));
                }
                if (bSlope)
                {
                    const FVector2 Grade(Field[At + 1].Height - Field[At - 1].Height, Field[At + Wide.x].Height - Field[At - Wide.x].Height);
                    const float    Steep = std::atan(Math::Length(Grade) / (2.0f * Grid.Spacing)) * kRadToDeg;
                    TerrainModifier::PaintLayer(Weights[Index], Shape.SlopeLayer, Ease(Math::Saturate((Steep - Shape.SlopeStart) / Math::Max(Shape.SlopeBlend, 0.5f))));
                }
            }
        }
    }
}
