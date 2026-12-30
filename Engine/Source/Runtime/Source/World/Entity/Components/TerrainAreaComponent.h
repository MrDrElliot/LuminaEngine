#pragma once

#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "World/ECS/ComponentType.h"
#include "World/Entity/Components/TerrainSplineComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "TerrainAreaComponent.generated.h"

namespace Lumina
{
    // The outline of a terrain area.
    REFLECT()
    enum class ETerrainAreaShape : uint8
    {
        Box,
        Ellipse,

        // The closed outline of the SSplineComponent on the same entity, for a lake bed or a yard of any shape.
        Spline,
    };

    // Levels, ramps or paints a patch of terrain where its entity stands, for building pads, plateaus, airstrips and lake beds.
    REFLECT(Component, Replicated, Category = "Terrain")
    struct RUNTIME_API STerrainAreaComponent
    {
        GENERATED_BODY()

        using Requires = ECS::TRequires<STransformComponent>;

        PROPERTY(Editable, Category = "Terrain Area")
        bool bEnabled = true;

        // Later modifiers shape the ground earlier ones left, and at one priority areas go after landforms and before splines.
        PROPERTY(Editable, Category = "Terrain Area")
        int32 Priority = 0;

        PROPERTY(Editable, Category = "Terrain Area|Shape")
        ETerrainAreaShape Shape = ETerrainAreaShape::Box;

        // Full size of a box or an ellipse along the entity's X and Z, stretched by its scale and turned by its yaw.
        PROPERTY(Editable, Category = "Terrain Area|Shape", ClampMin = 0.0f, Units = "m")
        FVector2 Size = FVector2(40.0f, 40.0f);

        // The ground meets the entity's height, or is only cut down or filled up to it, or keeps its shape and moves by Height Offset.
        PROPERTY(Editable, Category = "Terrain Area|Shape")
        ETerrainSplineHeight HeightMode = ETerrainSplineHeight::Level;

        PROPERTY(Editable, Category = "Terrain Area|Shape", Units = "m")
        float HeightOffset = 0.0f;

        // Tilts the surface along the entity's Z into a ramp, rising toward positive Z.
        PROPERTY(Editable, Category = "Terrain Area|Shape", ClampMin = -60.0f, ClampMax = 60.0f, Units = "deg")
        float Slope = 0.0f;

        // Distance past the outline over which the ground eases back to the terrain.
        PROPERTY(Editable, Category = "Terrain Area|Shape", ClampMin = 0.0f, Units = "m")
        float Falloff = 12.0f;

        PROPERTY(Editable, Category = "Terrain Area|Shape")
        ETerrainSplineFalloff FalloffShape = ETerrainSplineFalloff::Smooth;

        // How far the ground moves toward its target, where 1 reaches it.
        PROPERTY(Editable, Category = "Terrain Area|Shape", ClampMin = 0.0f, ClampMax = 1.0f)
        float Strength = 1.0f;

        // How far the outline wanders in and out.
        PROPERTY(Editable, Category = "Terrain Area|Edge", ClampMin = 0.0f, Units = "m")
        float EdgeNoise = 0.0f;

        PROPERTY(Editable, Category = "Terrain Area|Edge", ClampMin = 0.25f, Units = "m")
        float EdgeNoiseScale = 12.0f;

        // Terrain layer painted across the area and fading over its falloff, or -1 to paint none.
        PROPERTY(Editable, Category = "Terrain Area|Paint", ClampMin = -1, ClampMax = 7)
        int32 PaintLayer = -1;

        PROPERTY(Editable, Category = "Terrain Area|Paint", ClampMin = 0.0f, ClampMax = 1.0f)
        float PaintAmount = 1.0f;

        // Forest plants are kept out of the area.
        PROPERTY(Editable, Category = "Terrain Area|Foliage")
        bool bClearFoliage = true;

        // How far past the area's edge the forest stays clear.
        PROPERTY(Editable, Category = "Terrain Area|Foliage", ClampMin = 0.0f, Units = "m")
        float FoliageMargin = 1.0f;
    };
}
