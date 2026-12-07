#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Tools/ComponentVisualizers/ComponentVisualizer.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/SplineComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/ECS/Registry.h"

using namespace Lumina;

namespace
{
    struct FSplineRig
    {
        FImGuiTestHarness           Harness;
        ECS::FRegistry              Registry;
        ECS::FEntity                Entity;
        SCameraComponent            Camera;
        FVisualizerInteractionState State;
        TStrongObjectPtr<CComponentVisualizer_Spline> Visualizer;

        FSplineRig()
        {
            Entity = Registry.Create();
            SSplineComponent& Spline = Registry.Emplace<SSplineComponent>(Entity);
            for (const FVector3& Location : { FVector3(-20.0f, 0.0f, 0.0f), FVector3(0.0f, 0.0f, 6.0f), FVector3(20.0f, 0.0f, 0.0f) })
            {
                Spline.Points.EmplaceGetRef().Location = Location;
            }
            Spline.UpdateTangents();
            Registry.Emplace<SGlobalTransformComponent>(Entity).Transform.SetLocation(FVector3(4000.0f, 40.0f, -120.0f));

            const FVector3 Eye(4010.0f, 75.0f, -190.0f);
            Camera.SetAspectRatio(FImGuiTestHarness::kDisplaySize.x / FImGuiTestHarness::kDisplaySize.y);
            Camera.SetView(Eye, Math::Normalize(FVector3(4000.0f, 40.0f, -120.0f) - Eye), FVector3(0.0f, 1.0f, 0.0f));
            Visualizer = NewObject<CComponentVisualizer_Spline>();
        }

        SSplineComponent& Spline() { return Registry.Get<SSplineComponent>(Entity); }

        FVector3 PointWorld(int32 Index)
        {
            return Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity).Transform.TransformPosition(Spline().Points[Index].Location);
        }

        ImVec2 ScreenOf(const FVector3& World)
        {
            FVisualizerView View;
            View.SetFromCamera(Camera, ImVec2(0.0f, 0.0f), FImGuiTestHarness::kDisplaySize);
            ImVec2 Screen;
            EXPECT_TRUE(View.WorldToScreen(World, Screen));
            return Screen;
        }

        void Frame()
        {
            FImGuiTestHarness::BeginFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(FImGuiTestHarness::kDisplaySize);
            ImGui::Begin("Viewport", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);

            State.BeginPass();
            FComponentVisualizerContext Context(State, nullptr);
            Context.Registry = &Registry;
            Context.DrawList = ImGui::GetWindowDrawList();
            Context.View.SetFromCamera(Camera, ImVec2(0.0f, 0.0f), FImGuiTestHarness::kDisplaySize);
            Context.bViewportHovered = true;
            Context.bInputEnabled    = true;
            Context.SetTarget(Entity, SSplineComponent::StaticStruct());
            Visualizer->DrawVisualization(Context);
            Context.FinishPass();

            ImGui::End();
            FImGuiTestHarness::EndFrame();
        }

        void Frames(int32 Count)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                Frame();
            }
        }
    };
}

TEST(SplineVisualizer, AHeldPointStaysPutUntilTheMouseMovesThenFollowsIt)
{
    FSplineRig Rig;

    const FVector3 Start = Rig.PointWorld(1);
    const ImVec2   Grab  = Rig.ScreenOf(Start);
    ImGui::GetIO().AddMousePosEvent(Grab.x, Grab.y);
    Rig.Frames(3);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    Rig.Frames(8);

    EXPECT_TRUE(Rig.State.IsDragging());
    EXPECT_LT(Math::Length(Rig.PointWorld(1) - Start), 1e-3f);

    const ImVec2 Target(Grab.x + 60.0f, Grab.y - 25.0f);
    ImGui::GetIO().AddMousePosEvent(Target.x, Target.y);
    Rig.Frames(4);

    const ImVec2 Now = Rig.ScreenOf(Rig.PointWorld(1));
    EXPECT_NEAR(Now.x, Target.x, 1.5f);
    EXPECT_NEAR(Now.y, Target.y, 1.5f);

    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    Rig.Frames(2);
    EXPECT_FALSE(Rig.State.IsDragging());
}

TEST(SplineVisualizer, ASelectedPointDraggedAgainStillFollowsTheMouse)
{
    FSplineRig Rig;

    const ImVec2 Grab = Rig.ScreenOf(Rig.PointWorld(1));
    ImGui::GetIO().AddMousePosEvent(Grab.x, Grab.y);
    Rig.Frames(3);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    Rig.Frames(2);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    Rig.Frames(3);

    const FVector3 Start = Rig.PointWorld(1);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    Rig.Frames(8);
    EXPECT_LT(Math::Length(Rig.PointWorld(1) - Start), 1e-3f);

    const ImVec2 Target(Grab.x - 45.0f, Grab.y + 30.0f);
    ImGui::GetIO().AddMousePosEvent(Target.x, Target.y);
    Rig.Frames(4);
    const ImVec2 Now = Rig.ScreenOf(Rig.PointWorld(1));
    EXPECT_NEAR(Now.x, Target.x, 1.5f);
    EXPECT_NEAR(Now.y, Target.y, 1.5f);
}
