#pragma once

#include "World/Entity/Components/TerrainLandformComponent.h"
#include "World/Terrain/TerrainHeightImage.h"
#include "World/Terrain/TerrainModifierLayer.h"

namespace Lumina
{
    // One landform resolved against one terrain.
    struct RUNTIME_API FTerrainLandformStroke : FTerrainModifierStroke
    {
        STerrainLandformComponent Shape;
        // World space samples the landform runs along, whose Scale X scales the radius and Scale Y the height, or empty for one that stands alone.
        TSpan<const FSplineSample> Path;
        // Replaces the generated shape when set.
        const FTerrainHeightImage* Stamp = nullptr;
        // The landform's origin, whose height is the level Raise and Lower build from.
        FVector3 Center      = FVector3(0.0f);
        // Rows of the matrix taking a world space XZ offset from Center into the landform's own meters.
        FVector2 ToLocalX    = FVector2(1.0f, 0.0f);
        FVector2 ToLocalZ    = FVector2(0.0f, 1.0f);
        float    HeightScale = 1.0f;
        // The farthest from Center the landform touches the ground.
        float    Reach       = 0.0f;

        // Resolves the entity's placement against the grid, where yaw turns the footprint, scale X and Z stretch it and scale Y scales the relief.
        bool Place(const FMatrix4& LocalToWorld, const FTerrainModifierGrid& Grid);

        struct FRelief
        {
            // Meters above or below the ground the landform stands on.
            float Height = 0.0f;
            // 0 at the foot and outside it, easing to 1 a short way in.
            float Edge   = 0.0f;
        };
        // Relief at a point of the landform's noise, R of the way from the summit to the foot, with StampLevel standing in for the generated shape.
        FRelief Evaluate(const FVector2& NoisePoint, float R, float Scale, const float* StampLevel = nullptr) const;

        void Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>* Kept = nullptr) const override;
    };
}
