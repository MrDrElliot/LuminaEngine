#pragma once

#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "TerrainPaintRuleComponent.generated.h"

namespace Lumina
{
    // Which way the ground has to bend for a paint rule to apply.
    REFLECT()
    enum class ETerrainPaintRuleRelief : uint8
    {
        Any,

        // Gullies and the feet of slopes, where sediment gathers.
        Hollows,

        // Ridgelines and the lips of cliffs, where rock is exposed.
        Crests,
    };

    // Paints one layer across every terrain in the world wherever the finished ground fits, such as rock on steep faces or snow above a line.
    REFLECT(Component, Replicated, Category = "Terrain")
    struct RUNTIME_API STerrainPaintRuleComponent
    {
        GENERATED_BODY()

        PROPERTY(Editable, Category = "Terrain Paint Rule")
        bool bEnabled = true;

        // Later rules paint over earlier ones, and every rule paints after the landforms, areas and splines.
        PROPERTY(Editable, Category = "Terrain Paint Rule")
        int32 Priority = 0;

        // Terrain layer the rule paints.
        PROPERTY(Editable, Category = "Terrain Paint Rule", ClampMin = 0, ClampMax = 7)
        int32 Layer = 1;

        PROPERTY(Editable, Category = "Terrain Paint Rule", ClampMin = 0.0f, ClampMax = 1.0f)
        float Strength = 1.0f;

        // Steepness the ground has to fall inside.
        PROPERTY(Editable, Category = "Terrain Paint Rule|Slope", ClampMin = 0.0f, ClampMax = 90.0f, Units = "deg")
        float SlopeMin = 0.0f;

        PROPERTY(Editable, Category = "Terrain Paint Rule|Slope", ClampMin = 0.0f, ClampMax = 90.0f, Units = "deg")
        float SlopeMax = 90.0f;

        // Range of steepness over which the rule fades at each end.
        PROPERTY(Editable, Category = "Terrain Paint Rule|Slope", ClampMin = 0.1f, ClampMax = 45.0f, Units = "deg")
        float SlopeBlend = 8.0f;

        // World height the ground has to fall inside.
        PROPERTY(Editable, Category = "Terrain Paint Rule|Altitude", Units = "m")
        float AltitudeMin = -100000.0f;

        PROPERTY(Editable, Category = "Terrain Paint Rule|Altitude", Units = "m")
        float AltitudeMax = 100000.0f;

        // Height over which the rule fades at each end.
        PROPERTY(Editable, Category = "Terrain Paint Rule|Altitude", ClampMin = 0.01f, Units = "m")
        float AltitudeBlend = 10.0f;

        PROPERTY(Editable, Category = "Terrain Paint Rule|Relief")
        ETerrainPaintRuleRelief Relief = ETerrainPaintRuleRelief::Any;

        // How sharply the ground has to bend, where a larger value keeps only the tightest hollows or crests.
        PROPERTY(Editable, Category = "Terrain Paint Rule|Relief", ClampMin = 0.0f, ClampMax = 1.0f)
        float ReliefAmount = 0.2f;

        // Moves the altitude line up and down across the terrain, so a snow line or a tide mark is not ruled level.
        PROPERTY(Editable, Category = "Terrain Paint Rule|Breakup", ClampMin = 0.0f, Units = "m")
        float Breakup = 0.0f;

        PROPERTY(Editable, Category = "Terrain Paint Rule|Breakup", ClampMin = 0.25f, Units = "m")
        float BreakupScale = 40.0f;
    };
}
