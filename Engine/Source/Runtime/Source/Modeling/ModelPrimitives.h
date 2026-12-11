#pragma once

#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "PolyMesh.h"
#include "ModelPrimitives.generated.h"

namespace Lumina
{
    /** Primitive a parametric model shape is generated from. */
    REFLECT()
    enum class EModelShape : uint8
    {
        Box      = 0,
        Plane    = 1,
        Ramp     = 2,
        Stairs   = 3,
        Cylinder = 4,
        Cone     = 5,
        Sphere   = 6,
        Capsule  = 7,
        Torus    = 8,
        Arch     = 9,
        Pipe     = 10,
    };

    /** Where the entity origin sits inside the generated shape. */
    REFLECT()
    enum class EModelPivot : uint8
    {
        /** Bottom face, so the shape rests on whatever it was placed against. */
        Base   = 0,

        /** Middle of the bounding box. */
        Center = 1,
    };

    /** Parameters a parametric model shape is generated from. */
    REFLECT()
    struct RUNTIME_API SModelPrimitive
    {
        GENERATED_BODY()

        PROPERTY(Editable, Category = "Shape")
        EModelShape Shape = EModelShape::Box;

        /** Bounding size in meters before entity scale. Radial shapes read X and Z as diameters. */
        PROPERTY(Editable, Category = "Shape", Units = "m", ClampMin = 0.01f)
        FVector3 Size = FVector3(2.0f);

        PROPERTY(Editable, Category = "Shape")
        EModelPivot Pivot = EModelPivot::Base;

        /** Sides around the axis for Cylinder, Cone, Sphere, Capsule, Torus and Pipe. */
        PROPERTY(Editable, Category = "Shape|Tessellation", ClampMin = 3, ClampMax = 128)
        int32 RadialSegments = 16;

        /** Rings from pole to pole for Sphere, Capsule and Torus. Flat-sided shapes ignore it. */
        PROPERTY(Editable, Category = "Shape|Tessellation", ClampMin = 2, ClampMax = 128)
        int32 RingSegments = 8;

        /** Step count for Stairs, and segments along the sweep for Arch. */
        PROPERTY(Editable, Category = "Shape|Tessellation", ClampMin = 1, ClampMax = 128)
        int32 Steps = 8;

        /** Wall thickness for Pipe, band thickness for Arch, tube radius for Torus. */
        PROPERTY(Editable, Category = "Shape", Units = "m", ClampMin = 0.001f)
        float Thickness = 0.25f;
    };

    namespace ModelPrimitives
    {
        /** Generates the shape into Out, replacing whatever it held. Curved faces get UVs at UVScale meters per tile. */
        RUNTIME_API void Build(const SModelPrimitive& Primitive, float UVScale, SPolyMesh& Out);

        /** Covers every authored parameter, so it is the regenerate gate. */
        RUNTIME_API uint32 Hash(const SModelPrimitive& Primitive, float UVScale);

        /** Local-space box the generated shape occupies, pivot applied. */
        RUNTIME_API void GetLocalBounds(const SModelPrimitive& Primitive, FVector3& OutMin, FVector3& OutMax);

        /** Menu label for one shape. */
        RUNTIME_API const char* GetShapeName(EModelShape Shape);

        /** Number of entries in EModelShape, for iterating the palette. */
        inline constexpr int32 ShapeCount = (int32)EModelShape::Pipe + 1;
    }
}
