#include "EditorPCH.h"
#include "ShapeHandles.h"

#include "World/World.h"
#include "World/Entity/Components/CameraComponent.h"

#include <algorithm>

namespace Lumina
{
    namespace
    {
        // True while the gizmo has the mouse.
        bool TickShapeGizmo(IShapeHandleHost& Host, FShapeHandleState& State, const FShapeHandleFrame& Frame)
        {
            if (!Frame.bHasGizmoTarget)
            {
                State.Gizmo.Reset();
                if (State.bGizmoTransactionOpen)
                {
                    State.bGizmoTransactionOpen = false;
                    Host.EndShapeTransaction();
                }
                return false;
            }

            FTransformGizmo& Gizmo = State.Gizmo;
            const FGizmoSettings Settings{ .Operation = Frame.GizmoOperation, .Space = EGizmoSpace::Local };
            switch (Gizmo.Update(Frame.View, Host.GetGizmoPose(), Settings, !Frame.bSuppressClicks))
            {
            case EGizmoPhase::Began:
                Host.BeginShapeTransaction(Frame.GizmoOperation == EGizmoOperation::Rotate
                    ? Host.GetRotateTransactionName() : Host.GetMoveTransactionName());
                State.bGizmoTransactionOpen = true;
                break;

            case EGizmoPhase::Dragged:
                Host.ApplyGizmoPose(Gizmo.GetDelta().Applied());
                break;

            case EGizmoPhase::Ended:
                State.bGizmoTransactionOpen = false;
                Host.EndShapeTransaction();
                break;

            case EGizmoPhase::Canceled:
                State.bGizmoTransactionOpen = false;
                Host.ApplyGizmoPose(Gizmo.GetDelta().Start);
                Host.CancelShapeTransaction();
                break;

            case EGizmoPhase::Idle:
                break;
            }
            Gizmo.Draw(*ImGui::GetWindowDrawList(), Frame.View, Host.GetGizmoPose());
            return Gizmo.OwnsMouse();
        }
    }

    void TickShapeHandles(IShapeHandleHost& Host, FShapeHandleState& State, const FShapeHandleFrame& Frame)
    {
        // Frame gizmo first, so it owns the cursor before the resize dots or picking see it.
        const bool bGizmoOwnsInput = TickShapeGizmo(Host, State, Frame);
        if (bGizmoOwnsInput && State.ActiveHandle == EShapeHandle::None)
        {
            return;
        }

        TVector<FShapeHandle> Handles;
        Host.GatherShapeHandles(Handles);

        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        const ImVec2 MousePos = ImGui::GetMousePos();

        constexpr float HandleRadius = 6.0f;
        constexpr float HandleGrabRadius = 10.0f;

        int32 HoveredHandle = Constants::kIndexNone;

        for (int32 i = 0; i < Handles.Num(); ++i)
        {
            ImVec2 Screen;
            if (!Frame.View.WorldToScreen(Handles[i].Position, Screen))
            {
                continue;
            }

            const float DX = MousePos.x - Screen.x;
            const float DY = MousePos.y - Screen.y;
            const bool bHot = (State.ActiveHandle == Handles[i].Type)
                           || (State.ActiveHandle == EShapeHandle::None && (DX * DX + DY * DY) <= HandleGrabRadius * HandleGrabRadius);

            if (bHot && State.ActiveHandle == EShapeHandle::None)
            {
                HoveredHandle = i;
            }

            DrawList->AddCircleFilled(Screen, bHot ? HandleRadius + 1.5f : HandleRadius,
                bHot ? IM_COL32(255, 200, 60, 255) : IM_COL32(90, 180, 255, 235));
            DrawList->AddCircle(Screen, bHot ? HandleRadius + 1.5f : HandleRadius, IM_COL32(15, 15, 20, 220), 0, 1.5f);
        }

        const bool bCanInteract = Frame.bViewportHovered && !Frame.bSuppressClicks;

        if (State.ActiveHandle != EShapeHandle::None)
        {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                State.ActiveHandle = EShapeHandle::None;
                if (State.bHandleTransactionOpen)
                {
                    State.bHandleTransactionOpen = false;
                    Host.EndShapeTransaction();
                }
            }
            else
            {
                for (const FShapeHandle& Handle : Handles)
                {
                    if (Handle.Type != State.ActiveHandle)
                    {
                        continue;
                    }

                    FVector3 RayOrigin, RayDirection;
                    Frame.View.ScreenToRay(MousePos, RayOrigin, RayDirection);
                    Host.ApplyShapeHandleDrag(Handle, RayOrigin, RayDirection);
                    break;
                }
            }
            return;
        }

