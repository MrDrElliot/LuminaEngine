#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Core/Object/ObjectCore.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "UI/Tools/FSceneEditorTool.h"
#include "UI/Tools/WorldEditorTool.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/World.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    // Where the gizmo is drawn at a UI scale of one, from the top right of the viewport.
    constexpr float kMargin = 12.0f;
    constexpr float kBallRadius = 44.0f;
    constexpr float kAxisReach = 35.2f;
    constexpr float kButtonRadius = 13.75f;
    constexpr float kButtonGap = 6.0f;

    enum EButton : int32
    {
        Zoom,
        Pan,
        Projection,
    };

    class FViewGizmoTestTool : public FSceneEditorTool
    {
    public:
        LUMINA_EDITOR_TOOL(FViewGizmoTestTool)

        explicit FViewGizmoTestTool(CWorld* InWorld)
            : FSceneEditorTool(nullptr, "ViewGizmoTest", InWorld)
        {}

        void OnInitialize() override {}

        using FSceneEditorTool::ViewportPanel;
        using FSceneEditorTool::EditorEntity;
        using FSceneEditorTool::FocusViewportToEntity;
        using FSceneEditorTool::SetupWorldForTool;
    };

    class FFramingWorldTool : public FWorldEditorTool
    {
    public:
        explicit FFramingWorldTool(CWorld* InWorld)
            : FWorldEditorTool(nullptr, InWorld)
        {}

        void OnInitialize() override {}

        using FWorldEditorTool::EditorEntity;
        using FWorldEditorTool::FrameAllEntities;
        using FWorldEditorTool::SetupWorldForTool;
    };

    CWorld* MakeWorld()
    {
        STransformComponent::StaticStruct();
        SNameComponent::StaticStruct();
        SCameraComponent::StaticStruct();
        RegisterPendingTypes();
        CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        FWorldTestAccess::SetWorldType(*World, EWorldType::Editor);
        FWorldTestAccess::CreateSubsystem(*World, CCameraSubsystem::StaticClass());
        World->GetEntityRegistry().Ctx().Emplace<SCameraGlobalState>();
        return World;
    }

    // An editor viewport with nothing in it but the view gizmo, driven by queued mouse events.
    struct FViewGizmoRig
    {
        FImGuiTestHarness  Harness;
        CWorld*            World = MakeWorld();
        FViewGizmoTestTool Tool{ World };

        // The furthest the view turned in any one frame, in degrees.
        float SharpestTurn = 0.0f;

        FViewGizmoRig()
        {
            Tool.SetupWorldForTool();
            World->GetComponent<SCameraComponent>(Tool.EditorEntity).SetAspectRatio(FImGuiTestHarness::kDisplaySize.x / FImGuiTestHarness::kDisplaySize.y);
            Frames(2);
        }

        ~FViewGizmoRig() { FWorldTestAccess::DestroySubsystems(*World); }

        FTransform Camera() const { return World->GetComponent<ECS::Read<STransformComponent>>(Tool.EditorEntity).Transform; }
        FVector3   Forward() const { return Camera().GetRotation() * FVector3(0.0f, 0.0f, 1.0f); }
        FVector3   Up() const { return Camera().GetRotation() * FVector3(0.0f, 1.0f, 0.0f); }

        // A free camera has no target of its own, so the last thing focused sets how far off its pivot is.
        void LookFreely(const FVector3& From, const FVector3& At)
        {
            Tool.GetCamera().SetMode(EEditorCameraMode::Free);
            STransformComponent& Transform = World->GetComponent<STransformComponent>(Tool.EditorEntity);
            Transform.SetLocation(From);
            Transform.SetRotation(Math::FindLookAtRotation(At, From));
            Tool.GetCamera().SetFreePivot(At);
        }

        // Switching modes takes the orbit from where the camera already is.
        void Orbit(const FVector3& From, const FVector3& At)
        {
            LookFreely(From, At);
            Tool.GetCamera().SetOrbitTarget(At);
            Tool.GetCamera().SetMode(EEditorCameraMode::Orbit);
        }

        void Look(EEditorCameraMode Mode, const FVector3& From, const FVector3& At = FVector3(0.0f))
        {
            Mode == EEditorCameraMode::Orbit ? Orbit(From, At) : LookFreely(From, At);
        }

        void Frame()
        {
            const FQuat Before = Camera().GetRotation();
            FImGuiTestHarness::BeginFrame();
            Tool.ViewportPanel.bHovered = ImGui::IsWindowHovered();
            Tool.DrawViewGizmo(ImVec2(0.0f, 0.0f), FImGuiTestHarness::kDisplaySize);
            bSuppressesClicks = Tool.ShouldSuppressViewportClickInput();
            FImGuiTestHarness::EndFrame();

            const FQuat Turn = Math::Normalize(Math::Conjugate(Before) * Camera().GetRotation());
            const float HalfAngle = Math::Atan2(Math::Length(FVector3(Turn.x, Turn.y, Turn.z)), Math::Abs(Turn.w));
            SharpestTurn = Math::Max(SharpestTurn, 2.0f * Math::Degrees(HalfAngle));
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
            Mouse = At;
            ImGui::GetIO().AddMousePosEvent(At.x, At.y);
            Frames(2);
        }

        void Button(bool bDown)
        {
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, bDown);
            Frames(2);
        }

        // One pixel at a time, the way a hand moves a mouse.
        void DragSlowly(FVector2 Step, int32 Count)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                Mouse = Mouse + Step;
                ImGui::GetIO().AddMousePosEvent(Mouse.x, Mouse.y);
                Frame();
            }
        }

        void ClickAt(FVector2 At)
        {
            MoveTo(At);
            Button(true);
            Button(false);
        }

        static FVector2 Ball() { return FVector2(FImGuiTestHarness::kDisplaySize.x - kMargin - kBallRadius, kMargin + kBallRadius); }

        static FVector2 ButtonAt(EButton Which)
        {
            return Ball() + FVector2(kBallRadius - kButtonRadius, kBallRadius + kButtonGap + kButtonRadius + static_cast<float>(Which) * (2.0f * kButtonRadius + kButtonGap));
        }

        FVector2 HandleAt(const FVector3& Axis) const
        {
            const FQuat Rotation = Camera().GetRotation();
            const FVector2 OnScreen(Math::Dot(Axis, Rotation * FVector3(1.0f, 0.0f, 0.0f)), -Math::Dot(Axis, Rotation * FVector3(0.0f, 1.0f, 0.0f)));
            return Ball() + OnScreen * kAxisReach;
        }

        void Snap(const FVector3& Axis)
        {
            ClickAt(HandleAt(Axis));
            Frames(45);
        }

        FVector2 ScreenOf(const FVector3& Point) const
        {
            SCameraComponent Lens = World->GetComponent<ECS::Read<SCameraComponent>>(Tool.EditorEntity);
            Lens.SetView(Camera().GetLocation(), Forward(), Up());
            FVisualizerView View;
            View.SetFromCamera(Lens, ImVec2(0.0f, 0.0f), FImGuiTestHarness::kDisplaySize);
            ImVec2 Screen;
            EXPECT_TRUE(View.WorldToScreen(Point, Screen));
            return FVector2(Screen.x, Screen.y);
        }

        bool bSuppressesClicks = false;
        FVector2 Mouse = FVector2(0.0f);
    };

    class ViewGizmoModes : public testing::TestWithParam<EEditorCameraMode> {};
}

