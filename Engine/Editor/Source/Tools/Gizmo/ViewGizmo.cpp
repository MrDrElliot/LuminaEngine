#include "EditorPCH.h"
#include "ViewGizmo.h"

#include "Containers/Algorithm.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"

#include <imgui_internal.h>

namespace Lumina
{
    namespace
    {
        // Pixels at a UI scale of one.
        constexpr float kBallRadius   = 44.0f;
        constexpr float kAxisReach    = 35.2f;
        constexpr float kHandleRadius = 8.25f;
        constexpr float kLineWidth    = 2.2f;
        constexpr float kButtonRadius = 13.75f;
        constexpr float kButtonGap    = 6.0f;
        constexpr int32 kNumButtons   = 3;

        constexpr float kZoomPerPixel = 0.005f;
        constexpr float kSnapDuration = 0.5f;

        // How squarely an axis faces the camera before clicking it means the other end.
        constexpr float kFacingCamera = 0.9999f;

        constexpr ImU32 kBallColor          = IM_COL32(255, 255, 255, 50);
        constexpr ImU32 kButtonColor        = IM_COL32(18, 20, 24, 150);
        constexpr ImU32 kButtonHoveredColor = IM_COL32(45, 50, 58, 195);
        constexpr FVector4 kLabelColor      = FVector4(0.055f, 0.07f, 0.094f, 1.0f);

        // Each axis is followed by its opposite.
        struct FAxisView
        {
            const char* Label;
            FVector3    Direction;
            FVector2    Angles;
        };
        constexpr FAxisView kAxisViews[] =
        {
            { "X",  FVector3( 1.0f,  0.0f,  0.0f), FVector2( 90.0f,   0.0f) },
            { "-X", FVector3(-1.0f,  0.0f,  0.0f), FVector2(-90.0f,   0.0f) },
            { "Y",  FVector3( 0.0f,  1.0f,  0.0f), FVector2(180.0f,  90.0f) },
            { "-Y", FVector3( 0.0f, -1.0f,  0.0f), FVector2(180.0f, -90.0f) },
            { "Z",  FVector3( 0.0f,  0.0f,  1.0f), FVector2(  0.0f,   0.0f) },
            { "-Z", FVector3( 0.0f,  0.0f, -1.0f), FVector2(180.0f,   0.0f) },
        };
        constexpr int32 kNumAxisViews = static_cast<int32>(std::size(kAxisViews));

        // One end of an axis as it stands on the ball.
        struct FAxisHandle
        {
            int32  View = 0;
            float  Facing = 0.0f;
            ImVec2 Position;
        };
        using FAxisHandles = TArray<FAxisHandle, kNumAxisViews>;

        // Furthest from the camera first, the order they are drawn in.
        FAxisHandles PlaceHandles(const FQuat& Rotation, ImVec2 Center, float Scale)
        {
            const FVector3 Right   = Rotation * FVector3(1.0f, 0.0f, 0.0f);
            const FVector3 Up      = Rotation * FVector3(0.0f, 1.0f, 0.0f);
            const FVector3 Forward = Rotation * FVector3(0.0f, 0.0f, 1.0f);

            FAxisHandles Handles;
            for (int32 View = 0; View < kNumAxisViews; ++View)
            {
                const FVector3& Direction = kAxisViews[View].Direction;
                const ImVec2 Offset(Math::Dot(Direction, Right), -Math::Dot(Direction, Up));
                Handles[View] = { View, -Math::Dot(Direction, Forward), Center + Offset * (kAxisReach * Scale) };
            }
            Algo::Sort(Handles, [](const FAxisHandle& A, const FAxisHandle& B) { return A.Facing < B.Facing; });
            return Handles;
        }

        bool IsWithin(ImVec2 Point, ImVec2 Center, float Radius)
        {
            return ImLengthSqr(Point - Center) < Radius * Radius;
        }

        // The axis view under the cursor, the nearest to the camera where they overlap, or -1.
        int32 PickHandle(const FAxisHandles& Handles, ImVec2 Mouse, float Scale)
        {
            int32 Picked = -1;
            for (const FAxisHandle& Handle : Handles)
            {
                if (IsWithin(Mouse, Handle.Position, kHandleRadius * Scale))
                {
                    Picked = Handle.View;
                }
            }
            return Picked;
        }

