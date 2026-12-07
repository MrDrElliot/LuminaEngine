#include "RuntimePCH.h"
#include "TerrainErosionStroke.h"

#include "Containers/HashPrimitives.h"

namespace Lumina
{
    namespace
    {
        // Samples a side past which a simulation runs on every second, third or later sample and is laid back smoothly.
        constexpr int32 kMaxSide        = 1024;
        constexpr int32 kMaxDrops       = 2500000;
        constexpr float kMinCapacity    = 0.01f;
        constexpr float kEvaporation    = 0.02f;
        constexpr float kGravity        = 4.0f;
        // Height of settled sediment that paints its layer in full.
        constexpr float kFullSediment   = 0.75f;

        float UnitFloat(uint64& State)
        {
            State = Containers::MixHash64(State + 0x9E3779B97F4A7C15ull);
            return float(State >> 40) * (1.0f / 16777216.0f);
        }

        struct FBrushTap
        {
            int32 OffsetX;
            int32 OffsetY;
            float Weight;
        };
    }

    void TerrainErosion::Simulate(const STerrainErosionComponent& Settings, int32 Width, int32 Height, float CellMeters, float MaxHeight, float AreaMeters, TVector<float>& Heights)
    {
        const int32 Count = Width * Height;
        if (Width < 4 || Height < 4 || Heights.Num() != Count)
        {
            Heights.Reset();
            return;
        }

        // Heights in cells, so a slope reads the same whatever the terrain's spacing.
        const float ToCells = MaxHeight / CellMeters;
        TVector<float> Ground(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            Ground[i] = Heights[i] * ToCells;
        }
        const TVector<float> Before = Ground;

        const int32 Reach = Math::Clamp(int32(std::ceil(Settings.Radius / CellMeters)), 1, 8);
        TVector<FBrushTap> Brush;
        float BrushSum = 0.0f;
        for (int32 Y = -Reach; Y <= Reach; ++Y)
        {
            for (int32 X = -Reach; X <= Reach; ++X)
            {
                const float Weight = 1.0f - std::sqrt(float(X * X + Y * Y)) / float(Reach + 1);
                if (Weight > 0.0f)
                {
                    Brush.Add({ X, Y, Weight });
                    BrushSum += Weight;
                }
            }
        }
        for (FBrushTap& Tap : Brush)
        {
            Tap.Weight /= BrushSum;
        }

        const auto Sample = [&](float X, float Y, FVector2& OutSlope)
        {
            const int32 NodeX = int32(X);
            const int32 NodeY = int32(Y);
            const float U = X - float(NodeX);
            const float V = Y - float(NodeY);
            const float* Row = Ground.GetData() + NodeY * Width + NodeX;
            const float NW = Row[0], NE = Row[1], SW = Row[Width], SE = Row[Width + 1];
            OutSlope = FVector2((NE - NW) * (1.0f - V) + (SE - SW) * V, (SW - NW) * (1.0f - U) + (SE - NE) * U);
            return NW * (1.0f - U) * (1.0f - V) + NE * U * (1.0f - V) + SW * (1.0f - U) * V + SE * U * V;
        };

        // Adds Amount over the brush around a node and returns how much of it landed inside the field.
        const auto Spread = [&](int32 NodeX, int32 NodeY, float Amount)
        {
            float Landed = 0.0f;
            for (const FBrushTap& Tap : Brush)
            {
                const int32 X = NodeX + Tap.OffsetX;
                const int32 Y = NodeY + Tap.OffsetY;
                if (X >= 0 && Y >= 0 && X < Width && Y < Height)
                {
                    Ground[Y * Width + X] += Amount * Tap.Weight;
                    Landed += Amount * Tap.Weight;
                }
            }
            return Landed;
        };

        const int32 Drops = int32(Math::Clamp(Settings.Rain * AreaMeters, 0.0f, float(kMaxDrops)));
        const float MaxX  = float(Width - 1) - 0.001f;
        const float MaxY  = float(Height - 1) - 0.001f;
        uint64 Random = uint64(uint32(Settings.Seed)) * 0xD1B54A32D192ED03ull + 1ull;
        for (int32 Drop = 0; Drop < Drops; ++Drop)
        {
            FVector2 Position(UnitFloat(Random) * MaxX, UnitFloat(Random) * MaxY);
            FVector2 Heading(0.0f);
            float Speed    = 1.0f;
            float Water    = 1.0f;
            float Sediment = 0.0f;

            for (int32 Step = 0; Step < Settings.Lifetime; ++Step)
            {
                const int32 NodeX = int32(Position.x);
                const int32 NodeY = int32(Position.y);

                FVector2 Slope;
                const float Here = Sample(Position.x, Position.y, Slope);
                Heading = Heading * Settings.Inertia - Slope * (1.0f - Settings.Inertia);
                const float Length = Math::Length(Heading);
                if (Length < 1e-6f)
                {
                    break;
                }
                Heading /= Length;
                Position += Heading;
                if (Position.x < 0.0f || Position.y < 0.0f || Position.x >= MaxX || Position.y >= MaxY)
                {
                    break;
                }

                FVector2 Unused;
                const float Drop01 = Sample(Position.x, Position.y, Unused) - Here;
                const float Carry  = Math::Max(-Drop01 * Speed * Water * Settings.Capacity, kMinCapacity);
                if (Sediment > Carry || Drop01 > 0.0f)
                {
                    // Uphill the drop fills the pit it sits in, and otherwise it lays down part of what it cannot carry.
                    const float Laid = Drop01 > 0.0f ? Math::Min(Drop01, Sediment) : (Sediment - Carry) * Settings.DepositRate;
                    Sediment -= Laid;
                    // Laid over the brush, since sediment dropped on a single cell of a steep face stands up as a spike.
                    Spread(NodeX, NodeY, Laid);
                }
                else
                {
                    // Never more than the drop fell, or it would dig a pit behind itself.
                    const float Cut = Math::Min((Carry - Sediment) * Settings.ErosionRate, -Drop01);
                    Sediment -= Spread(NodeX, NodeY, -Cut);
                }
                Speed = std::sqrt(Math::Max(Speed * Speed - Drop01 * kGravity, 0.0f));
                Water *= 1.0f - kEvaporation;
            }
        }

        for (int32 i = 0; i < Count; ++i)
        {
            Heights[i] = (Ground[i] - Before[i]) / ToCells;
        }
    }

