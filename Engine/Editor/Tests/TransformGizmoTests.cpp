#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Core/Object/ObjectCore.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Tools/Gizmo/EntityGizmoDrag.h"
#include "Tools/Gizmo/TransformGizmo.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/FSceneEditorTool.h"
#include "World/World.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/TransformUtils.h"
#include "WorldTestAccess.h"

#include <random>

using namespace Lumina;

namespace
{
    constexpr float kHalfTurn = 3.14159265f;

    bool SameBits(const FTransform& A, const FTransform& B)
    {
        return A.GetLocation() == B.GetLocation() && A.GetRotation() == B.GetRotation() && A.GetScale() == B.GetScale();
    }

    float AngleBetween(const FQuat& A, const FQuat& B)
    {
        const FQuat Between = Math::Normalize(Math::Conjugate(A) * B);
        return 2.0f * Math::Atan2(Math::Length(FVector3(Between.x, Between.y, Between.z)), Math::Abs(Between.w));
    }

    // One view with a gizmo in it, driven by queued mouse events the way a viewport is.
    struct FGizmoRig
    {
        FImGuiTestHarness Harness;
        FVisualizerView   View;
        FTransformGizmo   Gizmo;
        FGizmoSettings    Settings;
        FTransform        Target;
        FVector3          CameraRide = FVector3(0.0f);
        bool              bEnabled = true;
        bool              bShown = true;
        FVector2          Mouse = FVector2(0.0f);

        int32 Began = 0;
        int32 Ended = 0;
        int32 Canceled = 0;

        explicit FGizmoRig(const FVector3& Location = FVector3(0.0f), const FVector3& EyeOffset = FVector3(5.0f, 4.0f, -7.0f))
        {
            Target.SetLocation(Location);
            LookFrom(Location + EyeOffset, Location);
        }

        void LookFrom(const FVector3& Eye, const FVector3& At)
        {
            SCameraComponent Camera;
            Camera.SetAspectRatio(FImGuiTestHarness::kDisplaySize.x / FImGuiTestHarness::kDisplaySize.y);
            Camera.SetView(Eye, Math::Normalize(At - Eye), FVector3(0.0f, 1.0f, 0.0f));
            View.SetFromCamera(Camera, ImVec2(0.0f, 0.0f), FImGuiTestHarness::kDisplaySize);
        }

        // ImGui rounds queued positions down to whole pixels, which would drown the drag's own error.
        void BeginFrame() const
        {
            FImGuiTestHarness::BeginFrame();
            ImGui::GetIO().MousePos = ImVec2(Mouse.x, Mouse.y);
        }

        void PointAt(FVector2 At)
        {
            Mouse = At;
            ImGui::GetIO().AddMousePosEvent(At.x, At.y);
        }

        void Frame()
        {
            BeginFrame();
            if (bShown)
            {
                switch (Gizmo.Update(View, Target, Settings, bEnabled, CameraRide))
                {
                case EGizmoPhase::Began:    ++Began; break;
                case EGizmoPhase::Dragged:  Target = Gizmo.GetDelta().Applied(); break;
                case EGizmoPhase::Ended:    ++Ended; break;
                case EGizmoPhase::Canceled: ++Canceled; Target = Gizmo.GetDelta().Applied(); break;
                case EGizmoPhase::Idle:     break;
                }
                Gizmo.Draw(*ImGui::GetWindowDrawList(), View, Target);
            }
            FImGuiTestHarness::EndFrame();
        }

        void Frames(int32 Count)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                Frame();
            }
        }

        void MoveTo(FVector2 At)
        {
            PointAt(At);
            Frames(2);
        }

        void Button(ImGuiMouseButton Which, bool bDown)
        {
            ImGui::GetIO().AddMouseButtonEvent(Which, bDown);
            Frames(2);
        }

        void GrabAt(FVector2 At)
        {
            MoveTo(At);
            Button(ImGuiMouseButton_Left, true);
        }

        void Release() { Button(ImGuiMouseButton_Left, false); }

        FVector2 ScreenOf(const FVector3& World) const
        {
            ImVec2 Screen;
            EXPECT_TRUE(View.WorldToScreen(World, Screen));
            return FVector2(Screen.x, Screen.y);
        }

        FVector3 Axis(int32 Index) const
        {
            FVector3 Unit(0.0f);
            Unit[Index] = 1.0f;
            const bool bOwn = Settings.Space == EGizmoSpace::Local || Settings.Operation == EGizmoOperation::Scale;
            return bOwn ? Target.GetRotation() * Unit : Unit;
        }

        // The end of an axis nearer the camera, where the plane handles are drawn.
        float Side(int32 Index) const { return Math::Dot(Axis(Index), View.CameraLocation - Target.GetLocation()) < 0.0f ? -1.0f : 1.0f; }

        float AxisLength() const { return 92.0f * ImGuiX::GetUIScale() * View.WorldPerPixelAt(Target.GetLocation()); }

        // A world point on a handle, where a test can take hold of it.
        FVector3 PointOn(EGizmoHandle Handle) const
        {
            const int32 Index = static_cast<int32>(Handle) % 3;
            const int32 U = (Index + 1) % 3;
            const int32 V = (Index + 2) % 3;
            const FVector3 Location = Target.GetLocation();
            if (Handle == EGizmoHandle::Center && Settings.Operation != EGizmoOperation::Rotate)
            {
                return Location;
            }
            if (Settings.Operation == EGizmoOperation::Rotate)
            {
                const FVector3 ToCamera = View.DirectionToCamera(Location);
                if (Handle == EGizmoHandle::Center)
                {
                    const FVector3 Across = Math::Normalize(Math::Cross(View.CameraUp, ToCamera));
                    return Location + (Across * 0.96f + Math::Cross(ToCamera, Across) * 0.28f) * (1.14f * AxisLength());
                }
                const FVector3 Near = Math::Normalize(ToCamera - Axis(Index) * Math::Dot(ToCamera, Axis(Index)));
                return Location + Near * (0.94f * AxisLength());
            }
            if (Handle <= EGizmoHandle::AxisZ)
            {
                return Location + Axis(Index) * (0.6f * AxisLength());
            }
            return Location + (Axis(U) * Side(U) + Axis(V) * Side(V)) * (0.37f * AxisLength());
        }

        FVector2 PixelOn(EGizmoHandle Handle) const { return ScreenOf(PointOn(Handle)); }
    };
}