        ImU32 ToU32(const FVector4& Color, float Alpha, float Shade = 1.0f)
        {
            return ImGui::ColorConvertFloat4ToU32(ImVec4(Color.x * Shade, Color.y * Shade, Color.z * Shade, Color.w * Alpha));
        }

        void DrawHandles(ImDrawList& DrawList, const FAxisHandles& Handles, ImVec2 Center, float Scale, int32 Highlighted)
        {
            const float Radius = kHandleRadius * Scale;
            for (const FAxisHandle& Handle : Handles)
            {
                const FAxisView& View = kAxisViews[Handle.View];
                const FVector4& Color = HandleColors::Axes[Handle.View / 2];
                const bool bPositive = Handle.View % 2 == 0;

                // Fades with distance, so the near end of an axis is never mistaken for the far one.
                const float Nearness = Math::Mix(0.25f, 1.0f, (Handle.Facing + 1.0f) * 0.5f);
                if (bPositive)
                {
                    const ImVec2 Along = Handle.Position - Center;
                    const float Length = Math::Sqrt(ImLengthSqr(Along));
                    if (Length > Radius)
                    {
                        DrawList.AddLine(Center, Center + Along * (1.0f - Radius / Length), ToU32(Color, Nearness), kLineWidth * Scale);
                    }
                    DrawList.AddCircleFilled(Handle.Position, Radius, ToU32(Color, Nearness));
                }
                else
                {
                    DrawList.AddCircleFilled(Handle.Position, Radius, ToU32(Color, Nearness * 0.92f, 0.6f));
                    DrawList.AddCircle(Handle.Position, Radius, ToU32(Color, Nearness * 0.95f), 0, kLineWidth * 0.5f * Scale);
                }

                const bool bHighlighted = Handle.View == Highlighted;
                if (bHighlighted)
                {
                    DrawList.AddCircle(Handle.Position, Radius + Scale, ToU32(HandleColors::Hover, 1.0f), 0, Scale);
                }

                const float LabelAlpha = bHighlighted ? 1.0f : Math::Saturate(1.0f + Handle.Facing * 2.5f);
                if ((bPositive || bHighlighted) && LabelAlpha > 0.01f)
                {
                    DrawList.AddText(Handle.Position - ImGui::CalcTextSize(View.Label) * 0.5f, ToU32(kLabelColor, LabelAlpha), View.Label);
                }
            }
        }
    }

    FOrbitView FOrbitView::FromCamera(const FVector3& Location, const FQuat& Rotation, float Distance)
    {
        const FVector3 Forward = Rotation * FVector3(0.0f, 0.0f, 1.0f);
        FOrbitView View;
        View.Distance = Math::Max(Distance, kMinDistance);
        View.Target = Location + Forward * View.Distance;
        View.PlaceAlong(-Forward, Rotation * FVector3(0.0f, 1.0f, 0.0f));
        return View;
    }

    FOrbitView FOrbitView::Around(const FVector3& Target, const FVector3& Location, const FQuat& Rotation)
    {
        const FVector3 Offset = Location - Target;
        const float Distance = Math::Length(Offset);
        if (Distance < kMinDistance)
        {
            FOrbitView View = FromCamera(Location, Rotation, kMinDistance);
            View.Target = Target;
            return View;
        }

        FOrbitView View;
        View.Target = Target;
        View.Distance = Distance;
        View.PlaceAlong(Offset / Distance, Rotation * FVector3(0.0f, 1.0f, 0.0f));
        return View;
    }

    void FOrbitView::PlaceAlong(const FVector3& Direction, const FVector3& CameraUp)
    {
        // Straight overhead or underneath, only the camera's own up says which way round it is.
        constexpr float kVertical = 1e-4f;
        const float Level = Math::Length(FVector2(Direction.x, Direction.z));
        const FVector3 Around = Level > kVertical ? Direction : CameraUp * (Direction.y > 0.0f ? -1.0f : 1.0f);
        Yaw = Math::Degrees(Math::Atan2(Around.x, Around.z));
        Pitch = Math::Degrees(Math::Atan2(Direction.y, Level));
    }