    bool FTerrainErosionStroke::Place(const FMatrix4& LocalToWorld, const FTerrainModifierGrid& Grid)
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
        Pass     = 2;
        bPaints  = TerrainModifier::CanPaint(Grid, Shape.SedimentLayer, Shape.SedimentPaint);

        const FVector2 CenterXZ(Center.x, Center.z);
        const FVector2 Reach = Math::Abs(AxisX) * HalfSize.x + Math::Abs(AxisZ) * HalfSize.y;
        return SetRect(Grid, CenterXZ - Reach, CenterXZ + Reach);
    }

    void FTerrainErosionStroke::SimulationRect(FIntVector2& OutMin, FIntVector2& OutSize, int32& OutStep) const
    {
        OutMin  = Min;
        OutSize = Max - Min + FIntVector2(1);
        OutStep = Math::Max((Math::Max(OutSize.x, OutSize.y) + kMaxSide - 1) / kMaxSide, 1);
    }

    float FTerrainErosionStroke::Mask(const FVector2& WorldXZ) const
    {
        const FVector2 Offset = WorldXZ - FVector2(Center.x, Center.z);
        const float Inside = Math::Min(HalfSize.x - Math::Abs(Math::Dot(Offset, AxisX)), HalfSize.y - Math::Abs(Math::Dot(Offset, AxisZ)));
        const float T = Shape.Falloff > 1e-4f ? Math::Saturate(Inside / Shape.Falloff) : (Inside > 0.0f ? 1.0f : 0.0f);
        return T * T * (3.0f - 2.0f * T);
    }

    void FTerrainErosionStroke::Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>*) const
    {
        LUMINA_PROFILE_SCOPE();
        if (Field == nullptr || Field->Delta.IsEmpty())
        {
            return;
        }
        const int32 Wide  = Field->Width();
        const int32 Tall  = Field->Height();
        const float ToField = 1.0f / float(Field->Step);
        for (int32 Y = 0; Y < RectSize.y; ++Y)
        {
            for (int32 X = 0; X < RectSize.x; ++X)
            {
                const FIntVector2 Sample = RectMin + FIntVector2(X, Y);
                const float FieldX = float(Sample.x - Field->Min.x) * ToField;
                const float FieldY = float(Sample.y - Field->Min.y) * ToField;
                if (FieldX < 0.0f || FieldY < 0.0f || FieldX > float(Wide - 1) || FieldY > float(Tall - 1))
                {
                    continue;
                }
                const float Fade = Mask(Grid.OriginXZ + FVector2(float(Sample.x), float(Sample.y)) * Grid.Spacing) * Shape.Strength;
                if (Fade <= 0.0f)
                {
                    continue;
                }
                const int32 NodeX = Math::Min(int32(FieldX), Wide - 2);
                const int32 NodeY = Math::Min(int32(FieldY), Tall - 2);
                const float U = FieldX - float(NodeX);
                const float V = FieldY - float(NodeY);
                const float* Row = Field->Delta.GetData() + NodeY * Wide + NodeX;
                const float Change = Math::Mix(Math::Mix(Row[0], Row[1], U), Math::Mix(Row[Wide], Row[Wide + 1], U), V) * Fade;

                Heights[Y * RectSize.x + X] += Change;
                if (bPaints && Weights != nullptr && Change > 0.0f)
                {
                    TerrainModifier::PaintLayer(Weights[Y * RectSize.x + X], Shape.SedimentLayer, Math::Saturate(Change * Grid.MaxHeight / kFullSediment) * Shape.SedimentPaint);
                }
            }
        }
    }
}