TEST(TransformGizmo, EveryHandleIsFoundUnderTheCursor)
{
    for (EGizmoOperation Operation : { EGizmoOperation::Translate, EGizmoOperation::Scale, EGizmoOperation::Rotate })
    {
        FGizmoRig Rig;
        Rig.Settings.Operation = Operation;
        for (int32 Handle = 0; Handle < static_cast<int32>(EGizmoHandle::None); ++Handle)
        {
            const EGizmoHandle Expected = static_cast<EGizmoHandle>(Handle);
            if (Operation == EGizmoOperation::Rotate && Expected >= EGizmoHandle::PlaneX && Expected <= EGizmoHandle::PlaneZ)
            {
                continue;
            }
            Rig.MoveTo(Rig.PixelOn(Expected));
            EXPECT_EQ(Rig.Gizmo.GetHandle(), Expected) << ToString(Operation) << " handle " << Handle;
            EXPECT_TRUE(Rig.Gizmo.OwnsMouse());
        }

        Rig.MoveTo(FVector2(40.0f, 40.0f));
        EXPECT_FALSE(Rig.Gizmo.IsHovered());
        EXPECT_FALSE(Rig.Gizmo.OwnsMouse());
    }
}

TEST(TransformGizmo, ItGrowsWithALargeViewportAndShrinksInASmallOne)
{
    FGizmoRig Rig;
    const ImVec2 Display = FImGuiTestHarness::kDisplaySize;
    const auto HandleAbove = [&](float Zoom, float PixelsUp)
    {
        SCameraComponent Camera;
        Camera.SetAspectRatio(Display.x / Display.y);
        Camera.SetView(FVector3(0.0f, 0.0f, -8.0f), FVector3(0.0f, 0.0f, 1.0f), FVector3(0.0f, 1.0f, 0.0f));
        const ImVec2 Size(Display.x * Zoom, Display.y * Zoom);
        Rig.View.SetFromCamera(Camera, ImVec2((Display.x - Size.x) * 0.5f, (Display.y - Size.y) * 0.5f), Size);
        Rig.MoveTo(Rig.ScreenOf(FVector3(0.0f)) - FVector2(0.0f, PixelsUp));
        return Rig.Gizmo.GetHandle();
    };

    EXPECT_EQ(HandleAbove(1.0f, 80.0f), EGizmoHandle::AxisY);
    EXPECT_EQ(HandleAbove(1.0f, 180.0f), EGizmoHandle::None);
    EXPECT_EQ(HandleAbove(3.0f, 180.0f), EGizmoHandle::AxisY);
    EXPECT_EQ(HandleAbove(0.25f, 80.0f), EGizmoHandle::None);
}

TEST(TransformGizmo, TheGrabbedPointStaysUnderTheCursor)
{
    // Far from the origin too, where solving through world-space rays would lose pixels.
    for (const FVector3& Location : { FVector3(0.0f), FVector3(4000.0f, 40.0f, -9000.0f) })
    {
        for (int32 Handle = 0; Handle <= static_cast<int32>(EGizmoHandle::Center); ++Handle)
        {
            const EGizmoHandle Which = static_cast<EGizmoHandle>(Handle);
            FGizmoRig Rig(Location);
            const FVector3 Held = Rig.PointOn(Which);
            const FVector2 Grab = Rig.ScreenOf(Held);
            const FVector2 Along = Handle < 3 ? Math::Normalize(Rig.ScreenOf(Held + Rig.Axis(Handle) * 0.1f) - Grab) : FVector2(0.0f);

            Rig.GrabAt(Grab);
            ASSERT_EQ(Rig.Began, 1);
            EXPECT_TRUE(SameBits(Rig.Target, Rig.Gizmo.GetDelta().Start)) << "pressing alone moved handle " << Handle;

            const FVector2 To = Grab + FVector2(70.0f, -45.0f);
            Rig.MoveTo(To);
            const FVector3 Moved = Rig.Target.GetLocation() - Location;
            EXPECT_GT(Math::Length(Moved), 0.05f);

            // An axis can only follow the cursor along its own line.
            const FVector2 Missed = To - Rig.ScreenOf(Held + Moved);
            EXPECT_LT(Handle < 3 ? Math::Abs(Math::Dot(Missed, Along)) : Math::Length(Missed), 0.1f) << "handle " << Handle;

            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                const bool bLocked = Handle < 3 ? Axis != Handle : Handle < 6 && Axis == Handle - 3;
                if (bLocked)
                {
                    EXPECT_NEAR(Moved[Axis], 0.0f, 1e-3f) << "handle " << Handle << " leaked onto axis " << Axis;
                }
            }

            Rig.Release();
            EXPECT_EQ(Rig.Ended, 1);
            EXPECT_FALSE(Rig.Gizmo.IsDragging());
        }
    }
}

