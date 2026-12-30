#pragma once

#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "TerrainErosionComponent.generated.h"

namespace Lumina
{
    // Wears the terrain inside a box with simulated rain, which cuts gullies into slopes and lays fans of sediment at their feet.
    REFLECT(Component, Replicated, Category = "Terrain")
    struct RUNTIME_API STerrainErosionComponent
    {
        GENERATED_BODY()

        PROPERTY(Editable, Category = "Terrain Erosion")
        bool bEnabled = true;

        // Erosion wears the ground that landforms, areas and splines of the same or a lower priority leave.
        PROPERTY(Editable, Category = "Terrain Erosion")
        int32 Priority = 0;

        // Extent along the entity's X and Z.
        PROPERTY(Editable, Category = "Terrain Erosion", ClampMin = 1.0f, Units = "m")
        FVector2 Size = FVector2(300.0f, 300.0f);

        // Distance in from the box's edge over which the wear eases in, so it meets untouched ground without a step.
        PROPERTY(Editable, Category = "Terrain Erosion", ClampMin = 0.0f, Units = "m")
        float Falloff = 40.0f;

        // How much of the simulated wear reaches the ground.
        PROPERTY(Editable, Category = "Terrain Erosion", ClampMin = 0.0f, ClampMax = 2.0f)
        float Strength = 1.0f;

        // Drops of rain per square meter, where more deepens and multiplies the gullies and takes longer to simulate.
        PROPERTY(Editable, Category = "Terrain Erosion|Rain", ClampMin = 0.0f, ClampMax = 8.0f)
        float Rain = 0.6f;

        // Steps a drop runs before it dries up, which sets how long a gully can get.
        PROPERTY(Editable, Category = "Terrain Erosion|Rain", ClampMin = 4, ClampMax = 200)
        int32 Lifetime = 48;

        // Width of the channel a drop cuts.
        PROPERTY(Editable, Category = "Terrain Erosion|Rain", ClampMin = 0.5f, Units = "m")
        float Radius = 3.0f;

        // How readily a drop keeps its heading over the slope under it, where more gives straighter, smoother channels.
        PROPERTY(Editable, Category = "Terrain Erosion|Rain", ClampMin = 0.0f, ClampMax = 0.95f)
        float Inertia = 0.05f;

        // How much soil running water can carry, where more cuts deeper before any is laid down.
        PROPERTY(Editable, Category = "Terrain Erosion|Soil", ClampMin = 0.1f, ClampMax = 16.0f)
        float Capacity = 4.0f;

        PROPERTY(Editable, Category = "Terrain Erosion|Soil", ClampMin = 0.0f, ClampMax = 1.0f)
        float ErosionRate = 0.3f;

        PROPERTY(Editable, Category = "Terrain Erosion|Soil", ClampMin = 0.0f, ClampMax = 1.0f)
        float DepositRate = 0.3f;

        PROPERTY(Editable, Category = "Terrain Erosion|Rain")
        int32 Seed = 1;

        // Terrain layer painted where sediment settles, or -1 to paint none.
        PROPERTY(Editable, Category = "Terrain Erosion|Paint", ClampMin = -1, ClampMax = 7)
        int32 SedimentLayer = -1;

        PROPERTY(Editable, Category = "Terrain Erosion|Paint", ClampMin = 0.0f, ClampMax = 1.0f)
        float SedimentPaint = 1.0f;
    };
}