INSTANTIATE_TEST_SUITE_P(Camera, ViewGizmoModes, testing::Values(EEditorCameraMode::Free, EEditorCameraMode::Orbit),
    [](const testing::TestParamInfo<EEditorCameraMode>& Info) { return Info.param == EEditorCameraMode::Free ? "Free" : "Orbit"; });

TEST_P(ViewGizmoModes, ClickingAnyAxisLooksStraightDownIt)
{
    const FVector3 Target(4.0f, 2.0f, -3.0f);
    for (int32 Index = 0; Index < 6; ++Index)
    {
        FViewGizmoRig Rig;
        Rig.Look(GetParam(), Target + FVector3(5.0f, 4.0f, -7.0f), Target);
        const float Distance = Math::Distance(Rig.Camera().GetLocation(), Target);

        FVector3 Axis(0.0f);
        Axis[Index / 2] = Index % 2 == 0 ? 1.0f : -1.0f;
        Rig.Snap(Axis);

        EXPECT_LT(Math::Length(Rig.Forward() + Axis), 1e-3f) << "axis " << Index;
        EXPECT_LT(Math::Length(Rig.Camera().GetLocation() - (Target + Axis * Distance)), 1e-2f) << "axis " << Index;
    }
}

TEST_P(ViewGizmoModes, SnappingTurnsTheViewSmoothly)
{
    for (const FVector3& From : { FVector3(5.0f, 4.0f, -7.0f), FVector3(0.5f, 4.0f, 8.0f), FVector3(-6.0f, 1.0f, 2.0f) })
    {
        for (const FVector3& Axis : { FVector3(0.0f, 1.0f, 0.0f), FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f) })
        {
            FViewGizmoRig Rig;
            Rig.Look(GetParam(), From);
            Rig.SharpestTurn = 0.0f;
            Rig.Snap(Axis);
            EXPECT_LT(Rig.SharpestTurn, 15.0f) << "from " << From.x << " to axis " << Axis.x << Axis.y << Axis.z;
        }
    }
}

