#pragma once

#include "World/Entity/Components/TerrainAreaComponent.h"
#include "World/Terrain/TerrainModifierLayer.h"

namespace Lumina
{
    // One terrain area resolved against one terrain.
    struct RUNTIME_API FTerrainAreaStroke : FTerrainModifierStroke
    {
        STerrainAreaComponent      Shape;
        // The closed outline in world space, for the Spline shape.
        TSpan<const FSplineSample> Outline;
        FVector3 Center   = FVector3(0.0f);
        // Unit directions of the entity's X and Z on the ground, and half the size along each.
        FVector2 AxisX    = FVector2(1.0f, 0.0f);
        FVector2 AxisZ    = FVector2(0.0f, 1.0f);
        FVector2 HalfSize = FVector2(0.0f);

        // Resolves the entity's placement against the grid, false when the area misses it.
        bool Place(const FMatrix4& LocalToWorld, const FTerrainModifierGrid& Grid);

        void Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>* Kept = nullptr) const override;
    };
}
