#include "RuntimePCH.h"
#include "SplineSurfaceMesh.h"

namespace Lumina
{
    void SplineSurface::Build(const FSplineSurfaceShape& Shape, TSpan<const FSplineSample> Samples, const FMatrix4& LocalToWorld, TSpan<const FTerrainHeightView> Grounds, FSplineSurfaceMesh& Out)
    {
        Out = {};
        const int32 Rows    = (int32)Samples.Num();
        const int32 Columns = Math::Clamp(Shape.Columns, 1, 32);
        if (Rows < 2)
        {
            return;
        }

        const FMatrix4 WorldToLocal = Math::Inverse(LocalToWorld);
        const FMatrix3 NormalToLocal = Math::Transpose(FMatrix3(LocalToWorld));
        const FVector3 Up(0.0f, 1.0f, 0.0f);
        const int32 Across = Columns + 1;
        Out.Positions.Reserve(Rows * Across);
        Out.Normals.Reserve(Rows * Across);
        Out.UVs.Reserve(Rows * Across);

        float Level = Samples[0].Position.y;
        for (int32 Row = 0; Row < Rows; ++Row)
        {
            const FSplineSample& Sample = Samples[(uint32)Row];
            const FVector3 Ahead  = Samples[(uint32)Math::Min(Row + 1, Rows - 1)].Position - Samples[(uint32)Math::Max(Row - 1, 0)].Position;
            const FVector2 Flat(Ahead.x, Ahead.z);
            const float    Length = Math::Length(Flat);
            const FVector3 Along  = Length > 1e-5f ? FVector3(Flat.x / Length, 0.0f, Flat.y / Length) : FVector3(1.0f, 0.0f, 0.0f);
            const FVector3 Right  = Math::Cross(Along, Up);
            const float    Half   = Shape.Width * 0.5f * Math::Max(Sample.Scale.x, 0.0f);
            Level = Shape.bNeverClimbs ? Math::Min(Level, Sample.Position.y) : Sample.Position.y;

            for (int32 Column = 0; Column < Across; ++Column)
            {
                const float Side = float(Column) / float(Columns);
                FVector3 Point  = Sample.Position + Right * (Half * (Side * 2.0f - 1.0f));
                FVector3 Normal = Up;
                Point.y = Level;
                for (uint32 Ground = 0; !Shape.bLevel && Ground < Grounds.Num(); ++Ground)
                {
                    float Height = 0.0f;
                    if (Grounds[Ground].SampleHeight(Point.x, Point.z, Height))
                    {
                        Point.y = Height;
                        Normal  = Grounds[Ground].SampleNormal(Point.x, Point.z);
                        break;
                    }
                }
                Point.y += Shape.Offset;
                Out.Positions.Add(FVector3(WorldToLocal * FVector4(Point, 1.0f)));
                Out.Normals.Add(Math::Normalize(NormalToLocal * Normal));
                Out.UVs.Add(FVector2(Side, Sample.DistanceAlong / Math::Max(Shape.TextureLength, 0.01f)));
            }
        }

        Out.Indices.Reserve((Rows - 1) * Columns * 6);
        for (int32 Row = 0; Row + 1 < Rows; ++Row)
        {
            for (int32 Column = 0; Column < Columns; ++Column)
            {
                const uint32 Near = uint32(Row * Across + Column);
                const uint32 Far  = Near + uint32(Across);
                for (const uint32 Index : { Near, Near + 1u, Far, Near + 1u, Far + 1u, Far })
                {
                    Out.Indices.Add(Index);
                }
            }
        }
    }
}
