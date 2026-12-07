#pragma once

#include "World/Entity/Components/TerrainPaintRuleComponent.h"
#include "World/Terrain/TerrainModifierLayer.h"

namespace Lumina
{
    // One paint rule resolved against one terrain, all of which it covers.
    struct RUNTIME_API FTerrainPaintRuleStroke : FTerrainModifierStroke
    {
        STerrainPaintRuleComponent Rule;

        // Covers the whole grid, false when the terrain has no such layer.
        bool Place(const FTerrainModifierGrid& Grid);

        void Apply(const FTerrainModifierGrid&, const FIntVector2&, const FIntVector2&, float*, uint64*, TVector<uint8>*) const override {}
        void ApplySurface(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, const float* Bordered, uint64* Weights) const override;
    };
}