TEST_P(ViewGizmoModes, TheTopViewHasXToTheRightAndZUp)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    Rig.Snap(FVector3(0.0f, 1.0f, 0.0f));
    EXPECT_LT(Math::Length(Rig.Up() - FVector3(0.0f, 0.0f, 1.0f)), 1e-2f);
}

TEST_P(ViewGizmoModes, ASlowDragTiltsOutOfTheTopView)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    Rig.Snap(FVector3(0.0f, 1.0f, 0.0f));

    Rig.MoveTo(FViewGizmoRig::Ball() + FVector2(-14.0f, -14.0f));
    Rig.Button(true);
    Rig.DragSlowly(FVector2(0.0f, -1.0f), 60);
    Rig.Button(false);
    EXPECT_GT(Rig.Forward().y, -0.97f);
}

// The front of the scene goes the way the cursor does, as it does for the camera's own orbit drag.
TEST_P(ViewGizmoModes, TheSceneTurnsWithTheCursor)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    const FVector3 InFront = Rig.Forward() * -1.0f;
    const FVector2 Before = Rig.ScreenOf(InFront);

    Rig.MoveTo(FViewGizmoRig::Ball() + FVector2(-14.0f, 0.0f));
    Rig.Button(true);
    Rig.DragSlowly(FVector2(1.0f, 1.0f), 25);
    const FVector2 After = Rig.ScreenOf(InFront);
    EXPECT_GT(After.x, Before.x + 5.0f);
    EXPECT_GT(After.y, Before.y + 5.0f);
    EXPECT_LT(Math::Length(Rig.ScreenOf(FVector3(0.0f)) - FVector2(640.0f, 360.0f)), 0.1f);
}

TEST_P(ViewGizmoModes, PanningKeepsTheSceneUnderTheCursor)
{
    for (const bool bOrthographic : { false, true })
    {
        FViewGizmoRig Rig;
        Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
        if (bOrthographic)
        {
            Rig.World->GetComponent<SCameraComponent>(Rig.Tool.EditorEntity).SetOrthographic(3.0f);
            Rig.Tool.GetCamera().SetOrthographic(true);
        }

        const FVector2 Before = Rig.ScreenOf(FVector3(0.0f));
        Rig.MoveTo(FViewGizmoRig::ButtonAt(Pan));
        Rig.Button(true);
        Rig.DragSlowly(FVector2(-3.0f, 2.0f), 40);
        const FVector2 Moved = Rig.ScreenOf(FVector3(0.0f)) - Before;
        EXPECT_NEAR(Moved.x, -120.0f, 1.0f) << (bOrthographic ? "orthographic" : "perspective");
        EXPECT_NEAR(Moved.y, 80.0f, 1.0f) << (bOrthographic ? "orthographic" : "perspective");
    }
}

