#pragma once

#include "World/Entity/Components/SplineComponent.h"
#include "World/Entity/Components/TerrainSplineComponent.h"
#include "World/Terrain/TerrainModifierLayer.h"

namespace Lumina
{
    namespace TerrainModifier
    {
        // Changes whenever SamplePath would give other samples.
        RUNTIME_API uint64 HashPath(const SSplineComponent& Spline, const FMatrix4& LocalToWorld, float Step);

        // World space samples about Step apart, however few points the spline has.
        RUNTIME_API void SamplePath(const SSplineComponent& Spline, const FMatrix4& LocalToWorld, float Step, TVector<FSplineSample>& Out);
    }

    // One terrain spline resolved against one terrain, with world space samples whose Scale carries width, depth and falloff.
    struct RUNTIME_API FTerrainSplineStroke : FTerrainModifierStroke
    {
        TSpan<const FSplineSample> Samples;
        STerrainSplineComponent    Shape;

        // The farthest from the centerline the stroke touches the ground.
        float Reach() const;
        // Fills the rect, priority and paint flag, false when the stroke misses the grid.
        bool ComputeRect(const FTerrainModifierGrid& Grid);

        void Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>* Kept = nullptr) const override;
    };
}
