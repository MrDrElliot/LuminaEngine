#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "World/World.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/SplineComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/SplineSubsystem.h"

using namespace Lumina;

namespace
{
    class SplineSubsystem : public testing::Test
    {
    protected:

        void SetUp() override
        {
            STransformComponent::StaticStruct();
            SNameComponent::StaticStruct();
            SSplineComponent::StaticStruct();
            RegisterPendingTypes();
            World = TStrongObjectPtr<CWorld>(NewObject<CWorld>(nullptr, FName("SplineSubsystemWorld"), FGuid::New(), OF_Transient));
            Splines = World->EnsureSubsystem<CSplineSubsystem>();
            ASSERT_NE(Splines, nullptr);
        }

        ECS::FEntity MakeSpline(std::initializer_list<FVector3> Locations, bool bClosedLoop)
        {
            const ECS::FEntity Entity = World->ConstructEntity("Spline");
            SSplineComponent& Spline = World->GetEntityRegistry().Emplace<SSplineComponent>(Entity);
            for (const FVector3& Location : Locations)
            {
                SSplinePoint& Point = Spline.Points.EmplaceGetRef();
                Point.Location = Location;
                Point.TangentMode = ESplineTangentMode::Linear;
            }
            Spline.bClosedLoop = bClosedLoop;
            Spline.UpdateTangents();
            return Entity;
        }

        static void ExpectNear(const FVector3& Actual, const FVector3& Expected, float Tolerance = 0.05f)
        {
            EXPECT_NEAR(Actual.x, Expected.x, Tolerance);
            EXPECT_NEAR(Actual.y, Expected.y, Tolerance);
            EXPECT_NEAR(Actual.z, Expected.z, Tolerance);
        }

        TStrongObjectPtr<CWorld> World;
        CSplineSubsystem* Splines = nullptr;
    };
}

TEST_F(SplineSubsystem, AStraightSplineSamplesByDistance)
{
    const ECS::FEntity Line = MakeSpline({ FVector3(0.0f), FVector3(0.0f, 0.0f, 10.0f), FVector3(0.0f, 0.0f, 20.0f) }, false);
    EXPECT_NEAR(Splines->GetLength(Line), 20.0f, 0.05f);
    ExpectNear(Splines->GetLocationAtDistance(Line, 5.0f), FVector3(0.0f, 0.0f, 5.0f));
    ExpectNear(Splines->GetDirectionAtDistance(Line, 12.0f), FVector3(0.0f, 0.0f, 1.0f), 0.01f);
    // An open spline clamps a distance past its end.
    ExpectNear(Splines->GetLocationAtDistance(Line, 30.0f), FVector3(0.0f, 0.0f, 20.0f));
}

TEST_F(SplineSubsystem, PointScaleIsInterpolatedByDistance)
{
    const ECS::FEntity Line = MakeSpline({ FVector3(0.0f), FVector3(0.0f, 0.0f, 10.0f) }, false);
    SSplineComponent& Spline = World->GetEntityRegistry().Get<SSplineComponent>(Line);
    Spline.Points[0].Scale = FVector3(2.0f);
    Spline.Points[1].Scale = FVector3(6.0f);
    EXPECT_NEAR(Splines->GetScaleAtDistance(Line, 5.0f).x, 4.0f, 0.1f);
}

TEST_F(SplineSubsystem, AClosedLoopWrapsAnyDistance)
{
    const ECS::FEntity Square = MakeSpline({ FVector3(0.0f), FVector3(10.0f, 0.0f, 0.0f), FVector3(10.0f, 0.0f, 10.0f), FVector3(0.0f, 0.0f, 10.0f) }, true);
    ASSERT_TRUE(Splines->IsClosedLoop(Square));
    EXPECT_NEAR(Splines->GetLength(Square), 40.0f, 0.1f);
    ExpectNear(Splines->GetLocationAtDistance(Square, 45.0f), Splines->GetLocationAtDistance(Square, 5.0f));
    ExpectNear(Splines->GetLocationAtDistance(Square, -5.0f), FVector3(0.0f, 0.0f, 5.0f), 0.1f);
}

TEST_F(SplineSubsystem, TheClosestDistanceIsFoundWholeOrNearAHint)
{
    const ECS::FEntity Square = MakeSpline({ FVector3(0.0f), FVector3(10.0f, 0.0f, 0.0f), FVector3(10.0f, 0.0f, 10.0f), FVector3(0.0f, 0.0f, 10.0f) }, true);
    EXPECT_NEAR(Splines->FindDistanceClosestTo(Square, FVector3(7.0f, 1.0f, -0.5f)), 7.0f, 0.1f);
    EXPECT_NEAR(Splines->FindDistanceClosestTo(Square, FVector3(10.5f, 0.0f, 4.0f)), 14.0f, 0.1f);

    // Searching near the start of the loop finds a point just before it through the wrap.
    EXPECT_NEAR(Splines->FindDistanceClosestToNear(Square, FVector3(-0.5f, 0.0f, 2.0f), 1.0f, 5.0f), 38.0f, 0.1f);
}

TEST_F(SplineSubsystem, EditingOrMovingASplineRebuildsItsTable)
{
    const ECS::FEntity Line = MakeSpline({ FVector3(0.0f), FVector3(0.0f, 0.0f, 10.0f) }, false);
    ASSERT_NEAR(Splines->GetLength(Line), 10.0f, 0.05f);

    SSplineComponent& Spline = World->GetEntityRegistry().Get<SSplineComponent>(Line);
    Spline.Points[1].Location = FVector3(0.0f, 0.0f, 25.0f);
    Spline.UpdateTangents();
    EXPECT_NEAR(Splines->GetLength(Line), 25.0f, 0.05f);

    World->SetEntityLocation(Line, FVector3(3.0f, 0.0f, 0.0f));
    ExpectNear(Splines->GetLocationAtDistance(Line, 0.0f), FVector3(3.0f, 0.0f, 0.0f));
}

TEST_F(SplineSubsystem, AnEntityWithoutASplineAnswersNeutrally)
{
    const ECS::FEntity Empty = World->ConstructEntity("Empty");
    EXPECT_EQ(Splines->GetLength(Empty), 0.0f);
    EXPECT_FALSE(Splines->IsClosedLoop(Empty));
    EXPECT_EQ(Splines->FindDistanceClosestTo(Empty, FVector3(1.0f)), 0.0f);
}
