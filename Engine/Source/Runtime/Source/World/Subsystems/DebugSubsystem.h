#pragma once

#include "Containers/String.h"
#include "Containers/Span.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Math/Quat/Quat.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "World/DebugDrawTypes.h"
#include "World/ECS/Entity.h"
#include "World/Scene/RenderScene/SceneViewSettings.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "DebugSubsystem.generated.h"

namespace Lumina
{
    struct FWorldDebugInterface;

    // The world's debug drawing for scripts, where a Duration at or below zero draws for one frame, and its debug windows.
    REFLECT()
    class RUNTIME_API CDebugSubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        FUNCTION()
        void DrawLine(FVector3 Start, FVector3 End, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawBox(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawBoxCorners(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, FVector4 Color, float CornerFraction = 0.25f, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawSphere(FVector3 Center, float Radius, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawCircle(FVector3 Center, FVector3 Normal, float Radius, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawArc(FVector3 Center, FVector3 Normal, float Radius, float StartAngle, float SweepAngle, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawCylinder(FVector3 Start, FVector3 End, float Radius, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawCone(FVector3 Apex, FVector3 Direction, float AngleRadians, float Length, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawCapsule(FVector3 Start, FVector3 End, float Radius, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawArrow(FVector3 Start, FVector3 Direction, float Length, FVector4 Color, float HeadSize = 0.2f, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawArrowBetween(FVector3 Start, FVector3 End, FVector4 Color, float HeadSize = 0.2f, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawPoint(FVector3 Position, float Size, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        FUNCTION()
        void DrawAxes(FVector3 Origin, FQuat Rotation, float Length, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        // CellCount cells across each side, lying in the plane whose up is Rotation's Y.
        FUNCTION()
        void DrawGrid(FVector3 Center, FQuat Rotation, float CellSize, int32 CellCount, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        // A square of HalfSize around Point facing Normal, with an arrow along the normal.
        FUNCTION()
        void DrawPlane(FVector3 Point, FVector3 Normal, float HalfSize, FVector4 Color, float Thickness = 1.0f, float Duration = 0.0f, bool bDepthTest = true);

        // An arrow covering one second of travel, labeled with the speed in meters per second.
        FUNCTION()
        void DrawVelocity(FVector3 Position, FVector3 Velocity, FVector4 Color, bool bLabel = true, float Thickness = 2.0f, float Duration = 0.0f, bool bDepthTest = false);

        // Whatever Parts asks for that the entity has, from its transform, name, mesh bounds, velocity and children.
        FUNCTION()
        void DrawEntity(ECS::FEntity Entity, EDebugEntityParts Parts, FVector4 Color, float Duration = 0.0f);

        // Every shape in one call, which is what makes thousands of script draws a frame cheap.
        FUNCTION()
        void DrawShapes(const SDebugShape* Shapes, int32 Count);

        FUNCTION()
        void DrawSolidTriangles(const SDebugDrawVertex* Vertices, int32 Count, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidTriangle(FVector3 A, FVector3 B, FVector3 C, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidQuad(FVector3 A, FVector3 B, FVector3 C, FVector3 D, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidBox(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidSphere(FVector3 Center, float Radius, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidCylinder(FVector3 Start, FVector3 End, float Radius, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidCone(FVector3 Apex, FVector3 Direction, float AngleRadians, float Length, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidCapsule(FVector3 Start, FVector3 End, float Radius, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidCircle(FVector3 Center, FVector3 Normal, float Radius, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidArc(FVector3 Center, FVector3 Normal, float Radius, float StartAngle, float SweepAngle, FVector4 Color, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        FUNCTION()
        void DrawSolidArrow(FVector3 Start, FVector3 Direction, float Length, FVector4 Color, float HeadSize = 0.2f, EDebugFillMode Mode = EDebugFillMode::Translucent, float Duration = 0.0f);

        // One line stacked from the top left of the world viewport.
        FUNCTION()
        void DrawText(const FString& Text, FVector4 Color, float Duration = 0.0f);

        // Centered where Location lands on screen, over the scene and shrinking with distance; bBackground puts a dark panel behind it.
        FUNCTION()
        void DrawWorldText(const FString& Text, FVector3 Location, FVector4 Color, float Scale = 1.0f, bool bBackground = false, float Duration = 0.0f);

        // Once a frame while the developer overlay shows, between ImGui's NewFrame and Render, so handlers build debug windows.
        PROPERTY(Hidden)
        FScriptDelegate OnDebugGui;

        #if USING(WITH_DEV_UI)
        // Recovers ImGui's stacks after each handler, so one that throws or forgets End leaves the rest intact.
        void BroadcastDebugGui();
        #endif

        // Where draws land, which the editor moves to its own marks while it runs scripts' OnDebugDraw.
        ESceneOverlay Overlay = ESceneOverlay::World;

    private:

        // Null once the world is gone, and always in a shipping build.
        FWorldDebugInterface* GetDebugInterface() const;
    };
}
