#pragma once

#include <cmath>

#include "Containers/HashTable.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Math/Math.h"

namespace Lumina
{
    // Finds the nearest of a fixed set of points within one distance, which is also how wide its cells are. Points must outlive it.
    class FPointGrid
    {
    public:

        static constexpr uint32 kNoPoint = ~0u;

        FPointGrid(TSpan<const FVector3> InPoints, float InReach)
            : Points(InPoints)
            , Reach(InReach)
        {
            for (uint32 Point = 0; Point < static_cast<uint32>(Points.Num()); ++Point)
            {
                Cells.FindOrAdd(HashCell(CellOf(Points[Point]))).Add(Point);
            }
        }

        // Safe from any thread.
        NODISCARD uint32 FindNearest(const FVector3& At) const
        {
            const FCell Center = CellOf(At);
            uint32 Found   = kNoPoint;
            float  Nearest = Reach;
            for (int32 i = 0; i < 27; ++i)
            {
                const TVector<uint32>* Cell = Cells.Find(HashCell({ Center.X + i % 3 - 1, Center.Y + i / 3 % 3 - 1, Center.Z + i / 9 - 1 }));
                for (int32 c = 0; Cell != nullptr && c < Cell->Num(); ++c)
                {
                    const float Distance = Math::Length(Points[(*Cell)[c]] - At);
                    if (Distance < Nearest)
                    {
                        Nearest = Distance;
                        Found   = (*Cell)[c];
                    }
                }
            }
            return Found;
        }

    private:

        struct FCell
        {
            int32 X, Y, Z;
        };

        FCell CellOf(const FVector3& At) const
        {
            return { static_cast<int32>(std::floor(At.x / Reach)), static_cast<int32>(std::floor(At.y / Reach)), static_cast<int32>(std::floor(At.z / Reach)) };
        }

        static uint64 HashCell(const FCell& Cell) { return Hash::GetHash64(&Cell, sizeof(Cell)); }

        TSpan<const FVector3>             Points;
        float                             Reach;
        THashMap<uint64, TVector<uint32>> Cells;
    };
}
