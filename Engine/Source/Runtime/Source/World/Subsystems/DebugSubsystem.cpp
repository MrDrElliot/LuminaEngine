#include "RuntimePCH.h"
#include "World/Subsystems/DebugSubsystem.h"
#include "Core/Math/Math.h"
#include "World/WorldDebugInterface.h"
#include "World/World.h"

#if USING(WITH_DEV_UI)
#include <imgui.h>
#include <imgui_internal.h>
#endif

namespace Lumina
{
    FWorldDebugInterface* CDebugSubsystem::GetDebugInterface() const
    {
        #if !defined(LE_SHIPPING)
        CWorld* World = GetWorld();
        return World != nullptr ? World->GetDebugInterface(Overlay) : nullptr;
        #else
        return nullptr;
        #endif
    }

    void CDebugSubsystem::DrawLine(FVector3 Start, FVector3 End, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawLine(Start, End, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawBox(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawBox(Center, HalfExtents, Rotation, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawBoxCorners(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, FVector4 Color, float CornerFraction, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawBoxCorners(Center, HalfExtents, Rotation, Color, CornerFraction, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawSphere(FVector3 Center, float Radius, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSphere(Center, Radius, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawCircle(FVector3 Center, FVector3 Normal, float Radius, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawCircle(Center, Normal, Radius, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawArc(FVector3 Center, FVector3 Normal, float Radius, float StartAngle, float SweepAngle, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawArc(Center, Normal, Radius, StartAngle, SweepAngle, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawCylinder(FVector3 Start, FVector3 End, float Radius, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawCylinder(Start, End, Radius, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawCone(FVector3 Apex, FVector3 Direction, float AngleRadians, float Length, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawCone(Apex, Direction, AngleRadians, Length, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawCapsule(FVector3 Start, FVector3 End, float Radius, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawCapsule(Start, End, Radius, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawArrow(FVector3 Start, FVector3 Direction, float Length, FVector4 Color, float HeadSize, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawArrow(Start, Direction, Length, Color, Thickness, bDepthTest, Duration, HeadSize);
        }
    }

    void CDebugSubsystem::DrawArrowBetween(FVector3 Start, FVector3 End, FVector4 Color, float HeadSize, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawArrowBetween(Start, End, Color, Thickness, bDepthTest, Duration, HeadSize);
        }
    }

    void CDebugSubsystem::DrawPoint(FVector3 Position, float Size, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawPoint(Position, Size, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawAxes(FVector3 Origin, FQuat Rotation, float Length, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawAxes(Origin, Rotation, Length, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawGrid(FVector3 Center, FQuat Rotation, float CellSize, int32 CellCount, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawGrid(Center, Rotation, CellSize, CellCount, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawPlane(FVector3 Point, FVector3 Normal, float HalfSize, FVector4 Color, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawPlane(Point, Normal, HalfSize, Color, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawVelocity(FVector3 Position, FVector3 Velocity, FVector4 Color, bool bLabel, float Thickness, float Duration, bool bDepthTest)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawVelocity(Position, Velocity, Color, bLabel, Thickness, bDepthTest, Duration);
        }
    }

    void CDebugSubsystem::DrawEntity(ECS::FEntity Entity, EDebugEntityParts Parts, FVector4 Color, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawEntity(Entity, Parts, Color, Duration);
        }
    }

    void CDebugSubsystem::DrawShapes(const SDebugShape* Shapes, int32 Count)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawShapes(TSpan<const SDebugShape>(Shapes, Count > 0 ? Count : 0));
        }
    }

    void CDebugSubsystem::DrawSolidTriangles(const SDebugDrawVertex* Vertices, int32 Count, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidTriangles(TSpan<const SDebugDrawVertex>(Vertices, Count > 0 ? Count : 0), Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidTriangle(FVector3 A, FVector3 B, FVector3 C, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidTriangle(A, B, C, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidQuad(FVector3 A, FVector3 B, FVector3 C, FVector3 D, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidQuad(A, B, C, D, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidBox(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidBox(Center, HalfExtents, Rotation, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidSphere(FVector3 Center, float Radius, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidSphere(Center, Radius, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidCylinder(FVector3 Start, FVector3 End, float Radius, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidCylinder(Start, End, Radius, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidCone(FVector3 Apex, FVector3 Direction, float AngleRadians, float Length, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidCone(Apex, Direction, AngleRadians, Length, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidCapsule(FVector3 Start, FVector3 End, float Radius, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidCapsule(Start, End, Radius, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidCircle(FVector3 Center, FVector3 Normal, float Radius, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidCircle(Center, Normal, Radius, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidArc(FVector3 Center, FVector3 Normal, float Radius, float StartAngle, float SweepAngle, FVector4 Color, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidArc(Center, Normal, Radius, StartAngle, SweepAngle, Color, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawSolidArrow(FVector3 Start, FVector3 Direction, float Length, FVector4 Color, float HeadSize, EDebugFillMode Mode, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawSolidArrow(Start, Direction, Length, Color, HeadSize, Mode, Duration);
        }
    }

    void CDebugSubsystem::DrawText(const FString& Text, FVector4 Color, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawText(Text, Color, Duration);
        }
    }

    void CDebugSubsystem::DrawWorldText(const FString& Text, FVector3 Location, FVector4 Color, float Scale, bool bBackground, float Duration)
    {
        if (FWorldDebugInterface* Debug = GetDebugInterface())
        {
            Debug->DrawWorldText(Text, Location, Color, Scale, bBackground, Duration);
        }
    }

    #if USING(WITH_DEV_UI)
    void CDebugSubsystem::BroadcastDebugGui()
    {
        if (ImGui::GetCurrentContext() == nullptr || !OnDebugGui.IsBound())
        {
            return;
        }

        // A handler's unbalanced Begin is recovered rather than asserted on, then the host's own setting comes back.
        ImGuiIO& IO = ImGui::GetIO();
        const bool bAssertOnRecovery = IO.ConfigErrorRecoveryEnableAssert;
        IO.ConfigErrorRecoveryEnableAssert = false;

        OnDebugGui.BroadcastGuarded([](FScriptDelegateBase::FThunk Thunk, void* Context, const void* Payload)
        {
            ImGuiErrorRecoveryState Recovery;
            ImGui::ErrorRecoveryStoreState(&Recovery);
            Thunk(Context, Payload);
            ImGui::ErrorRecoveryTryToRecoverState(&Recovery);
        });

        IO.ConfigErrorRecoveryEnableAssert = bAssertOnRecovery;
    }
    #endif
}