// The axes come from the rotation alone, since a scaled axis would make small objects run away from the cursor.
TEST(TransformGizmo, AScaledTargetFollowsTheCursorInItsOwnAxes)
{
    for (float Scale : { 0.25f, 1.0f, 2.0f, 40.0f })
    {
        FGizmoRig Rig;
        Rig.Settings.Space = EGizmoSpace::Local;
        Rig.Target.SetScale(FVector3(Scale));
        Rig.Target.SetRotation(Math::AngleAxis(0.5f, Math::Normalize(FVector3(0.2f, 1.0f, 0.1f))));

        const FVector3 Axis = Rig.Axis(0);
        const FVector3 Held = Rig.PointOn(EGizmoHandle::AxisX);
        const FVector2 Grab = Rig.ScreenOf(Held);
        Rig.GrabAt(Grab);
        const FVector2 To = Rig.ScreenOf(Held + Axis * 1.25f);
        Rig.MoveTo(To);
        Rig.Frames(20);

        EXPECT_NEAR(Math::Dot(Rig.Target.GetLocation(), Axis), 1.25f, 5e-3f) << "scale " << Scale;
        EXPECT_LT(Math::Length(Rig.Target.GetLocation() - Axis * 1.25f), 5e-3f);
        EXPECT_EQ(Rig.Target.GetScale(), FVector3(Scale));
    }
}

TEST(TransformGizmo, AnOrthographicViewTracksTheCursorToo)
{
    FGizmoRig Rig;
    FViewVolume Volume(60.0f, FImGuiTestHarness::kDisplaySize.x / FImGuiTestHarness::kDisplaySize.y, 0.1f, 4000.0f);
    Volume.SetOrthographic(20.0f, FImGuiTestHarness::kDisplaySize.x / FImGuiTestHarness::kDisplaySize.y);
    Volume.SetView(FVector3(0.0f, 1000.0f, 0.0f), FVector3(0.0f, -1.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f));
    Rig.View.SetFromVolume(Volume, ImVec2(0.0f, 0.0f), FImGuiTestHarness::kDisplaySize);

    // The axis that points at the camera has no usable length on screen, so it must not be there to grab.
    Rig.MoveTo(Rig.ScreenOf(FVector3(0.0f)) + FVector2(0.0f, 1.0f));
    EXPECT_EQ(Rig.Gizmo.GetHandle(), EGizmoHandle::Center);

    const FVector3 Held = Rig.PointOn(EGizmoHandle::PlaneY);
    Rig.GrabAt(Rig.ScreenOf(Held));
    ASSERT_EQ(Rig.Gizmo.GetHandle(), EGizmoHandle::PlaneY);
    const FVector2 To = Rig.ScreenOf(Held) + FVector2(128.0f, 64.0f);
    Rig.MoveTo(To);
    EXPECT_LT(Math::Length(Rig.ScreenOf(Held + Rig.Target.GetLocation()) - To), 0.1f);
    EXPECT_NEAR(Math::Length(Rig.Target.GetLocation()), 20.0f / 1280.0f * Math::Length(FVector2(128.0f, 64.0f)), 1e-3f);
    EXPECT_NEAR(Rig.Target.GetLocation().y, 0.0f, 1e-4f);
}

TEST(TransformGizmo, SnappingStepsFromWhereTheDragBegan)
{
    FGizmoRig Rig(FVector3(0.03f, 0.0f, 0.0f));
    Rig.Settings.bSnap = true;
    Rig.Settings.TranslateStep = 0.25f;
    const FVector3 Held = Rig.PointOn(EGizmoHandle::AxisX);
    Rig.GrabAt(Rig.ScreenOf(Held));
    Rig.MoveTo(Rig.ScreenOf(Held + FVector3(0.8f, 0.0f, 0.0f)));
    EXPECT_NEAR(Rig.Target.GetLocation().x, 0.03f + 0.75f, 1e-5f);
    Rig.Release();

    Rig.Settings.Operation = EGizmoOperation::Scale;
    Rig.Settings.ScaleStep = 0.5f;
    const FVector3 Handle = Rig.PointOn(EGizmoHandle::AxisX);
    const float Length = Rig.AxisLength();
    Rig.GrabAt(Rig.ScreenOf(Handle));
    Rig.MoveTo(Rig.ScreenOf(Handle + FVector3(1.1f * Length, 0.0f, 0.0f)));
    EXPECT_EQ(Rig.Target.GetScale(), FVector3(2.0f, 1.0f, 1.0f));

    // Pushed through the center, the size stops at the smallest step above zero instead of flipping.
    Rig.MoveTo(Rig.ScreenOf(Handle - FVector3(2.5f * Length, 0.0f, 0.0f)));
    EXPECT_EQ(Rig.Target.GetScale(), FVector3(0.5f, 1.0f, 1.0f));
    Rig.Release();
}

TEST(TransformGizmo, ScalingPullsOneAxisAPlaneOrAllThree)
{
    FGizmoRig Rig;
    Rig.Settings.Operation = EGizmoOperation::Scale;
    Rig.Target.SetScale(FVector3(2.0f, 3.0f, -4.0f));
    const float Length = Rig.AxisLength();

    const FVector3 Held = Rig.PointOn(EGizmoHandle::AxisZ);
    Rig.GrabAt(Rig.ScreenOf(Held));
    Rig.MoveTo(Rig.ScreenOf(Held + Rig.Axis(2) * (0.5f * Length)));
    EXPECT_EQ(Rig.Target.GetScale().x, 2.0f);
    EXPECT_EQ(Rig.Target.GetScale().y, 3.0f);
    EXPECT_NEAR(Rig.Target.GetScale().z, -6.0f, 0.02f);
    Rig.Release();

    Rig.Target.SetScale(FVector3(1.0f));
    Rig.GrabAt(Rig.PixelOn(EGizmoHandle::PlaneY));
    const FVector2 Outward = Math::Normalize(Rig.PixelOn(EGizmoHandle::PlaneY) - Rig.ScreenOf(FVector3(0.0f)));
    Rig.MoveTo(Rig.PixelOn(EGizmoHandle::PlaneY) + Outward * 40.0f);
    EXPECT_GT(Rig.Target.GetScale().x, 1.1f);
    EXPECT_EQ(Rig.Target.GetScale().x, Rig.Target.GetScale().z);
    EXPECT_EQ(Rig.Target.GetScale().y, 1.0f);
    Rig.Release();

    Rig.Target.SetScale(FVector3(1.0f));
    const FVector2 Center = Rig.PixelOn(EGizmoHandle::Center);
    Rig.GrabAt(Center);
    Rig.MoveTo(Center + FVector2(50.0f, -50.0f));
    EXPECT_GT(Rig.Target.GetScale().x, 1.5f);
    EXPECT_EQ(Rig.Target.GetScale().x, Rig.Target.GetScale().y);
    EXPECT_EQ(Rig.Target.GetScale().x, Rig.Target.GetScale().z);

    // Far enough the other way it bottoms out rather than vanishing, so it can always come back.
    Rig.MoveTo(Center + FVector2(-400.0f, 300.0f));
    EXPECT_EQ(Rig.Target.GetScale(), FVector3(FGizmoDelta::kMinScale));
    Rig.MoveTo(Center);
    EXPECT_LT(Math::Length(Rig.Target.GetScale() - FVector3(1.0f)), 1e-5f);
    Rig.Release();
}