    FQuat FOrbitView::GetRotation() const
    {
        return Math::AngleAxis(Math::Radians(Yaw + 180.0f), FVector3(0.0f, 1.0f, 0.0f)) * Math::AngleAxis(Math::Radians(Pitch), FVector3(1.0f, 0.0f, 0.0f));
    }

    FVector3 FOrbitView::GetLocation() const
    {
        return Target - GetRotation() * FVector3(0.0f, 0.0f, Distance);
    }

    void FOrbitView::Turn(FVector2 Degrees)
    {
        Yaw += Degrees.x;
        Pitch = Math::Clamp(Pitch + Degrees.y, -90.0f, 90.0f);
    }

    ImVec2 FViewGizmo::GetSize()
    {
        return ImVec2(2.0f * kBallRadius, 2.0f * kBallRadius + kNumButtons * (2.0f * kButtonRadius + kButtonGap)) * ImGuiX::GetUIScale();
    }

    FViewGizmo::FPress FViewGizmo::TakeMouse(EPart Part, ImVec2 Center, float Radius)
    {
        // A drag that began on the scene passes over the gizmo and may end on it.
        const bool bSceneHoldsMouse = (ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) || ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        const bool bWasHeld = Held == Part;
        if (!bWasHeld && (Held != EPart::None || bSceneHoldsMouse || !IsWithin(ImGui::GetMousePos(), Center, Radius)))
        {
            return {};
        }

        ImGui::SetCursorScreenPos(Center - ImVec2(Radius, Radius));
        ImGui::PushID(static_cast<int>(Part));
        const bool bClicked = ImGui::InvisibleButton("##ViewGizmo", ImVec2(Radius * 2.0f, Radius * 2.0f));
        ImGui::PopID();

        const FPress Press = { ImGui::IsItemActivated(), ImGui::IsItemActive(), bClicked };
        Held = Press.bHeld ? Part : EPart::None;
        if (ImGui::IsItemHovered())
        {
            Hovered = Part;
        }
        return Press;
    }

    FViewGizmo::FPress FViewGizmo::DrawButton(EPart Part, ImVec2 Center, float Scale, const char* Icon, const char* Tooltip, bool bLit)
    {
        const float Radius = kButtonRadius * Scale;
        const FPress Press = TakeMouse(Part, Center, Radius);
        if (Hovered == Part && !Press.bHeld)
        {
            ImGui::SetItemTooltip("%s", Tooltip);
        }

        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        const ImVec2 Corner(Radius, Radius);
        DrawList->AddCircleFilled(Center, Radius, Hovered == Part || Press.bHeld || bLit ? kButtonHoveredColor : kButtonColor);
        if (bLit)
        {
            DrawList->AddCircle(Center, Radius, ToU32(HandleColors::Hover, 1.0f), 0, Scale);
        }
        DrawList->AddText(ImGuiX::CenteredIconPos(Icon, Center - Corner, Center + Corner), kIconColor, Icon);
        return Press;
    }

    void FViewGizmo::StartSnap(int32 Axis, const FOrbitView& Camera)
    {
        const FVector3 ToCamera = Camera.GetRotation() * FVector3(0.0f, 0.0f, -1.0f);
        if (Math::Dot(kAxisViews[Axis].Direction, ToCamera) > kFacingCamera)
        {
            Axis ^= 1;
        }

        SnapTo = kAxisViews[Axis].Angles;
        SnapFrom = FVector2(SnapTo.x - Math::DeltaAngleDegrees(Camera.Yaw, SnapTo.x), Camera.Pitch);
        SnapSeconds = 0.0f;
        bSnapping = true;
    }

    void FViewGizmo::TickSnap(FOrbitView& Camera)
    {
        SnapSeconds += ImGui::GetIO().DeltaTime;
        const float Remaining = 1.0f - Math::Min(SnapSeconds / kSnapDuration, 1.0f);
        const FVector2 Angles = SnapTo + (SnapFrom - SnapTo) * (Remaining * Remaining);
        Camera.Yaw = Angles.x;
        Camera.Pitch = Angles.y;
        bSnapping = Remaining > 0.0f;
    }

