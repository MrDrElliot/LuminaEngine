#pragma once

#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/AssetTypes/Textures/RuntimeVirtualTexture.h"
#include "Assets/Asset.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "GrassType.generated.h"

namespace Lumina
{
    /**
     * One procedurally scattered grass species, referenced by a terrain material's GrassOutput node.
     * Unlike SFoliageType, nothing here is painted: the terrain layer the node binds it to decides where
     * it grows, and the scatter is regenerated per chunk rather than serialized.
     */
    REFLECT()
    class RUNTIME_API CGrassType : public CAsset
    {
        GENERATED_BODY()

    public:

        /** Mesh instanced for every blade/clump. */
        PROPERTY(Editable, Category = "Grass")
        TStrongObjectPtr<CStaticMesh> Mesh;

        /** Instances per square metre where the bound layer's weight is 1. */
        PROPERTY(Editable, Category = "Scatter", ClampMin = 0.0001f, NoDrag, Delta = 0.01f)
        float Density = 2.0f;

        /** Layer weight below which nothing is placed, so a faint blend does not sprout single blades. */
        PROPERTY(Editable, Category = "Scatter", ClampMin = 0.0f, ClampMax = 1.0f)
        float MinWeight = 0.25f;

        PROPERTY(Editable, Category = "Scatter", ClampMin = 0.001f)
        float ScaleMin = 0.85f;

        PROPERTY(Editable, Category = "Scatter", ClampMin = 0.001f)
        float ScaleMax = 1.25f;

        /** Offset along the surface normal, to sink instances into the ground. */
        PROPERTY(Editable, Category = "Scatter")
        float ZOffset = 0.0f;

        /** 0 = keep upright, 1 = fully align the up-axis to the terrain normal. */
        PROPERTY(Editable, Category = "Scatter", ClampMin = 0.0f, ClampMax = 1.0f)
        float AlignToNormal = 0.3f;

        PROPERTY(Editable, Category = "Scatter")
        bool bRandomYaw = true;

        /** Terrain slope above which nothing grows, in degrees. 90 places on any slope. */
        PROPERTY(Editable, Category = "Scatter", ClampMin = 0.0f, ClampMax = 90.0f)
        float MaxSlopeDegrees = 45.0f;

        // Scatter radius around the camera, bounded only by a 2048-cell grid and the terrain's per-species instance budget.
        PROPERTY(Editable, Category = "Rendering", ClampMin = 1.0f, NoDrag, Delta = 1.0f, Units = "m")
        float CullDistance = 60.0f;

        // Past this, blades thin with the square of distance, so far grass costs little. Zero keeps full density everywhere.
        PROPERTY(Editable, Category = "Rendering", ClampMin = 0.0f, Units = "m")
        float FullDensityDistance = 0.0f;

        // How much the blades that thinning leaves widen to cover for the rest. Suits fine blades, while a clump or a bush shows it as shrinking on the way in, so give those little or none.
        PROPERTY(Editable, Category = "Rendering", ClampMin = 0.0f, ClampMax = 1.0f)
        float ThinnedWidening = 1.0f;

        // Blades shade with the terrain normal by this distance, so subpixel blades stop sparkling and the far field matches the ground. Zero keeps blade normals.
        PROPERTY(Editable, Category = "Shading", ClampMin = 0.0f, Units = "m")
        float TerrainNormalDistance = 30.0f;

        // Ambient occlusion at the root, fading linearly to none at the tip of the mesh bounds.
        PROPERTY(Editable, Category = "Shading", ClampMin = 0.0f, ClampMax = 1.0f)
        float RootDarkening = 0.5f;

        // Blades shrink where this virtual texture's MaskChannel is high and vanish where it reaches one over MaskStrength, such as along a trail.
        PROPERTY(Editable, Category = "Mask")
        TStrongObjectPtr<CRuntimeVirtualTexture> DensityMask;

        PROPERTY(Editable, Category = "Mask", ClampMin = 0, ClampMax = 3)
        int32 MaskChannel = 0;

        PROPERTY(Editable, Category = "Mask", ClampMin = 0.0f)
        float MaskStrength = 1.0f;

        PROPERTY(Editable, Category = "Rendering")
        bool bCastShadow = false;

        PROPERTY(Editable, Category = "Rendering")
        bool bReceiveShadow = true;

        // Off by default, since blades are thinner than a pixel and the screen-space march reads them as flicker.
        PROPERTY(Editable, Category = "Rendering")
        bool bContactShadows = false;

        /** Deterministic per-type seed, so two types on one layer do not land on identical points. */
        PROPERTY(Editable, Category = "Scatter")
        uint32 Seed = 0;
    };
}
