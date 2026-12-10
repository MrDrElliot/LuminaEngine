#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Core/Math/Quat/Quat.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "DebugDrawTypes.generated.h"

namespace Lumina
{
    REFLECT()
    enum class EDebugFillMode : uint8
    {
        Translucent,
        Opaque,
        XRay,
    };

    // What DrawEntity and the debug visualizer component show for one entity.
    REFLECT(BitMask)
    enum class EDebugEntityParts : uint8
    {
        None      = 0,
        Axes      = BIT(0),
        Name      = BIT(1),
        Bounds    = BIT(2),
        Velocity  = BIT(3),
        Hierarchy = BIT(4),
        Trail     = BIT(5),
    };

    ENUM_CLASS_FLAGS(EDebugEntityParts);

    REFLECT()
    struct RUNTIME_API SDebugDrawVertex
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FVector3 Position;

        PROPERTY(Hidden)
        FVector4 Color;
    };

    // Which shape an SDebugShape describes.
    REFLECT()
    enum class EDebugShape : uint8
    {
        Line,
        Box,
        Sphere,
        Circle,
        Arc,
        Cylinder,
        Cone,
        Capsule,
        Arrow,
        Point,
        Axes,
        SolidBox,
        SolidSphere,
        SolidCylinder,
        SolidCone,
        SolidCapsule,
        SolidCircle,
        SolidArc,
        SolidArrow,
    };

    // One shape in a batch handed to DrawShapes, which draws them all for the cost of one call.
    REFLECT()
    struct RUNTIME_API SDebugShape
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        EDebugShape Shape = EDebugShape::Line;

        PROPERTY(Editable)
        EDebugFillMode FillMode = EDebugFillMode::Translucent;

        PROPERTY(Editable)
        bool bDepthTest = true;

        // Center, start or apex.
        PROPERTY(Editable)
        FVector3 Position = FVector3(0.0f);

        // The end of a line, arrow, cylinder or capsule, a cone's direction, a circle's normal, or a box's half extents.
        PROPERTY(Editable)
        FVector3 Vector = FVector3(0.0f);

        PROPERTY(Editable)
        FQuat Rotation = FQuat(1.0f, 0.0f, 0.0f, 0.0f);

        PROPERTY(Editable)
        FVector4 Color = FVector4(1.0f);

        // Radius, point size, axis length, or a cone's length.
        PROPERTY(Editable)
        float Size = 0.0f;

        // A cone's half angle or an arc's start, in radians.
        PROPERTY(Editable)
        float Angle = 0.0f;

        // How far an arc sweeps, in radians.
        PROPERTY(Editable)
        float Sweep = 0.0f;

        PROPERTY(Editable)
        float HeadSize = 0.2f;

        PROPERTY(Editable)
        float Thickness = 1.0f;

        PROPERTY(Editable)
        float Duration = 0.0f;
    };
}
