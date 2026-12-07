#pragma once

#include "Memory/SmartPtr.h"
#include "World/Entity/Components/TerrainErosionComponent.h"
#include "World/Terrain/TerrainModifierLayer.h"

namespace Lumina
{
    // What a simulation did to the ground, kept apart from it so it can be laid over whatever the ground has since become.
    struct FTerrainErosionField
    {
        // Sample rect the field covers, and how many terrain samples lie between its own.
        FIntVector2    Min  = FIntVector2(0);
        FIntVector2    Size = FIntVector2(0);
        int32          Step = 1;
        // Normalized height the wear added at each of the field's samples, negative where it cut.
        TVector<float> Delta;

        int32 Width() const  { return (Size.x - 1) / Step + 1; }
        int32 Height() const { return (Size.y - 1) / Step + 1; }
    };

    namespace TerrainErosion
    {
        // Rains on a grid of normalized heights whose cells are CellMeters wide, and leaves the change in Heights.
        RUNTIME_API void Simulate(const STerrainErosionComponent& Settings, int32 Width, int32 Height, float CellMeters, float MaxHeight, float AreaMeters, TVector<float>& Heights);
    }

    // One erosion box resolved against one terrain, laying a finished simulation's field into the ground.
    struct RUNTIME_API FTerrainErosionStroke : FTerrainModifierStroke
    {
        STerrainErosionComponent               Shape;
        TSharedPtr<const FTerrainErosionField> Field;

        FVector3 Center   = FVector3(0.0f);
        FVector2 AxisX    = FVector2(1.0f, 0.0f);
        FVector2 AxisZ    = FVector2(0.0f, 1.0f);
        FVector2 HalfSize = FVector2(0.0f);

        // Resolves the entity's placement against the grid, false when the box misses it.
        bool Place(const FMatrix4& LocalToWorld, const FTerrainModifierGrid& Grid);
        // The rect to simulate and the step that keeps it within what a simulation can afford.
        void SimulationRect(FIntVector2& OutMin, FIntVector2& OutSize, int32& OutStep) const;
        // 1 well inside the box, easing to 0 at its edge.
        float Mask(const FVector2& WorldXZ) const;

        void Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>* Kept = nullptr) const override;
    };
}
