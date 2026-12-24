#pragma once

#include "Containers/Span.h"
#include "Containers/String.h"
#include "Core/Math/Matrix/Matrix.h"
#include "Core/Math/Quat/Quat.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "DebugDrawTypes.h"
#include "World/ECS/Entity.h"
#include "World/Scene/RenderScene/SceneViewSettings.h"

namespace Lumina
{
    class CWorld;
    class FDebugDrawRenderer;
    struct FSimpleElementVertex;
    struct SAABB;

    // What DrawEntityView needs to know about one entity, gathered by whoever already holds its components.
    struct FDebugEntityView
    {
        FVector3              Location = FVector3(0.0f);
        FQuat                 Rotation = FQuat(1.0f, 0.0f, 0.0f, 0.0f);
        FMatrix4              Matrix   = FMatrix4(1.0f);
        const SAABB*          LocalBounds = nullptr;
        const FVector3*       Velocity    = nullptr;
        FStringView           Name;
        TSpan<const FVector3> Children;
        TSpan<const FVector3> Trail;
    };

    // The debug drawing a world hands out as World.Debug, safe from any thread. Thickness is in pixels, and a Duration of 0 draws one frame.
    struct RUNTIME_API FWorldDebugInterface
    {
        CWorld*       World = nullptr;
        ESceneOverlay Overlay = ESceneOverlay::World;

        // Where draws land this frame, or null when nothing would draw, for producers that write many instances at once.
        NODISCARD FDebugDrawRenderer* GetRenderer() const;

        //~ Lines and wire shapes, each drawn by the GPU from one instance.

        void DrawLine(const FVector3& Start, const FVector3& End, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawLines(TSpan<const FVector3> Pairs, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawPolyline(TSpan<const FVector3> Points, const FVector4& Color, bool bClosed = false, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawBox(const FVector3& Center, const FVector3& HalfExtents, const FQuat& Rotation, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawBox(const SAABB& Bounds, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawBoxCorners(const FVector3& Center, const FVector3& HalfExtents, const FQuat& Rotation, const FVector4& Color, float CornerFraction = 0.25f, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawSphere(const FVector3& Center, float Radius, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawCircle(const FVector3& Center, const FVector3& Normal, float Radius, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawArc(const FVector3& Center, const FVector3& Normal, float Radius, float StartAngle, float SweepAngle, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawCylinder(const FVector3& Start, const FVector3& End, float Radius, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawCone(const FVector3& Apex, const FVector3& Direction, float AngleRadians, float Length, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawCapsule(const FVector3& Start, const FVector3& End, float Radius, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawArrow(const FVector3& Start, const FVector3& Direction, float Length, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f, float HeadSize = 0.2f);
        void DrawArrowBetween(const FVector3& Start, const FVector3& End, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f, float HeadSize = 0.2f);
        void DrawPoint(const FVector3& Position, float Size, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawAxes(const FVector3& Origin, const FQuat& Rotation, float Length, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);
        void DrawFrustum(const FMatrix4& ViewProjection, float NearDepth, float FarDepth, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);

        // CellCount cells across each side, lying in the plane whose up is Rotation's Y.
        void DrawGrid(const FVector3& Center, const FQuat& Rotation, float CellSize, int32 CellCount, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);

        // A square of HalfSize around Point facing Normal, with an arrow along the normal.
        void DrawPlane(const FVector3& Point, const FVector3& Normal, float HalfSize, const FVector4& Color, float Thickness = 1.0f, bool bDepthTest = true, float Duration = 0.0f);

        // Each shape as its own Draw call would draw it, for scripts that build many at once.
        void DrawShapes(TSpan<const SDebugShape> Shapes);

        //~ Solid shapes, lit from the eye so their form reads.

        void DrawSolidTriangle(const FVector3& A, const FVector3& B, const FVector3& C, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidQuad(const FVector3& A, const FVector3& B, const FVector3& C, const FVector3& D, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidTriangles(TSpan<const SDebugDrawVertex> Vertices, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidTriangles(TSpan<const FSimpleElementVertex> Vertices, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidBox(const FVector3& Center, const FVector3& HalfExtents, const FQuat& Rotation, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidSphere(const FVector3& Center, float Radius, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidCylinder(const FVector3& Start, const FVector3& End, float Radius, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidCone(const FVector3& Apex, const FVector3& Direction, float AngleRadians, float Length, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidCapsule(const FVector3& Start, const FVector3& End, float Radius, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidCircle(const FVector3& Center, const FVector3& Normal, float Radius, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidArc(const FVector3& Center, const FVector3& Normal, float Radius, float StartAngle, float SweepAngle, const FVector4& Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);
        void DrawSolidArrow(const FVector3& Start, const FVector3& Direction, float Length, const FVector4& Color, float HeadSize = 0.2f, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        //~ Text.

        // Stacked in the view's top left corner.
        void DrawText(FStringView Text, const FVector4& Color = FVector4(1.0f), float Duration = 0.0f);

        // Centered on where Location lands on screen, over the scene, shrinking with distance; Scale multiplies its size.
        void DrawWorldText(FStringView Text, const FVector3& Location, const FVector4& Color = FVector4(1.0f), float Scale = 1.0f, bool bBackground = false, float Duration = 0.0f);

        //~ Gameplay views.

        // An arrow covering one second of travel, labeled with the speed in meters per second.
        void DrawVelocity(const FVector3& Position, const FVector3& Velocity, const FVector4& Color, bool bLabel = true, float Thickness = 2.0f, bool bDepthTest = false, float Duration = 0.0f);

        // Whatever Parts asks for that the entity has, from its transform, name, mesh bounds, velocity and children.
        void DrawEntity(ECS::FEntity Entity, EDebugEntityParts Parts = EDebugEntityParts::Axes | EDebugEntityParts::Name, const FVector4& Color = FVector4(1.0f), float Duration = 0.0f);

        // The drawing half of DrawEntity, for systems that already hold the components and must not touch the registry.
        void DrawEntityView(const FDebugEntityView& View, EDebugEntityParts Parts, const FVector4& Color = FVector4(1.0f), float Duration = 0.0f);

        void DrawBillboard(int32 ResourceID, const FVector3& Location, float Scale);
    };
}