TEST(TransformGizmo, TurningFollowsTheCursorAroundMoreThanOnce)
{
    for (int32 Handle : { 0, 1, 2, static_cast<int32>(EGizmoHandle::Center) })
    {
        FGizmoRig Rig;
        Rig.Settings.Operation = EGizmoOperation::Rotate;
        const EGizmoHandle Which = static_cast<EGizmoHandle>(Handle);
        const FVector3 Held = Rig.PointOn(Which);
        const FVector3 Axis = Which == EGizmoHandle::Center ? Rig.View.DirectionToCamera(FVector3(0.0f)) : Rig.Axis(Handle);

        Rig.GrabAt(Rig.ScreenOf(Held));
        ASSERT_EQ(Rig.Gizmo.GetHandle(), Which);

        FQuat Last = Rig.Target.GetRotation();
        const float Total = 2.75f * 2.0f * kHalfTurn;
        const int32 Steps = 99;
        for (int32 Step = 1; Step <= Steps; ++Step)
        {
            const float Radians = Total * static_cast<float>(Step) / static_cast<float>(Steps);
            Rig.MoveTo(Rig.ScreenOf(Math::AngleAxis(Radians, Axis) * Held));
            EXPECT_NEAR(AngleBetween(Last, Rig.Target.GetRotation()), Total / static_cast<float>(Steps), 0.02f);
            Last = Rig.Target.GetRotation();
        }
        EXPECT_LT(AngleBetween(Rig.Target.GetRotation(), Math::AngleAxis(Total, Axis)), 0.01f) << "handle " << Handle;
        Rig.Release();
    }
}

// A step that does not divide a full circle lands wrong if the turn ever wraps back to a negative angle.
TEST(TransformGizmo, ASnappedTurnKeepsItsStepsPastHalfway)
{
    FGizmoRig Rig;
    Rig.Settings.Operation = EGizmoOperation::Rotate;
    Rig.Settings.bSnap = true;
    Rig.Settings.RotateStepDegrees = 50.0f;
    const FVector3 Held = Rig.PointOn(EGizmoHandle::AxisY);
    const FVector3 Axis = Rig.Axis(1);
    Rig.GrabAt(Rig.ScreenOf(Held));
    for (float Degrees = 10.0f; Degrees <= 460.0f; Degrees += 10.0f)
    {
        Rig.MoveTo(Rig.ScreenOf(Math::AngleAxis(Math::Radians(Degrees), Axis) * Held));
        if (Degrees == 210.0f || Degrees == 460.0f)
        {
            const float Snapped = Math::Radians(50.0f * Math::Round(Degrees / 50.0f));
            EXPECT_LT(AngleBetween(Rig.Target.GetRotation(), Math::AngleAxis(Snapped, Axis)), 1e-3f) << Degrees;
        }
    }
    Rig.Release();
}

TEST(TransformGizmo, ARingSeenEdgeOnStillTurnsSmoothly)
{
    FGizmoRig Rig(FVector3(0.0f), FVector3(0.0f, 0.0f, -8.0f));
    Rig.Settings.Operation = EGizmoOperation::Rotate;
    const FVector2 Grab = Rig.PixelOn(EGizmoHandle::AxisY);
    Rig.GrabAt(Grab);
    ASSERT_NE(Rig.Gizmo.GetHandle(), EGizmoHandle::None);

    const FVector3 Axis = Rig.Gizmo.GetHandle() == EGizmoHandle::AxisX ? FVector3(1.0f, 0.0f, 0.0f) : FVector3(0.0f, 1.0f, 0.0f);
    const FVector2 Along = Rig.Gizmo.GetHandle() == EGizmoHandle::AxisX ? FVector2(0.0f, 1.0f) : FVector2(1.0f, 0.0f);
    float Last = 0.0f;
    for (int32 Step = 1; Step <= 8; ++Step)
    {
        Rig.MoveTo(Grab + Along * (10.0f * static_cast<float>(Step)));
        const FQuat Rotation = Rig.Target.GetRotation();
        const float Turned = AngleBetween(FQuat::Identity(), Rotation);
        EXPECT_NEAR(Turned - Last, 10.0f / (0.94f * 92.0f * ImGuiX::GetUIScale()), 0.03f);
        EXPECT_NEAR(Math::Abs(Math::Dot(Math::Normalize(FVector3(Rotation.x, Rotation.y, Rotation.z)), Axis)), 1.0f, 1e-4f);
        Last = Turned;
    }
    Rig.Release();
}