        if (!bCanInteract)
        {
            return;
        }

        if (HoveredHandle != Constants::kIndexNone && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            State.ActiveHandle = Handles[HoveredHandle].Type;
            Host.BeginShapeTransaction(Host.GetResizeTransactionName());
            State.bHandleTransactionOpen = true;
            return;
        }

        // Picks on release with a drag threshold, so a click that became a camera move does not reselect.
        if (HoveredHandle == Constants::kIndexNone && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            const ImVec2 Drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
            if (Drag.x * Drag.x + Drag.y * Drag.y <= 16.0f)
            {
                FVector3 RayOrigin, RayDirection;
                Frame.View.ScreenToRay(MousePos, RayOrigin, RayDirection);
                Host.PickShapeAtRay(RayOrigin, RayDirection);
            }
        }
    }
}

namespace Lumina::ShapeHandles
{
    bool BuildViewportRay(CWorld* World, const ImVec2& ViewportOrigin, const ImVec2& ViewportSize,
                          const ImVec2& ScreenPos, FVector3& OutOrigin, FVector3& OutDirection)
    {
        SCameraComponent* Camera = (World != nullptr) ? World->GetCamera()->GetActiveCamera() : nullptr;
        if (Camera == nullptr)
        {
            return false;
        }

        const float LocalX = ScreenPos.x - ViewportOrigin.x;
        const float LocalY = ScreenPos.y - ViewportOrigin.y;
        if (LocalX < 0.0f || LocalY < 0.0f || LocalX >= ViewportSize.x || LocalY >= ViewportSize.y)
        {
            return false;
        }

        // The camera projection bakes Vulkan's +Y-down NDC; flip it back before unprojecting.
        FMatrix4 Projection = Camera->GetProjectionMatrix();
        Projection[1][1] *= -1.0f;
        const FMatrix4 InverseViewProjection = Math::Inverse(Projection * Camera->GetViewMatrix());

        const float NdcX = (LocalX / ViewportSize.x) * 2.0f - 1.0f;
        const float NdcY = 1.0f - (LocalY / ViewportSize.y) * 2.0f;

        const FVector4 FarPoint = InverseViewProjection * FVector4(NdcX, NdcY, 1.0f, 1.0f);
        if (Math::Abs(FarPoint.w) < 1e-6f)
        {
            return false;
        }

        OutOrigin = Camera->GetPosition();
        OutDirection = Math::Normalize(FVector3(FarPoint) / FarPoint.w - OutOrigin);
        return true;
    }

    bool RayHitsBox(const FVector3& Origin, const FVector3& Direction, const FMatrix4& Matrix,
                    const FVector3& HalfExtent, float& OutT)
    {
        const FMatrix4 Inverse = Math::Inverse(Matrix);
        const FVector3 LocalOrigin = FVector3(Inverse * FVector4(Origin, 1.0f));
        const FVector3 LocalDirection = FVector3(Inverse * FVector4(Direction, 0.0f));

        const float OriginAxis[3]    = { LocalOrigin.x, LocalOrigin.y, LocalOrigin.z };
        const float DirectionAxis[3] = { LocalDirection.x, LocalDirection.y, LocalDirection.z };
        const float ExtentAxis[3]    = { HalfExtent.x, HalfExtent.y, HalfExtent.z };

        float TMin = 0.0f;
        float TMax = 1e30f;

        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            if (Math::Abs(DirectionAxis[Axis]) < 1e-6f)
            {
                if (OriginAxis[Axis] < -ExtentAxis[Axis] || OriginAxis[Axis] > ExtentAxis[Axis])
                {
                    return false;
                }
                continue;
            }

            float TNear = (-ExtentAxis[Axis] - OriginAxis[Axis]) / DirectionAxis[Axis];
            float TFar  = ( ExtentAxis[Axis] - OriginAxis[Axis]) / DirectionAxis[Axis];
            if (TNear > TFar)
            {
                Memory::Swap(TNear, TFar);
            }

            TMin = Math::Max(TMin, TNear);
            TMax = Math::Min(TMax, TFar);
            if (TMin > TMax)
            {
                return false;
            }
        }

