#pragma once

#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "World/ECS/ComponentType.h"
#include "World/Entity/Components/SplineComponent.h"
#include "TerrainSplineComponent.generated.h"

namespace Lumina
{
    struct FPropertyChangedEvent;

    // How a terrain spline moves the ground under it.
    REFLECT()
    enum class ETerrainSplineHeight : uint8
    {
        // The ground meets the spline, raised or lowered as needed.
        Level,

        // The ground is only ever lowered to the spline, which cuts through hills and leaves valleys alone.
        Cut,

        // The ground is only ever raised to the spline, which builds a causeway and leaves hills alone.
        Fill,

        // The ground keeps its own shape and moves by Height Offset, so the spline's height is ignored.
        Offset,

        // Heights are left alone and the spline only paints.
        PaintOnly,
    };

    // The curve the ground follows from the bed's edge out to untouched terrain, in the order of ETerrainBrushFalloff.
    REFLECT()
    enum class ETerrainSplineFalloff : uint8
    {
        Smooth,
        Linear,
        Round,
        Sharp,
    };

    // A starting point for the settings below, which stay editable after one is picked.
    REFLECT()
    enum class ETerrainSplinePreset : uint8
    {
        Custom,
        Road,
        Path,
        River,
        Stream,
        Trench,
        Embankment,
        Ridge,
    };

    // Shapes and paints the terrain along the SSplineComponent on the same entity, and follows the spline as it is edited.
    REFLECT(Component, Replicated, Category = "Terrain")
    struct RUNTIME_API STerrainSplineComponent
    {
        GENERATED_BODY()

        using Requires = ECS::TRequires<SSplineComponent>;

        // Picking one fills in the settings below.
        PROPERTY(Editable, Category = "Terrain Spline")
        ETerrainSplinePreset Preset = ETerrainSplinePreset::Custom;

        PROPERTY(Editable, Category = "Terrain Spline")
        bool bEnabled = true;

        // Later splines shape the ground earlier ones left, so a road with a higher priority crosses a river cleanly.
        PROPERTY(Editable, Category = "Terrain Spline")
        int32 Priority = 0;

        PROPERTY(Editable, Category = "Terrain Spline|Shape")
        ETerrainSplineHeight HeightMode = ETerrainSplineHeight::Level;

        // Full width of the bed, scaled along the spline by each point's Scale X.
        PROPERTY(Editable, Category = "Terrain Spline|Shape", ClampMin = 0.0f, Units = "m")
        float Width = 8.0f;

        // Distance past each edge of the bed over which the ground eases back to the terrain, scaled by each point's Scale Z.
        PROPERTY(Editable, Category = "Terrain Spline|Shape", ClampMin = 0.0f, Units = "m")
        float Falloff = 6.0f;

        PROPERTY(Editable, Category = "Terrain Spline|Shape")
        ETerrainSplineFalloff FalloffShape = ETerrainSplineFalloff::Smooth;

        // Added to the spline's height, or to the ground itself in Offset mode.
        PROPERTY(Editable, Category = "Terrain Spline|Shape", Units = "m")
        float HeightOffset = 0.0f;

        // Extra depth along the centerline, easing to none at the bed's edge and scaled by each point's Scale Y, where a negative value crowns a road.
        PROPERTY(Editable, Category = "Terrain Spline|Shape", Units = "m")
        float ChannelDepth = 0.0f;

        // How far the ground moves toward its target, where 1 reaches it.
        PROPERTY(Editable, Category = "Terrain Spline|Shape", ClampMin = 0.0f, ClampMax = 1.0f)
        float Strength = 1.0f;

        // The bed never climbs along the spline, so water on it always has somewhere to run.
        PROPERTY(Editable, Category = "Terrain Spline|Shape")
        bool bDownhillOnly = false;

        // How far the edges wander in and out, which keeps a bank from reading as a ruled line.
        PROPERTY(Editable, Category = "Terrain Spline|Edge", ClampMin = 0.0f, Units = "m")
        float EdgeNoise = 0.0f;

        // Size of the features in that wander.
        PROPERTY(Editable, Category = "Terrain Spline|Edge", ClampMin = 0.25f, Units = "m")
        float EdgeNoiseScale = 12.0f;

        // Terrain layer painted across the bed, or -1 to paint none.
        PROPERTY(Editable, Category = "Terrain Spline|Paint", ClampMin = -1, ClampMax = 7)
        int32 BedLayer = -1;

        PROPERTY(Editable, Category = "Terrain Spline|Paint", ClampMin = 0.0f, ClampMax = 1.0f)
        float BedPaint = 1.0f;

        // Terrain layer painted over the falloff on each side, or -1 to paint none.
        PROPERTY(Editable, Category = "Terrain Spline|Paint", ClampMin = -1, ClampMax = 7)
        int32 BankLayer = -1;

        PROPERTY(Editable, Category = "Terrain Spline|Paint", ClampMin = 0.0f, ClampMax = 1.0f)
        float BankPaint = 1.0f;

        // Forest plants are kept off the bed.
        PROPERTY(Editable, Category = "Terrain Spline|Foliage")
        bool bClearFoliage = true;

        // How far past the bed's edges the forest stays clear.
        PROPERTY(Editable, Category = "Terrain Spline|Foliage", ClampMin = 0.0f, Units = "m")
        float FoliageMargin = 2.0f;

        // Overwrites the shape and edge settings with Preset's, leaving paint layers and priority alone.
        void ApplyPreset();

        #if USING(WITH_EDITOR)
        void PostEditChange(const FPropertyChangedEvent& Event);
        #endif
    };
}
