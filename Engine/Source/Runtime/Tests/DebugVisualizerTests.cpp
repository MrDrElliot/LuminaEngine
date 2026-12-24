#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "World/World.h"
#include "World/Entity/Components/DebugVisualizerComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/DebugDrawSystem.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr float kStep  = 1.0f / 60.0f;
    constexpr float kSpeed = 4.0f;

    struct FVisualizerWorld
    {
        TStrongObjectPtr<CWorld> World;
        ECS::FEntity Entity;

        FVisualizerWorld()
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("DebugVisualizerTestWorld"), FGuid::New(), OF_Transient);
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());
            FWorldTestAccess::KeepOnlySystems(*World, { "CDebugVisualizerSystem" });

            ECS::FRegistry& Registry = World->GetEntityRegistry();
            Entity = Registry.Create();
            Registry.Emplace<STransformComponent>(Entity);
            Registry.Emplace<SDebugVisualizerComponent>(Entity).Parts = EDebugEntityParts::Velocity | EDebugEntityParts::Trail;

            // No camera in a test, so the view the debug draw system would publish is set by hand.
            FDebugDrawState* Existing = Registry.Ctx().Find<FDebugDrawState>();
            FDebugDrawState& State = Existing != nullptr ? *Existing : Registry.Ctx().Emplace<FDebugDrawState>();
            State.Views.Add({ .Overlays = ESceneOverlay::World });
            State.bCullSources = false;
        }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        const SDebugVisualizerComponent& Visualizer() const { return Registry().Get<SDebugVisualizerComponent>(Entity); }

        void Tick(const FVector3& Location, float DeltaTime = kStep) const
        {
            Registry().Get<STransformComponent>(Entity).SetLocation(Location);
            FWorldTestAccess::TickStage(*World, EUpdateStage::FrameEnd, DeltaTime);
        }
    };
}

TEST(DebugVisualizer, MeasuresVelocityFromMovement)
{
    FVisualizerWorld Test;
    for (int32 Frame = 0; Frame < 120; ++Frame)
    {
        Test.Tick(FVector3(kSpeed * kStep * (float)Frame, 0.0f, 0.0f));
    }

    EXPECT_NEAR(Test.Visualizer().Velocity.x, kSpeed, 0.01f);
    EXPECT_NEAR(Test.Visualizer().Velocity.y, 0.0f, 0.01f);
}

TEST(DebugVisualizer, TrailKeepsOnlyItsWindow)
{
    FVisualizerWorld Test;
    for (int32 Frame = 0; Frame < 600; ++Frame)
    {
        Test.Tick(FVector3(kSpeed * kStep * (float)Frame, 0.0f, 0.0f));
    }

    const SDebugVisualizerComponent& Visualizer = Test.Visualizer();
    const int32 MaxPoints = (int32)(Visualizer.TrailSeconds / SDebugVisualizerComponent::kTrailInterval);
    ASSERT_GT(Visualizer.Trail.Num(), MaxPoints / 2);
    EXPECT_LE(Visualizer.Trail.Num(), MaxPoints);

    const float Covered = Visualizer.Trail.Last().x - Visualizer.Trail[0].x;
    EXPECT_NEAR(Covered, kSpeed * Visualizer.TrailSeconds, kSpeed * 0.2f);
}

TEST(DebugVisualizer, ATeleportRestartsTheTrailAndVelocity)
{
    FVisualizerWorld Test;
    for (int32 Frame = 0; Frame < 60; ++Frame)
    {
        Test.Tick(FVector3(kSpeed * kStep * (float)Frame, 0.0f, 0.0f));
    }
    ASSERT_GT(Test.Visualizer().Trail.Num(), 2);

    Test.Tick(FVector3(500.0f, 0.0f, 0.0f), 1.0f);

    EXPECT_EQ(Test.Visualizer().Velocity, FVector3(0.0f));
    EXPECT_LE(Test.Visualizer().Trail.Num(), 1);
}

TEST(DebugDrawViews, ASourceDrawsOnlyForAViewThatShowsItsOverlayAndCanSeeIt)
{
    const FVector3 Up(0.0f, 1.0f, 0.0f);
    const auto LookingAlong = [&Up](const FVector3& Direction) { return FViewVolume(60.0f, 1.0f).SetView(FVector3(0.0f), Direction, Up).GetFrustum(); };

    FDebugDrawState State;
    State.Views.Add({ LookingAlong(FVector3(0.0f, 0.0f, 1.0f)), FVector3(0.0f), ESceneOverlay::World });
    State.Views.Add({ LookingAlong(FVector3(0.0f, 0.0f, -1.0f)), FVector3(0.0f), ESceneOverlay::World | ESceneOverlay::Collision });

    const FVector3 Ahead(0.0f, 0.0f, 20.0f);
    const FVector3 Behind(0.0f, 0.0f, -20.0f);
    EXPECT_TRUE(DebugDraw::ShouldDraw(State, ESceneOverlay::World, Ahead, 1.0f));
    EXPECT_TRUE(DebugDraw::ShouldDraw(State, ESceneOverlay::World, Behind, 1.0f));
    EXPECT_FALSE(DebugDraw::ShouldDraw(State, ESceneOverlay::Collision, Ahead, 1.0f));
    EXPECT_TRUE(DebugDraw::ShouldDraw(State, ESceneOverlay::Collision, Behind, 1.0f));
    EXPECT_FALSE(DebugDraw::ShouldDraw(State, ESceneOverlay::Navigation, Behind, 1.0f));

    EXPECT_TRUE(State.Shows(ESceneOverlay::Collision));
    EXPECT_FALSE(State.Shows(ESceneOverlay::Navigation));
    State.bEnabled = false;
    EXPECT_FALSE(State.Shows(ESceneOverlay::World));
}

TEST(DebugDrawViews, DetailFollowsTheNearestViewThatShowsTheOverlay)
{
    FDebugDrawState State;
    State.Views.Add({ .Origin = FVector3(1.0f, 0.0f, 0.0f), .Overlays = ESceneOverlay::World });
    State.Views.Add({ .Origin = FVector3(30.0f, 0.0f, 0.0f), .Overlays = ESceneOverlay::Skeletons });
    State.Views.Add({ .Origin = FVector3(50.0f, 0.0f, 0.0f), .Overlays = ESceneOverlay::Skeletons });
    EXPECT_FLOAT_EQ(DebugDraw::GetViewDistance(State, ESceneOverlay::Skeletons, FVector3(0.0f)), 30.0f);
}
