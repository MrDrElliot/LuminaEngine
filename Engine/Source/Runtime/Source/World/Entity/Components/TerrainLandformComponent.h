#pragma once

#include "Containers/String.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "World/ECS/ComponentType.h"
#include "World/Entity/Components/TransformComponent.h"
#include "TerrainLandformComponent.generated.h"

namespace Lumina
{
    struct FPropertyChangedEvent;

    // How a landform's relief meets the ground already there.
    REFLECT()
    enum class ETerrainLandformBlend : uint8
    {
        // The relief rides on the ground, which keeps its own shape underneath.
        Add,

        // The landform stands on its entity's height and the ground is only ever raised to it.
        Raise,

        // The landform hangs from its entity's height and the ground is only ever lowered to it.
        Lower,
    };

    // A starting point for the settings below, which stay editable after one is picked.
    REFLECT()
    enum class ETerrainLandformPreset : uint8
    {
        Custom,
        Mountain,
        AlpinePeak,
        Hill,
        Mesa,
        Volcano,
        Crater,
        Basin,
        Dunes,
        Badlands,
    };

    // Raises a mountain, mesa or crater where its entity stands, or along the SSplineComponent on the same entity as a range or a canyon.
    REFLECT(Component, Replicated, Category = "Terrain")
    struct RUNTIME_API STerrainLandformComponent
    {
        GENERATED_BODY()

        using Requires = ECS::TRequires<STransformComponent>;

        // Picking one fills in the shape and detail settings below.
        PROPERTY(Editable, Category = "Terrain Landform")
        ETerrainLandformPreset Preset = ETerrainLandformPreset::Custom;

        PROPERTY(Editable, Category = "Terrain Landform")
        bool bEnabled = true;

        // Later modifiers shape the ground earlier ones left, and at one priority landforms go before splines.
        PROPERTY(Editable, Category = "Terrain Landform")
        int32 Priority = 0;

        PROPERTY(Editable, Category = "Terrain Landform|Shape")
        ETerrainLandformBlend Blend = ETerrainLandformBlend::Add;

        // Distance from the entity to the foot, stretched by the entity's scale X and Z and turned by its yaw.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", ClampMin = 1.0f, Units = "m")
        float Radius = 200.0f;

        // Relief at the summit before detail, scaled by the entity's scale Y, where a negative value digs.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", Units = "m")
        float Height = 120.0f;

        // 1 is a straight slope, more hollows the flanks toward a pointed summit and less swells them.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", ClampMin = 0.1f, ClampMax = 8.0f)
        float Sharpness = 1.5f;

        // Eases the foot and the summit, where 0 leaves the slope as Sharpness draws it.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", ClampMin = 0.0f, ClampMax = 1.0f)
        float Roundness = 0.3f;

        // Share of the radius taken by a flat top, which makes a mesa or a plateau.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", ClampMin = 0.0f, ClampMax = 0.95f)
        float TopSize = 0.0f;

        // Share of the radius taken by a bowl sunk into the summit.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", ClampMin = 0.0f, ClampMax = 1.0f)
        float CraterSize = 0.0f;

        // A heightmap image whose red channel replaces the generated shape, laid over a square of side twice Radius.
        PROPERTY(Editable, Category = "Terrain Landform|Shape")
        FString StampFile;

        // Depth of that bowl as a share of Height.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", ClampMin = 0.0f)
        float CraterDepth = 0.0f;

        // How far the foot wanders in and out, which keeps the footprint from reading as an ellipse.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", ClampMin = 0.0f, ClampMax = 0.9f)
        float Irregularity = 0.25f;

        // How far the relief moves toward its target, where 1 reaches it.
        PROPERTY(Editable, Category = "Terrain Landform|Shape", ClampMin = 0.0f, ClampMax = 1.0f)
        float Strength = 1.0f;

        // Share of the relief given over to ridges and gullies, where 0 leaves the smooth shape.
        PROPERTY(Editable, Category = "Terrain Landform|Detail", ClampMin = 0.0f, ClampMax = 1.0f)
        float Ruggedness = 0.5f;

        // Size of the largest ridges.
        PROPERTY(Editable, Category = "Terrain Landform|Detail", ClampMin = 1.0f, Units = "m")
        float FeatureSize = 90.0f;

        // Each one adds ridges half the size of the last.
        PROPERTY(Editable, Category = "Terrain Landform|Detail", ClampMin = 1, ClampMax = 8)
        int32 Octaves = 6;

        // 0 is soft rolling ground and 1 is knife edged ridgelines.
        PROPERTY(Editable, Category = "Terrain Landform|Detail", ClampMin = 0.0f, ClampMax = 1.0f)
        float Ridged = 0.8f;

        // Smooths detail off steep flanks and keeps it on gentle ones, the way water wears a slope.
        PROPERTY(Editable, Category = "Terrain Landform|Detail", ClampMin = 0.0f, ClampMax = 1.0f)
        float Erosion = 0.5f;

        // How far ridges are bent out of line, which reads as winding valleys.
        PROPERTY(Editable, Category = "Terrain Landform|Detail", ClampMin = 0.0f, Units = "m")
        float Warp = 25.0f;

        // Steps the relief into this many benches, or 0 for none.
        PROPERTY(Editable, Category = "Terrain Landform|Detail", ClampMin = 0, ClampMax = 64)
        int32 Terraces = 0;

        // 0 barely marks the benches and 1 cuts them as cliffs.
        PROPERTY(Editable, Category = "Terrain Landform|Detail", ClampMin = 0.0f, ClampMax = 1.0f)
        float TerraceSharpness = 0.6f;

        // A different value gives a different mountain of the same character.
        PROPERTY(Editable, Category = "Terrain Landform|Detail")
        int32 Seed = 0;

        // Terrain layer painted across the whole footprint, or -1 to paint none.
        PROPERTY(Editable, Category = "Terrain Landform|Paint", ClampMin = -1, ClampMax = 7)
        int32 BaseLayer = -1;

        // Terrain layer painted on the heights, such as snow, or -1 to paint none.
        PROPERTY(Editable, Category = "Terrain Landform|Paint", ClampMin = -1, ClampMax = 7)
        int32 PeakLayer = -1;

        // Share of Height above which the peak layer starts.
        PROPERTY(Editable, Category = "Terrain Landform|Paint", ClampMin = 0.0f, ClampMax = 1.0f)
        float PeakStart = 0.6f;

        // Share of Height over which the peak layer fades in.
        PROPERTY(Editable, Category = "Terrain Landform|Paint", ClampMin = 0.01f, ClampMax = 1.0f)
        float PeakBlend = 0.12f;

        // Terrain layer painted on steep ground, such as rock, over the other two, or -1 to paint none.
        PROPERTY(Editable, Category = "Terrain Landform|Paint", ClampMin = -1, ClampMax = 7)
        int32 SlopeLayer = -1;

        // Steepness at which the slope layer starts.
        PROPERTY(Editable, Category = "Terrain Landform|Paint", ClampMin = 0.0f, ClampMax = 89.0f, Units = "deg")
        float SlopeStart = 32.0f;

        // Range of steepness over which the slope layer fades in.
        PROPERTY(Editable, Category = "Terrain Landform|Paint", ClampMin = 0.5f, ClampMax = 60.0f, Units = "deg")
        float SlopeBlend = 10.0f;

        // Overwrites the shape and detail settings with Preset's, leaving blend, paint, priority and seed alone.
        void ApplyPreset();

        #if USING(WITH_EDITOR)
        void PostEditChange(const FPropertyChangedEvent& Event);
        #endif
    };
}
