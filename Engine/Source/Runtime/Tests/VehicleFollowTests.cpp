#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/VehicleComponent.h"
#include "World/Entity/TransformUtils.h"
#include "World/World.h"

namespace LuminaVehicleTests
{
    using namespace Lumina;

    constexpr float kTick = 1.0f / 60.0f;

    // A car something else moves, as the host's car is on a client, over flat ground.
    struct FFollowedCar
    {
        TStrongObjectPtr<CWorld> World;
        ECS::FEntity Car = ECS::NullEntity;
        FVector3     At  = FVector3(0.0f, 0.55f, 0.0f);

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        const SVehicleComponent& Vehicle() const { return Registry().Get<ECS::Read<SVehicleComponent>>(Car); }

        FFollowedCar()
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("VehicleTestWorld"), FGuid::New(), OF_Transient);
            Registry().Ctx().Emplace<CWorld*>(World.Get());
            if (Physics::GetPhysicsContext() == nullptr)
            {
                Physics::Initialize();
            }
            World->EnsurePhysicsScene();

            const ECS::FEntity Ground = Registry().Create();
            Registry().Emplace<STransformComponent>(Ground).SetLocation(FVector3(0.0f, -0.5f, 0.0f));
            Registry().Emplace<SBoxColliderComponent>(Ground).HalfExtent = FVector3(80.0f, 0.5f, 80.0f);

            Car = Registry().Create();
            Registry().Emplace<STransformComponent>(Car).SetLocation(At);
            Registry().Emplace<SRigidBodyComponent>(Car).BodyType = EBodyType::Kinematic;
            Registry().Emplace<SBoxColliderComponent>(Car).HalfExtent = FVector3(0.8f, 0.2f, 1.8f);
            SVehicleComponent& Made = Registry().Emplace<SVehicleComponent>(Car);
            for (const float Z : { 1.3f, -1.3f })
            {
                for (const float X : { -0.7f, 0.7f }) { Made.AddWheel(FVector3(X, 0.0f, Z), 0.35f, 0.3f, Z > 0.0f, true); }
            }
            Run(FVector3(0.0f), 10);
        }

        void Run(const FVector3& Velocity, int32 Ticks)
        {
            for (int32 Tick = 0; Tick < Ticks; ++Tick)
            {
                if (Velocity != FVector3(0.0f))
                {
                    At += Velocity * kTick;
                    Registry().Get<ECS::Write<STransformComponent>>(Car).SetLocation(At);
                }
                ECS::Utils::PropagateTransforms(Registry());
                World->GetPhysicsScene()->Update(kTick);
                ECS::Utils::PropagateTransforms(Registry());
            }
        }
    };

    TEST(FollowedVehicle, ItsWheelsStandOnTheGroundAndRollWithIt)
    {
        FFollowedCar Scene;
        EXPECT_EQ(Scene.Vehicle().GroundedWheels, 4);

        const float Before = Scene.Vehicle().Wheels[0].SpinAngle;
        Scene.Run(FVector3(0.0f, 0.0f, 7.0f), 30);
        EXPECT_NE(Scene.Vehicle().Wheels[0].SpinAngle, Before);
        EXPECT_NEAR(Math::Abs(Scene.Vehicle().Wheels[0].SpinVelocity), 7.0f / 0.35f, 1.0f);
        EXPECT_NEAR(Math::Abs(Scene.Vehicle().ForwardSpeed), 7.0f, 0.3f);
        EXPECT_EQ(Scene.Vehicle().Wheels[0].SlipSpeed, 0.0f);
        EXPECT_NEAR(Scene.Registry().Get<ECS::Read<STransformComponent>>(Scene.Car).GetLocation().z, Scene.At.z, 0.2f) << "its wheels do not push it";
    }

    TEST(FollowedVehicle, ItSlidesWhenItGoesSideways)
    {
        FFollowedCar Scene;
        Scene.Run(FVector3(4.0f, 0.0f, 0.0f), 30);
        EXPECT_NEAR(Scene.Vehicle().Wheels[0].SlipSpeed, 4.0f, 0.3f);
    }

    TEST(FollowedVehicle, StandingStillItOnlyTurnsItsWheelsWhenSteered)
    {
        FFollowedCar Scene;
        Scene.Registry().Get<ECS::Write<SVehicleComponent>>(Scene.Car).Steer = 1.0f;
        Scene.Run(FVector3(0.0f), 60);
        EXPECT_NEAR(Math::Abs(Scene.Vehicle().Wheels[0].SteerAngle), Scene.Vehicle().MaxSteerAngle, 0.5f);
        EXPECT_EQ(Scene.Vehicle().Wheels[2].SteerAngle, 0.0f);
        EXPECT_TRUE(Scene.Vehicle().RestingSteer.IsSet());
    }
}