TEST_P(ViewGizmoModes, ZoomingInAndBackOutReturnsToTheSameDistance)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    const float Before = Math::Length(Rig.Camera().GetLocation());

    Rig.MoveTo(FViewGizmoRig::ButtonAt(Zoom));
    Rig.Button(true);
    Rig.DragSlowly(FVector2(0.0f, -4.0f), 20);
    EXPECT_LT(Math::Length(Rig.Camera().GetLocation()), Before * 0.8f);
    Rig.DragSlowly(FVector2(0.0f, 4.0f), 20);
    EXPECT_NEAR(Math::Length(Rig.Camera().GetLocation()), Before, 1e-3f);
}

// Letting go over the gizmo ends what was started on the scene, such as a box selection, and is not a click on an axis.
TEST_P(ViewGizmoModes, ADragFromTheSceneMayEndOverTheGizmo)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    const FVector3 Before = Rig.Forward();
    const FVector2 Handle = Rig.HandleAt(FVector3(1.0f, 0.0f, 0.0f));

    Rig.MoveTo(FVector2(400.0f, 400.0f));
    Rig.Button(true);
    Rig.MoveTo(Handle);
    EXPECT_FALSE(Rig.bSuppressesClicks);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    Rig.Frame();
    EXPECT_FALSE(Rig.bSuppressesClicks);
    Rig.Frames(45);
    EXPECT_LT(Math::Length(Rig.Forward() - Before), 1e-5f);
}

TEST_P(ViewGizmoModes, HoveringTheGizmoKeepsClicksOffTheScene)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    Rig.MoveTo(FVector2(400.0f, 400.0f));
    EXPECT_FALSE(Rig.bSuppressesClicks);
    for (const FVector2& At : { FViewGizmoRig::Ball(), FViewGizmoRig::ButtonAt(Zoom), FViewGizmoRig::ButtonAt(Pan), FViewGizmoRig::ButtonAt(Projection) })
    {
        Rig.MoveTo(At);
        EXPECT_TRUE(Rig.bSuppressesClicks);
    }

    // The corner of the square around the ball belongs to the scene.
    Rig.MoveTo(FViewGizmoRig::Ball() + FVector2(-40.0f, -40.0f));
    EXPECT_FALSE(Rig.bSuppressesClicks);
}

TEST_P(ViewGizmoModes, DraggingFromAnAxisTurnsTheViewInsteadOfSnapping)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    const FVector3 Before = Rig.Forward();
    Rig.MoveTo(Rig.HandleAt(FVector3(0.0f, 0.0f, -1.0f)));
    Rig.Button(true);
    Rig.DragSlowly(FVector2(-1.0f, 0.0f), 40);
    const FVector3 Turned = Rig.Forward();
    EXPECT_GT(Math::Length(Turned - Before), 0.1f);
    Rig.Button(false);
    Rig.Frames(45);
    EXPECT_LT(Math::Length(Rig.Forward() - Turned), 1e-4f);
}

TEST_P(ViewGizmoModes, ClickingTheAxisInViewLooksFromTheOtherSide)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    Rig.Snap(FVector3(1.0f, 0.0f, 0.0f));
    Rig.SharpestTurn = 0.0f;
    Rig.Snap(FVector3(1.0f, 0.0f, 0.0f));
    EXPECT_LT(Math::Length(Rig.Forward() - FVector3(1.0f, 0.0f, 0.0f)), 1e-3f);
    EXPECT_LT(Rig.SharpestTurn, 15.0f);
}

// The second press lands on a ball that is already turning, with other axes under the cursor by then.
TEST_P(ViewGizmoModes, DoubleClickingAnAxisStillGetsThere)
{
    for (const FVector3& Axis : { FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, -1.0f) })
    {
        FViewGizmoRig Rig;
        Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
        Rig.ClickAt(Rig.HandleAt(Axis));
        Rig.Frames(9);
        Rig.Button(true);
        Rig.DragSlowly(FVector2(1.0f, 0.0f), 2);
        Rig.Button(false);
        Rig.Frames(45);
        EXPECT_LT(Math::Length(Rig.Forward() + Axis), 1e-3f) << "axis " << Axis.x << Axis.y << Axis.z;
    }
}