    bool FViewGizmo::Update(ImVec2 TopRight, const FMouseScale& PerPixel, FOrbitView& Camera, bool& bOrthographic)
    {
        const float Scale = ImGuiX::GetUIScale();
        const ImVec2 Center = TopRight + ImVec2(-kBallRadius, kBallRadius) * Scale;
        const ImVec2 Mouse = ImGui::GetMousePos();
        const FVector2 Moved(ImGui::GetIO().MouseDelta.x, ImGui::GetIO().MouseDelta.y);
        const ImVec2 Cursor = ImGui::GetCursorScreenPos();

        // Space and Enter belong to the viewport, not to the last button clicked.
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        Hovered = EPart::None;

        const FPress Ball = TakeMouse(EPart::Ball, Center, kBallRadius * Scale);
        if (Ball.bBegan)
        {
            // The second press of a double-click lands on a ball already turning, on whatever has come under the cursor.
            const bool bRepeat = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            PressedAxis = bRepeat ? -1 : PickHandle(PlaceHandles(Camera.GetRotation(), Center, Scale), Mouse, Scale);
            bTurning = PressedAxis < 0 && !bSnapping;
        }
        if (Ball.bHeld)
        {
            bTurning |= ImGui::IsMouseDragging(ImGuiMouseButton_Left);
            if (bTurning)
            {
                Camera.Turn(PerPixel.OrbitDegrees * Moved);
            }
        }
        else if (Ball.bClicked && !bTurning && PressedAxis >= 0)
        {
            StartSnap(PressedAxis, Camera);
        }

        const float ButtonStep = (2.0f * kButtonRadius + kButtonGap) * Scale;
        ImVec2 ButtonCenter = Center + ImVec2(kBallRadius - kButtonRadius, kBallRadius + kButtonGap + kButtonRadius) * Scale;
        const FPress Zoom = DrawButton(EPart::Zoom, ButtonCenter, Scale, LE_ICON_MAGNIFY_PLUS_OUTLINE, "Drag up or down to zoom");
        ButtonCenter.y += ButtonStep;
        const FPress Pan = DrawButton(EPart::Pan, ButtonCenter, Scale, LE_ICON_ARROW_ALL, "Drag to pan");
        ButtonCenter.y += ButtonStep;
        const FPress Projection = DrawButton(EPart::Projection, ButtonCenter, Scale, bOrthographic ? LE_ICON_VECTOR_SQUARE : LE_ICON_ANGLE_ACUTE,
            bOrthographic ? "Orthographic (click for perspective)" : "Perspective (click for orthographic)", bOrthographic);

        ImGui::PopItemFlag();
        ImGui::SetCursorScreenPos(Cursor);

        if (Zoom.bHeld)
        {
            Camera.Distance = Math::Max(Camera.Distance * Math::Exp(Moved.y * kZoomPerPixel), FOrbitView::kMinDistance);
        }
        if (Pan.bHeld)
        {
            Camera.Target += Camera.GetRotation() * FVector3(-Moved.x, Moved.y, 0.0f) * PerPixel.PanDistance;
        }
        if (Projection.bClicked)
        {
            bOrthographic = !bOrthographic;
        }
        if (Hovered == EPart::Zoom || Held == EPart::Zoom)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
        else if (Hovered == EPart::Pan || Held == EPart::Pan)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        }

        // Dragging any part of it takes over from a turn still under way.
        bSnapping &= !((Ball.bHeld && bTurning) || Zoom.bHeld || Pan.bHeld);
        const bool bSteering = IsSteering();
        if (bSnapping)
        {
            TickSnap(Camera);
        }

        // Placed again from where the camera is now, so the ball never trails the view behind it.
        const FAxisHandles Handles = PlaceHandles(Camera.GetRotation(), Center, Scale);
        const int32 Pointed = Held == EPart::Ball ? (bTurning ? -1 : PressedAxis) : Hovered == EPart::Ball ? PickHandle(Handles, Mouse, Scale) : -1;
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        if ((Hovered == EPart::Ball || Held == EPart::Ball) && Pointed < 0)
        {
            DrawList->AddCircleFilled(Center, kBallRadius * Scale, kBallColor);
        }
        DrawHandles(*DrawList, Handles, Center, Scale, Pointed);
        return bSteering;
    }
}
