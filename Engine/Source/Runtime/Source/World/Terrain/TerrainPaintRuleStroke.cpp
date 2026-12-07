#include "RuntimePCH.h"
#include "TerrainPaintRuleStroke.h"

namespace Lumina
{
    namespace
    {
        constexpr float kRadToDeg = 57.29578f;
        // Bend, in meters of rise per meter squared, that a Relief Amount of 1 asks for.
        constexpr float kFullBend = 0.5f;

        // 1 inside a range and easing to 0 over Blend past either end.
        float Band(float Value, float Low, float High, float Blend)
        {
            const float T = Math::Saturate(Math::Min(Value - Low, High - Value) / Blend + 1.0f);
            return T * T * (3.0f - 2.0f * T);
        }
    }

    bool FTerrainPaintRuleStroke::Place(const FTerrainModifierGrid& Grid)
    {
        Priority = Rule.Priority;
        Pass     = 3;
        bSurface = true;
        bPaints  = TerrainModifier::CanPaint(Grid, Rule.Layer, Rule.Strength);
        Min      = FIntVector2(0);
        Max      = FIntVector2(Grid.Resolution - 1);
        return bPaints && Grid.Resolution >= 2;
    }

    void FTerrainPaintRuleStroke::ApplySurface(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, const float* Bordered, uint64* Weights) const
    {
        LUMINA_PROFILE_SCOPE();
        const int32 Wide = RectSize.x + 2;
        const float BreakupScale = 1.0f / Math::Max(Rule.BreakupScale, 0.25f);
        for (int32 Y = 0; Y < RectSize.y; ++Y)
        {
            for (int32 X = 0; X < RectSize.x; ++X)
            {
                const int32 At     = (Y + 1) * Wide + X + 1;
                const float Here   = Bordered[At] * Grid.MaxHeight;
                const float Left   = Bordered[At - 1] * Grid.MaxHeight;
                const float Right  = Bordered[At + 1] * Grid.MaxHeight;
                const float Near   = Bordered[At - Wide] * Grid.MaxHeight;
                const float Beyond = Bordered[At + Wide] * Grid.MaxHeight;

                const FVector2 P     = Grid.OriginXZ + FVector2(float(RectMin.x + X), float(RectMin.y + Y)) * Grid.Spacing;
                const float    Steep = std::atan(Math::Length(FVector2(Right - Left, Beyond - Near)) / (2.0f * Grid.Spacing)) * kRadToDeg;
                float Amount = Band(Steep, Rule.SlopeMin, Rule.SlopeMax, Rule.SlopeBlend);

                float Altitude = Grid.OriginY + Here;
                if (Rule.Breakup > 0.0f)
                {
                    Altitude += (TerrainModifier::Noise(P * BreakupScale).x * 2.0f - 1.0f) * Rule.Breakup;
                }
                Amount *= Band(Altitude, Rule.AltitudeMin, Rule.AltitudeMax, Rule.AltitudeBlend);

                if (Rule.Relief != ETerrainPaintRuleRelief::Any)
                {
                    // Positive where the ground cups upward around the sample.
                    const float Bend   = (Left + Right + Near + Beyond - 4.0f * Here) / (Grid.Spacing * Grid.Spacing);
                    const float Signed = Rule.Relief == ETerrainPaintRuleRelief::Hollows ? Bend : -Bend;
                    Amount *= Math::Saturate(Signed / Math::Max(Rule.ReliefAmount * kFullBend, 1e-4f));
                }
                if (Amount > 0.0f)
                {
                    TerrainModifier::PaintLayer(Weights[Y * RectSize.x + X], Rule.Layer, Amount * Rule.Strength);
                }
            }
        }
    }
}