TEST_P(ViewGizmoModes, TheProjectionButtonIsPressedByTheMouseAlone)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    Rig.ClickAt(FViewGizmoRig::ButtonAt(Projection));
    EXPECT_TRUE(Rig.Tool.GetCamera().IsOrthographic());

    // Space changes the gizmo tool in a viewport, and must not press the last button clicked as well.
    Rig.MoveTo(FVector2(400.0f, 400.0f));
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    for (const bool bDown : { true, false, true, false })
    {
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Space, bDown);
        Rig.Frames(2);
    }
    EXPECT_TRUE(Rig.Tool.GetCamera().IsOrthographic());
}

TEST_P(ViewGizmoModes, FocusingTakesOverFromASnap)
{
    FViewGizmoRig Rig;
    Rig.Look(GetParam(), FVector3(5.0f, 4.0f, -7.0f));
    Rig.ClickAt(Rig.HandleAt(FVector3(0.0f, 0.0f, -1.0f)));
    Rig.Frames(3);
    Rig.Tool.GetCamera().FocusOn(FVector3(0.0f));
    Rig.Frame();
    EXPECT_TRUE(Rig.Tool.GetCamera().IsGliding());
}

TEST_P(ViewGizmoModes, FramingSetsTheDistanceBySize)
{
    FViewGizmoRig Rig;
    FEditorCamera& Camera = Rig.Tool.GetCamera();
    for (const float HalfSize : { 0.1f, 10.0f })
    {
        Rig.Look(GetParam(), FVector3(0.0f, 1.25f, 3.25f));
        Camera.FrameOrbit(SAABB(FVector3(-HalfSize), FVector3(HalfSize)));

        const float Radius   = Math::Length(FVector3(HalfSize));
        const float Distance = Math::Length(Rig.Camera().GetLocation());
        EXPECT_NEAR(Distance, Camera.GetFramingDistance(Radius), Radius * 1.0e-3f);
        EXPECT_GT(Distance, Radius);
    }
}

TEST(ViewGizmo, FocusingFromTheTopViewKeepsLookingDown)
{
    FViewGizmoRig Rig;
    Rig.LookFreely(FVector3(5.0f, 4.0f, -7.0f), FVector3(0.0f));
    Rig.Snap(FVector3(0.0f, 1.0f, 0.0f));
    const FQuat Before = Rig.Camera().GetRotation();

    const ECS::FEntity Entity = Rig.World->ConstructEntity("Focused", FTransform(FVector3(20.0f, 0.0f, 0.0f)));
    Rig.Tool.FocusViewportToEntity(Entity);
    ASSERT_TRUE(Rig.Tool.GetCamera().IsGliding());
    Rig.Tool.GetCamera().Tick(10.0, {});
    EXPECT_FALSE(Rig.Tool.GetCamera().IsGliding());
    EXPECT_GT(Math::Abs(Math::Dot(Before, Rig.Camera().GetRotation())), 0.9999f);
}

// Nothing to fly into under a parallel projection, so the view narrows and the camera stays where it is.
TEST(ViewGizmo, ZoomingAnOrthographicFreeViewNarrowsIt)
{
    FViewGizmoRig Rig;
    Rig.LookFreely(FVector3(5.0f, 4.0f, -7.0f), FVector3(0.0f));
    Rig.Tool.GetCamera().SetOrthographic(true);
    const FVector3 Before = Rig.Camera().GetLocation();
    const float Width = Rig.Tool.GetCamera().GetViewDistance();

    Rig.MoveTo(FViewGizmoRig::ButtonAt(Zoom));
    Rig.Button(true);
    Rig.DragSlowly(FVector2(0.0f, -4.0f), 20);
    EXPECT_LT(Rig.Tool.GetCamera().GetViewDistance(), Width * 0.8f);
    EXPECT_LT(Math::Length(Rig.Camera().GetLocation() - Before), 1e-3f);
}