// Past the point where an axis vanishes no distance is right, so the last good one has to hold.
TEST(TransformGizmo, AnAxisRunningAwayFromTheCameraNeverThrowsTheTarget)
{
    FGizmoRig Rig(FVector3(0.0f), FVector3(1.6f, 1.2f, -8.0f));
    Rig.GrabAt(Rig.PixelOn(EGizmoHandle::AxisZ));
    ASSERT_EQ(Rig.Gizmo.GetHandle(), EGizmoHandle::AxisZ);
    const FVector2 Center = Rig.ScreenOf(FVector3(0.0f));
    const FVector2 Along = Math::Normalize(Rig.PixelOn(EGizmoHandle::AxisZ) - Center);

    float Last = 0.0f;
    for (int32 Step = 0; Step <= 60; ++Step)
    {
        Rig.MoveTo(Center + Along * (60.0f + 10.0f * static_cast<float>(Step)));
        const float Moved = Rig.Target.GetLocation().z;
        EXPECT_TRUE(std::isfinite(Moved));
        EXPECT_GE(Moved, Last - 1e-3f) << "step " << Step;
        EXPECT_LT(Moved, 1000.0f);
        Last = Moved;
    }
    Rig.Release();
}

TEST(TransformGizmo, ReleasingOutsideTheWindowStillEndsTheDrag)
{
    for (EGizmoOperation Operation : { EGizmoOperation::Translate, EGizmoOperation::Rotate, EGizmoOperation::Scale })
    {
        FGizmoRig Rig;
        Rig.Settings.Operation = Operation;
        Rig.GrabAt(Rig.PixelOn(EGizmoHandle::AxisX));
        ASSERT_TRUE(Rig.Gizmo.IsDragging());
        Rig.MoveTo(FVector2(-300.0f, 900.0f));
        EXPECT_TRUE(Rig.Gizmo.IsDragging());
        Rig.Release();
        EXPECT_EQ(Rig.Ended, 1);
        EXPECT_FALSE(Rig.Gizmo.IsDragging());
        EXPECT_FALSE(Rig.Gizmo.OwnsMouse());
    }
}

TEST(TransformGizmo, ChangingToolMidDragFinishesTheDragItStarted)
{
    FGizmoRig Rig;
    const FVector3 Held = Rig.PointOn(EGizmoHandle::AxisX);
    Rig.GrabAt(Rig.ScreenOf(Held));
    Rig.Settings.Operation = EGizmoOperation::Rotate;
    Rig.Settings.Space = EGizmoSpace::Local;
    Rig.MoveTo(Rig.ScreenOf(Held + FVector3(0.5f, 0.0f, 0.0f)));
    EXPECT_NEAR(Rig.Target.GetLocation().x, 0.5f, 5e-3f);
    EXPECT_EQ(Rig.Target.GetRotation(), FQuat::Identity());
    Rig.Release();
    EXPECT_EQ(Rig.Ended, 1);

    Rig.MoveTo(Rig.PixelOn(EGizmoHandle::AxisY));
    EXPECT_EQ(Rig.Gizmo.GetHandle(), EGizmoHandle::AxisY);
}

TEST(TransformGizmo, EscapeOrARightClickPutsTheTargetBackExactly)
{
    for (bool bRightClick : { false, true })
    {
        for (EGizmoOperation Operation : { EGizmoOperation::Translate, EGizmoOperation::Rotate, EGizmoOperation::Scale })
        {
            FGizmoRig Rig(FVector3(1.1f, 2.3f, 3.7f));
            Rig.Settings.Operation = Operation;
            Rig.Target.SetRotation(Math::Normalize(Math::AngleAxis(0.7f, FVector3(0.3f, 0.5f, 0.8f))));
            Rig.Target.SetScale(FVector3(0.3f, 1.7f, 2.9f));
            const FTransform Before = Rig.Target;

            Rig.GrabAt(Rig.PixelOn(EGizmoHandle::AxisX));
            ASSERT_TRUE(Rig.Gizmo.IsDragging());
            Rig.MoveTo(Rig.ScreenOf(Rig.Target.GetLocation()) + FVector2(140.0f, 60.0f));
            EXPECT_FALSE(SameBits(Rig.Target, Before));

            if (bRightClick)
            {
                ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, true);
            }
            else
            {
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
            }
            Rig.Frames(2);
            EXPECT_EQ(Rig.Canceled, 1);
            EXPECT_TRUE(SameBits(Rig.Target, Before));
            EXPECT_TRUE(Rig.Gizmo.IsAwaitingRelease());

            // Letting go is not a click on whatever is behind the gizmo, nor the start of another drag.
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            bool bSawRelease = false;
            for (int32 Frame = 0; Frame < 4; ++Frame)
            {
                Rig.Frame();
                if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                {
                    bSawRelease = true;
                    EXPECT_TRUE(Rig.Gizmo.OwnsMouse());
                    EXPECT_TRUE(Rig.Gizmo.IsAwaitingRelease());
                }
            }
            EXPECT_TRUE(bSawRelease);
            EXPECT_FALSE(Rig.Gizmo.IsAwaitingRelease());
            EXPECT_EQ(Rig.Began, 1);
            EXPECT_EQ(Rig.Ended, 0);
        }
    }
}

TEST(TransformGizmo, AGizmoThatStopsBeingShownLetsGoOfTheMouse)
{
    FGizmoRig Rig;
    Rig.MoveTo(Rig.PixelOn(EGizmoHandle::AxisX));
    ASSERT_TRUE(Rig.Gizmo.OwnsMouse());
    Rig.bShown = false;
    Rig.Frames(3);
    EXPECT_FALSE(Rig.Gizmo.OwnsMouse());
}