        const FVector3 WorldHit = FVector3(Matrix * FVector4(LocalOrigin + LocalDirection * TMin, 1.0f));
        OutT = Math::Length(WorldHit - Origin);
        return true;
    }

    bool RayHitsSphere(const FVector3& Origin, const FVector3& Direction, const FVector3& Center, float Radius, float& OutT)
    {
        const FVector3 ToOrigin = Origin - Center;
        const float B = Math::Dot(ToOrigin, Direction);
        const float C = Math::Dot(ToOrigin, ToOrigin) - Radius * Radius;

        if (C > 0.0f && B > 0.0f)
        {
            return false;
        }

        const float Discriminant = B * B - C;
        if (Discriminant < 0.0f)
        {
            return false;
        }

        OutT = Math::Max(0.0f, -B - Math::Sqrt(Discriminant));
        return true;
    }

    bool RayHitsCapsule(const FVector3& Origin, const FVector3& Direction,
                        const FVector3& SegmentStart, const FVector3& SegmentEnd, float Radius, float& OutT)
    {
        const FVector3 Segment = SegmentEnd - SegmentStart;
        const float SegmentLengthSq = Math::LengthSquared(Segment);
        if (SegmentLengthSq < 1e-8f)
        {
            return RayHitsSphere(Origin, Direction, SegmentStart, Radius, OutT);
        }

        const FVector3 ToStart = Origin - SegmentStart;
        const float DirDotSeg = Math::Dot(Direction, Segment);
        const float DirDotToStart = Math::Dot(Direction, ToStart);
        const float SegDotToStart = Math::Dot(Segment, ToStart);

        float SegmentParam = 0.0f;
        const float Denominator = SegmentLengthSq - DirDotSeg * DirDotSeg;
        if (Math::Abs(Denominator) > 1e-6f)
        {
            SegmentParam = Math::Clamp((SegDotToStart - DirDotSeg * DirDotToStart) / Denominator, 0.0f, 1.0f);
        }

        // Ray parameter for the closest point on the (clamped) segment, then re-clamp behind the eye.
        float RayParam = DirDotSeg * SegmentParam - DirDotToStart;
        if (RayParam < 0.0f)
        {
            RayParam = 0.0f;
            SegmentParam = Math::Clamp(SegDotToStart / SegmentLengthSq, 0.0f, 1.0f);
        }

        const FVector3 PointOnRay = Origin + Direction * RayParam;
        const FVector3 PointOnSegment = SegmentStart + Segment * SegmentParam;
        if (Math::LengthSquared(PointOnRay - PointOnSegment) > Radius * Radius)
        {
            return false;
        }

        OutT = RayParam;
        return true;
    }

    bool ClosestParamOnAxisToRay(const FVector3& Anchor, const FVector3& Axis,
                                 const FVector3& RayOrigin, const FVector3& RayDirection, float& OutT)
    {
        const FVector3 ToAnchor = Anchor - RayOrigin;
        const float AxisDotRay = Math::Dot(Axis, RayDirection);
        const float Denominator = 1.0f - AxisDotRay * AxisDotRay;
        if (Math::Abs(Denominator) < 1e-5f)
        {
            return false;
        }

        OutT = (AxisDotRay * Math::Dot(RayDirection, ToAnchor) - Math::Dot(Axis, ToAnchor)) / Denominator;
        return true;
    }

    bool AngleOnPlaneToRay(const FVector3& Anchor, const FVector3& Zero, const FVector3& Ninety,
                           const FVector3& RayOrigin, const FVector3& RayDirection, float& OutRadians)
    {
        const FVector3 Normal = Math::Cross(Zero, Ninety);
        const float Facing = Math::Dot(RayDirection, Normal);
        if (Math::Abs(Facing) < 1e-4f)
        {
            return false;
        }

        const FVector3 Hit = RayOrigin + RayDirection * (Math::Dot(Anchor - RayOrigin, Normal) / Facing) - Anchor;
        OutRadians = Math::Atan2(Math::Dot(Hit, Ninety), Math::Dot(Hit, Zero));
        return true;
    }

    void CloseOpenDragTransaction(IShapeHandleHost& Host, FShapeHandleState& State)
    {
        if (State.bHandleTransactionOpen || State.bGizmoTransactionOpen)
        {
            State.bHandleTransactionOpen = false;
            State.bGizmoTransactionOpen = false;
            State.Gizmo.Reset();
            Host.EndShapeTransaction();
        }
    }

    void HandleGizmoHotkey(EGizmoOperation& InOutOperation, bool bViewportHovered)
    {
        if (bViewportHovered && ImGui::IsKeyPressed(ImGuiKey_Space))
        {
            InOutOperation = InOutOperation == EGizmoOperation::Translate ? EGizmoOperation::Rotate : EGizmoOperation::Translate;
        }
    }
}