TEST(OrbitView, AgreesWithLookingAtTheTarget)
{
    for (float Yaw = -170.0f; Yaw < 180.0f; Yaw += 35.0f)
    {
        for (float Pitch = -85.0f; Pitch < 90.0f; Pitch += 17.0f)
        {
            const FOrbitView View = { .Target = FVector3(3.0f, -2.0f, 8.0f), .Distance = 6.0f, .Yaw = Yaw, .Pitch = Pitch };
            const FVector3 Direction(Math::Cos(Math::Radians(Pitch)) * Math::Sin(Math::Radians(Yaw)), Math::Sin(Math::Radians(Pitch)), Math::Cos(Math::Radians(Pitch)) * Math::Cos(Math::Radians(Yaw)));
            EXPECT_LT(Math::Distance(View.GetLocation(), View.Target + Direction * View.Distance), 1e-4f);

            const FQuat LookAt = Math::FindLookAtRotation(View.Target, View.GetLocation());
            EXPECT_GT(Math::Abs(Math::Dot(LookAt, View.GetRotation())), 0.99999f) << Yaw << " " << Pitch;
        }
    }
}

TEST(OrbitView, ReadsBackTheCameraItPlacedEvenStraightUpAndDown)
{
    for (const float Pitch : { -90.0f, -89.95f, -40.0f, 0.0f, 25.0f, 89.95f, 90.0f })
    {
        for (float Yaw = -165.0f; Yaw < 180.0f; Yaw += 30.0f)
        {
            const FOrbitView View = { .Target = FVector3(3.0f, -2.0f, 8.0f), .Distance = 6.0f, .Yaw = Yaw, .Pitch = Pitch };
            for (const FOrbitView& Read : { FOrbitView::FromCamera(View.GetLocation(), View.GetRotation(), View.Distance),
                                            FOrbitView::Around(View.Target, View.GetLocation(), View.GetRotation()) })
            {
                EXPECT_LT(Math::Distance(Read.Target, View.Target), 1e-4f) << Yaw << " " << Pitch;
                EXPECT_NEAR(Read.Distance, View.Distance, 1e-4f) << Yaw << " " << Pitch;
                EXPECT_GT(Math::Abs(Math::Dot(Read.GetRotation(), View.GetRotation())), 0.99999f) << Yaw << " " << Pitch;
            }
        }
    }
}

TEST(EditorCamera, FramingEverythingKeepsTheViewTurnedAsItWas)
{
    CWorld* World = MakeWorld();
    {
        FFramingWorldTool Tool(World);
        Tool.SetupWorldForTool();
        World->ConstructEntity("Left", FTransform(FVector3(20.0f, 0.0f, 5.0f)));
        World->ConstructEntity("Right", FTransform(FVector3(32.0f, 0.0f, 9.0f)));

        for (const float Pitch : { -90.0f, -30.0f, 0.0f, 60.0f, 90.0f })
        {
            for (float Yaw = -150.0f; Yaw < 180.0f; Yaw += 60.0f)
            {
                const FQuat Before = FOrbitView{ .Yaw = Yaw, .Pitch = Pitch }.GetRotation();
                World->GetComponent<STransformComponent>(Tool.EditorEntity).SetRotation(Before);
                Tool.FrameAllEntities();

                const FTransform After = World->GetComponent<ECS::Read<STransformComponent>>(Tool.EditorEntity).Transform;
                const FVector3 ToCenter = Math::Normalize(FVector3(26.0f, 0.0f, 7.0f) - After.GetLocation());
                EXPECT_GT(Math::Abs(Math::Dot(Before, After.GetRotation())), 0.9999f) << Yaw << " " << Pitch;
                EXPECT_GT(Math::Dot(After.GetForward(), ToCenter), 0.9999f) << Yaw << " " << Pitch;
            }
        }
    }
    FWorldTestAccess::DestroySubsystems(*World);
}