TEST(TransformGizmo, ADisabledGizmoOrAButtonAlreadyHeldNeverStartsADrag)
{
    FGizmoRig Rig;
    Rig.bEnabled = false;
    Rig.GrabAt(Rig.PixelOn(EGizmoHandle::AxisX));
    EXPECT_EQ(Rig.Began, 0);
    EXPECT_FALSE(Rig.Gizmo.OwnsMouse());
    Rig.Release();

    // A marquee dragged across the gizmo keeps the mouse, up to and including the frame it is let go.
    Rig.bEnabled = true;
    Rig.GrabAt(FVector2(200.0f, 200.0f));
    Rig.MoveTo(Rig.PixelOn(EGizmoHandle::AxisX));
    EXPECT_FALSE(Rig.Gizmo.OwnsMouse());
    EXPECT_EQ(Rig.Began, 0);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    Rig.Frame();
    ASSERT_TRUE(ImGui::IsMouseReleased(ImGuiMouseButton_Left));
    EXPECT_FALSE(Rig.Gizmo.OwnsMouse());
    Rig.Frame();
    EXPECT_TRUE(Rig.Gizmo.OwnsMouse());
}

TEST(TransformGizmo, TwoViewsKeepTheirOwnDrag)
{
    FGizmoRig Rig;
    FTransformGizmo Other;
    Rig.GrabAt(Rig.PixelOn(EGizmoHandle::AxisX));
    ASSERT_TRUE(Rig.Gizmo.IsDragging());

    Rig.BeginFrame();
    EXPECT_EQ(Other.Update(Rig.View, Rig.Target, Rig.Settings, true), EGizmoPhase::Idle);
    EXPECT_FALSE(Other.OwnsMouse());
    EXPECT_FALSE(Other.IsDragging());
    EXPECT_EQ(Rig.Gizmo.Update(Rig.View, Rig.Target, Rig.Settings, true), EGizmoPhase::Dragged);
    FImGuiTestHarness::EndFrame();
}

TEST(TransformGizmo, ACameraRidingAlongDoesNotAddItsOwnTravel)
{
    FGizmoRig Rig;
    const FVector3 Eye = Rig.View.CameraLocation;
    const FVector3 Held = Rig.PointOn(EGizmoHandle::AxisX);
    Rig.GrabAt(Rig.ScreenOf(Held));
    Rig.MoveTo(Rig.ScreenOf(Held + FVector3(0.5f, 0.0f, 0.0f)));
    const FVector3 Moved = Rig.Target.GetLocation();
    EXPECT_NEAR(Moved.x, 0.5f, 5e-3f);

    // The camera carries itself the same distance each frame while the mouse holds still.
    Rig.CameraRide = Moved;
    Rig.LookFrom(Eye + Moved, Moved);
    Rig.Frames(30);
    EXPECT_NEAR(Rig.Target.GetLocation().x, Moved.x, 1e-3f);
    Rig.Release();
}

namespace
{
    class FGizmoTestSceneTool : public FSceneEditorTool
    {
    public:
        LUMINA_EDITOR_TOOL(FGizmoTestSceneTool)

        explicit FGizmoTestSceneTool(CWorld* InWorld)
            : FSceneEditorTool(nullptr, "GizmoTest", InWorld)
        {}

        void OnInitialize() override {}

        using FSceneEditorTool::AddSelectedEntity;
        using FSceneEditorTool::CanUndo;
        using FSceneEditorTool::Gizmo;
        using FSceneEditorTool::GizmoDrag;
        using FSceneEditorTool::GizmoSettings;
        using FSceneEditorTool::TickSelectionGizmo;
        using FSceneEditorTool::Undo;

        void OnPlayEditEnd(bool bKeep) override { ++(bKeep ? PlayEditsKept : PlayEditsDropped); }

        int32 PlayEditsKept = 0;
        int32 PlayEditsDropped = 0;
    };

    CWorld* MakeWorld()
    {
        STransformComponent::StaticStruct();
        SNameComponent::StaticStruct();
        RegisterPendingTypes();
        return NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    }

    FTransform MakeTransform(const FVector3& Location, const FQuat& Rotation, const FVector3& Scale)
    {
        FTransform Transform(Location);
        Transform.SetRotation(Math::Normalize(Rotation));
        Transform.SetScale(Scale);
        return Transform;
    }

    FGizmoDelta MakeDelta(EGizmoOperation Operation, EGizmoSpace Space, const FTransform& Start)
    {
        return FGizmoDelta{ .Operation = Operation, .Space = Space, .Start = Start };
    }
}

TEST(EntityGizmoDrag, AChildSelectedWithItsParentMovesOnlyOnce)
{
    CWorld* World = MakeWorld();
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Parent = World->ConstructEntity("Parent");
    const ECS::FEntity Child = World->ConstructEntity("Child");
    World->SetEntityTransform(Child, FTransform(FVector3(0.0f, 2.0f, 0.0f)));
    ECS::Utils::ReparentEntity(Registry, Child, Parent, true);

    const ECS::FEntity Selected[] = { Child, Parent };
    FEntityGizmoDrag Drag;
    Drag.Begin(Registry, TSpan<const ECS::FEntity>(Selected, 2));
    FGizmoDelta Delta = MakeDelta(EGizmoOperation::Translate, EGizmoSpace::World, World->GetEntityTransform(Child));
    Delta.Translation = FVector3(3.0f, 0.0f, 0.0f);
    Drag.Apply(Registry, Delta);

    EXPECT_LT(Math::Length(World->GetEntityLocation(Parent) - FVector3(3.0f, 0.0f, 0.0f)), 1e-5f);
    EXPECT_LT(Math::Length(World->GetEntityLocation(Child) - FVector3(3.0f, 2.0f, 0.0f)), 1e-5f);
}

