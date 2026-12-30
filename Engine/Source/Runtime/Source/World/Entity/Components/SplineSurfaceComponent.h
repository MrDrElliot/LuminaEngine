#pragma once

#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "World/ECS/ComponentType.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/SplineComponent.h"
#include "SplineSurfaceComponent.generated.h"

namespace Lumina
{
    // Where a spline surface's height comes from.
    REFLECT()
    enum class ESplineSurfaceHeight : uint8
    {
        // Drapes over the terrain under it, which suits a road or a path.
        Ground,

        // Stays level across at the spline's own height, which suits a river's water or a bridge deck.
        Spline,
    };

    // Lays a ribbon of mesh along the SSplineComponent on the same entity, such as a road's asphalt or a river's water.
    REFLECT(Component, Replicated, Category = "Terrain")
    struct RUNTIME_API SSplineSurfaceComponent
    {
        GENERATED_BODY()

        using Requires = ECS::TRequires<SSplineComponent, SDynamicMeshComponent>;

        PROPERTY(Editable, Category = "Spline Surface")
        bool bEnabled = true;

        // Drawn across the ribbon, with U running from one edge to the other and V along it.
        PROPERTY(Editable, Category = "Spline Surface")
        TStrongObjectPtr<CMaterialInterface> Material;

        PROPERTY(Editable, Category = "Spline Surface")
        ESplineSurfaceHeight HeightMode = ESplineSurfaceHeight::Ground;

        // Full width, scaled along the spline by each point's Scale X, where 0 takes the width of a terrain spline on the same entity.
        PROPERTY(Editable, Category = "Spline Surface", ClampMin = 0.0f, Units = "m")
        float Width = 0.0f;

        // Raises the ribbon off what it follows, which keeps a road from fighting the ground it lies on and sets a river's water level.
        PROPERTY(Editable, Category = "Spline Surface", Units = "m")
        float Offset = 0.15f;

        // A level surface never climbs along the spline, as water cannot.
        PROPERTY(Editable, Category = "Spline Surface")
        bool bNeverClimbs = false;

        // Distance between the rows of vertices along the spline.
        PROPERTY(Editable, Category = "Spline Surface|Mesh", ClampMin = 0.25f, Units = "m")
        float RowSpacing = 2.0f;

        // Quads across the ribbon, where more lets a draped surface follow a crowned or rutted bed.
        PROPERTY(Editable, Category = "Spline Surface|Mesh", ClampMin = 1, ClampMax = 32)
        int32 Columns = 4;

        // Distance along the spline that one repeat of the material covers.
        PROPERTY(Editable, Category = "Spline Surface|Mesh", ClampMin = 0.01f, Units = "m")
        float TextureLength = 8.0f;

        // What the ribbon was last built from, with the ground counted apart since it must settle first. Transient, never serialized.
        uint64 BuiltShape   = 0;
        uint64 BuiltGround  = 0;
        uint64 SeenGround   = 0;
        uint32 GroundFrames = 0;
        bool   bBuilt       = false;
    };
}