// Checked against the same change worked out one entity at a time, under turned and unevenly scaled parents.
TEST(EntityGizmoDrag, ManyEntitiesMatchTheChangeWorkedOutOneByOne)
{
    std::mt19937 Random(7);
    std::uniform_real_distribution<float> Spread(-20.0f, 20.0f);
    std::uniform_real_distribution<float> Angle(-3.0f, 3.0f);
    std::uniform_real_distribution<float> Size(0.3f, 3.0f);
    const auto RandomTransform = [&]
    {
        return MakeTransform(FVector3(Spread(Random), Spread(Random), Spread(Random)),
            Math::AngleAxis(Angle(Random), Math::Normalize(FVector3(Angle(Random), Angle(Random), Angle(Random) + 0.01f))),
            FVector3(Size(Random), Size(Random), Size(Random)));
    };

    CWorld* World = MakeWorld();
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    TVector<ECS::FEntity> Moved;
    for (int32 Index = 0; Index < 53; ++Index)
    {
        const ECS::FEntity Entity = World->ConstructEntity("Moved");
        if (Index % 3 != 0)
        {
            const ECS::FEntity Parent = World->ConstructEntity("Parent");
            Registry.Get<STransformComponent>(Parent).Transform = RandomTransform();
            ECS::Utils::ReparentEntity(Registry, Entity, Parent, false);
        }
        Registry.Get<STransformComponent>(Entity).Transform = RandomTransform();
        Moved.Add(Entity);
    }

    const FTransform Target = World->GetEntityTransform(Moved[4]);
    const FQuat Turn = Math::AngleAxis(0.8f, Math::Normalize(FVector3(0.3f, 0.9f, -0.2f)));
    const FVector3 Offset(1.5f, -2.5f, 4.0f);
    const FVector3 Factor(1.5f, 1.0f, 0.4f);

    TVector<FTransform> Locals;
    TVector<FTransform> Worlds;
    for (ECS::FEntity Entity : Moved)
    {
        Locals.Add(Registry.Get<ECS::Read<STransformComponent>>(Entity).Transform);
        Worlds.Add(World->GetEntityTransform(Entity));
    }

    FEntityGizmoDrag Drag;
    Drag.Begin(Registry, TSpan<const ECS::FEntity>(Moved.GetData(), Moved.Num()));
    for (EGizmoSpace Space : { EGizmoSpace::World, EGizmoSpace::Local })
    {
        for (EGizmoOperation Operation : { EGizmoOperation::Translate, EGizmoOperation::Rotate, EGizmoOperation::Scale })
        {
            FGizmoDelta Delta = MakeDelta(Operation, Space, Target);
            Delta.Translation = Operation == EGizmoOperation::Translate ? Offset : FVector3(0.0f);
            Delta.Rotation = Operation == EGizmoOperation::Rotate ? Turn : FQuat::Identity();
            Delta.Scale = Operation == EGizmoOperation::Scale ? Factor : FVector3(1.0f);
            Drag.Apply(Registry, Delta);

            const bool bTogether = Space == EGizmoSpace::World;
            const FQuat Axes = Target.GetRotation();
            for (int32 Index = 0; Index < Moved.Num(); ++Index)
            {
                const FTransform& Start = Worlds[Index];
                const FTransform Now = World->GetEntityTransform(Moved[Index]);
                const FTransform& Local = Registry.Get<ECS::Read<STransformComponent>>(Moved[Index]).Transform;
                const FVector3 FromPivot = Start.GetLocation() - Target.GetLocation();

                FVector3 Location = Start.GetLocation();
                FQuat LocalRotation = Locals[Index].GetRotation();
                FVector3 LocalScale = Locals[Index].GetScale();
                if (Operation == EGizmoOperation::Translate)
                {
                    Location += bTogether ? Offset : Start.GetRotation() * (Math::Conjugate(Axes) * Offset);
                }
                else if (Operation == EGizmoOperation::Rotate)
                {
                    const FQuat OwnTurn = Math::Conjugate(Axes) * Turn * Axes;
                    const FQuat ParentRotation = Start.GetRotation() * Math::Conjugate(Locals[Index].GetRotation());
                    LocalRotation = bTogether ? Math::Conjugate(ParentRotation) * Turn * Start.GetRotation() : LocalRotation * OwnTurn;
                    Location = bTogether ? Target.GetLocation() + Turn * FromPivot : Location;
                }
                else
                {
                    LocalScale *= Factor;
                    Location = bTogether ? Target.GetLocation() + Axes * ((Math::Conjugate(Axes) * FromPivot) * Factor) : Location;
                }

                EXPECT_LT(Math::Length(Now.GetLocation() - Location), 2e-3f) << ToString(Operation) << " entity " << Index;
                EXPECT_LT(AngleBetween(Local.GetRotation(), Math::Normalize(LocalRotation)), 2e-3f) << ToString(Operation) << " entity " << Index;
                EXPECT_LT(Math::Length(Local.GetScale() - LocalScale), 1e-4f) << ToString(Operation) << " entity " << Index;

                // Each tool leaves alone what it does not change, down to the last bit.
                if (Operation != EGizmoOperation::Rotate)
                {
                    EXPECT_EQ(Local.GetRotation(), Locals[Index].GetRotation());
                }
                if (Operation != EGizmoOperation::Scale)
                {
                    EXPECT_EQ(Local.GetScale(), Locals[Index].GetScale());
                }
            }

            Drag.Apply(Registry, MakeDelta(Operation, Space, Target));
            for (int32 Index = 0; Index < Moved.Num(); ++Index)
            {
                EXPECT_TRUE(SameBits(Registry.Get<ECS::Read<STransformComponent>>(Moved[Index]).Transform, Locals[Index]));
            }
        }
    }
}

TEST(EntityGizmoDrag, ScaleStopsShortOfZeroAndKeepsAMirroredAxisMirrored)
{
    CWorld* World = MakeWorld();
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Entity = World->ConstructEntity("Mirrored");
    const FTransform Start = MakeTransform(FVector3(0.0f), FQuat::Identity(), FVector3(0.01f, -0.01f, 0.0f));
    Registry.Get<STransformComponent>(Entity).Transform = Start;

    FEntityGizmoDrag Drag;
    Drag.Begin(Registry, TSpan<const ECS::FEntity>(&Entity, 1));
    FGizmoDelta Delta = MakeDelta(EGizmoOperation::Scale, EGizmoSpace::Local, Start);
    Delta.Scale = FVector3(0.001f, 0.001f, 1.0f);
    Drag.Apply(Registry, Delta);
    EXPECT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).Transform.GetScale(), FVector3(0.001f, -0.001f, 0.0f));
}

namespace
{
    // The gizmo of a scene tool with two entities selected, First being the one it sits on.
    struct FSceneRig : FGizmoRig
    {
        CWorld*             World = MakeWorld();
        ECS::FEntity        First = World->ConstructEntity("First");
        ECS::FEntity        Second = World->ConstructEntity("Second");
        FGizmoTestSceneTool Tool;

        explicit FSceneRig(EWorldType Type)
            : Tool(World)
        {
            bShown = false;
            FWorldTestAccess::SetWorldType(*World, Type);
            FWorldTestAccess::CreateSingletonEntity(*World);
            World->SetEntityTransform(Second, FTransform(FVector3(0.0f, 0.0f, 3.0f)));
            Tool.GizmoSettings.bSnap = false;
            Tool.AddSelectedEntity(Second);
            Tool.AddSelectedEntity(First);
        }

        void SceneFrames(int32 Count)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                BeginFrame();
                Tool.TickSelectionGizmo(Tool.Gizmo, View, true);
                FImGuiTestHarness::EndFrame();
            }
        }

        void SceneMouseTo(const FVector3& At)
        {
            PointAt(ScreenOf(At));
            SceneFrames(2);
        }

        void SceneLeftButton(bool bDown)
        {
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, bDown);
            SceneFrames(2);
        }

        void PressEscape()
        {
            ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
            SceneFrames(1);
            ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
            SceneFrames(1);
        }
    };
}

TEST(EntityGizmoDrag, ADragIsOneUndoStepAndACanceledOrUnmovedOneIsNone)
{
    FSceneRig Rig(EWorldType::Editor);
    const FVector3 Held = Rig.PointOn(EGizmoHandle::AxisX);

    Rig.SceneMouseTo(Held);
    Rig.SceneLeftButton(true);
    ASSERT_TRUE(Rig.Tool.GizmoDrag.IsOpen());
    Rig.SceneMouseTo(Held + FVector3(0.5f, 0.0f, 0.0f));
    EXPECT_TRUE(Rig.Tool.GizmoDrag.HasMoved());
    Rig.PressEscape();
    Rig.SceneLeftButton(false);
    EXPECT_FALSE(Rig.Tool.GizmoDrag.IsOpen());
    EXPECT_FALSE(Rig.Tool.CanUndo());
    EXPECT_EQ(Rig.World->GetEntityLocation(Rig.First), FVector3(0.0f));
    EXPECT_EQ(Rig.World->GetEntityLocation(Rig.Second), FVector3(0.0f, 0.0f, 3.0f));

    Rig.SceneMouseTo(Held);
    Rig.SceneLeftButton(true);
    Rig.SceneLeftButton(false);
    EXPECT_FALSE(Rig.Tool.GizmoDrag.IsOpen());
    EXPECT_FALSE(Rig.Tool.CanUndo());

    Rig.SceneLeftButton(true);
    Rig.SceneMouseTo(Held + FVector3(0.5f, 0.0f, 0.0f));
    Rig.SceneLeftButton(false);
    EXPECT_NEAR(Rig.World->GetEntityLocation(Rig.First).x, 0.5f, 1e-3f);
    EXPECT_NEAR(Rig.World->GetEntityLocation(Rig.Second).x, 0.5f, 1e-3f);
    EXPECT_EQ(Rig.World->GetEntityLocation(Rig.Second).z, 3.0f);
    ASSERT_TRUE(Rig.Tool.CanUndo());

    Rig.BeginFrame();
    Rig.Tool.Undo();
    FImGuiTestHarness::EndFrame();
    EXPECT_EQ(Rig.World->GetEntityLocation(Rig.First), FVector3(0.0f));
    EXPECT_EQ(Rig.World->GetEntityLocation(Rig.Second), FVector3(0.0f, 0.0f, 3.0f));
    EXPECT_FALSE(Rig.Tool.CanUndo());
}

// Kept, a canceled drag would copy wherever play had taken the entity back into the level.
TEST(EntityGizmoDrag, ADragCanceledDuringPlayIsNotCarriedBackToTheLevel)
{
    FSceneRig Rig(EWorldType::Game);
    const FVector3 Held = Rig.PointOn(EGizmoHandle::AxisX);

    Rig.SceneMouseTo(Held);
    Rig.SceneLeftButton(true);
    Rig.SceneMouseTo(Held + FVector3(0.5f, 0.0f, 0.0f));
    Rig.PressEscape();
    Rig.SceneLeftButton(false);
    EXPECT_EQ(Rig.Tool.PlayEditsKept, 0);
    EXPECT_EQ(Rig.Tool.PlayEditsDropped, 1);

    Rig.SceneMouseTo(Held);
    Rig.SceneLeftButton(true);
    Rig.SceneMouseTo(Held + FVector3(0.5f, 0.0f, 0.0f));
    Rig.SceneLeftButton(false);
    EXPECT_EQ(Rig.Tool.PlayEditsKept, 1);
    EXPECT_EQ(Rig.Tool.PlayEditsDropped, 1);
}
