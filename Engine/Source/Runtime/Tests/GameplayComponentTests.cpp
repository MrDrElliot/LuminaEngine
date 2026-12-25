#include <gtest/gtest.h>

#include "AI/Perception/PerceptionTypes.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/ObjectCore.h"
#include "Paths/Paths.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/InterpolatingMovementComponent.h"
#include "World/Entity/Components/PathFollowComponent.h"
#include "World/Entity/Components/PerceptionComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/ProjectileComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace GameplayComponentTestsInternal
{
    // A game world running only the named system.
    struct FOneSystemWorld
    {
        explicit FOneSystemWorld(const char* System)
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            FWorldTestAccess::SetWorldType(*World, EWorldType::Game);
            FWorldTestAccess::KeepOnlySystems(*World, { FName(System) });
            Entity = World->GetEntityRegistry().Create();
            World->GetEntityRegistry().Emplace<STransformComponent>(Entity);
        }

        FVector3 Tick(double DeltaSeconds)
        {
            FWorldTestAccess::TickStage(*World, EUpdateStage::PrePhysics, DeltaSeconds);
            return World->GetEntityRegistry().Get<ECS::Read<STransformComponent>>(Entity).GetLocation();
        }

        TStrongObjectPtr<CWorld> World;
        ECS::FEntity Entity;
    };
}

using namespace GameplayComponentTestsInternal;

TEST(CharacterController, SetLookFacesAnAbsoluteDirectionInsideThePitchLimits)
{
    SCharacterControllerComponent Controller;
    Controller.AddYaw(30.0f);
    Controller.SetLook(90.0f, 0.0f);
    EXPECT_NEAR(Controller.GetLookForward().x, 1.0f, 1e-5f);

    Controller.SetLook(0.0f, 1000.0f);
    EXPECT_FLOAT_EQ(Controller.LookInput.y, Controller.PitchClamp.y);
}

TEST(Projectile, LaunchSendsASpentProjectileOffAgain)
{
    if (Physics::GetPhysicsContext() == nullptr)
    {
        Physics::Initialize();
    }
    for (const float Radius : { 0.0f, 0.25f })
    {
        FOneSystemWorld W("CProjectileSystem");
        ECS::FRegistry& Registry = W.World->GetEntityRegistry();
        if (Registry.Ctx().Find<CWorld*>() == nullptr)
        {
            Registry.Ctx().Emplace<CWorld*>(W.World.Get());
        }
        W.World->EnsurePhysicsScene();

        const ECS::FEntity Wall = Registry.Create();
        Registry.Emplace<STransformComponent>(Wall).SetLocation(FVector3(5.0f, 0.0f, 0.0f));
        Registry.Emplace<SRigidBodyComponent>(Wall).BodyType = EBodyType::Static;
        Registry.Emplace<SBoxColliderComponent>(Wall).HalfExtent = FVector3(0.5f);
        W.World->GetPhysicsScene()->Update(1.0 / 60.0);

        const auto Projectile = [&]() -> SProjectileComponent& { return Registry.Get<SProjectileComponent>(W.Entity); };
        SProjectileComponent& Spawned = Registry.Emplace<SProjectileComponent>(W.Entity);
        Spawned.Velocity = FVector3(100.0f, 0.0f, 0.0f);
        Spawned.Radius = Radius;
        Spawned.bDestroyOnHit = false;

        EXPECT_NEAR(W.Tick(0.1).x, 4.5f, 0.01f) << "it rests on the wall it struck";
        EXPECT_TRUE(Projectile().HasHit());
        EXPECT_NEAR(W.Tick(0.1).x, 4.5f, 0.01f);

        Projectile().Launch(FVector3(-10.0f, 0.0f, 0.0f));
        EXPECT_FALSE(Projectile().HasHit());
        EXPECT_NEAR(W.Tick(0.1).x, 3.5f - Radius, 0.05f) << "a ricochet clears the wall rather than striking it again";
        EXPECT_FALSE(Projectile().HasHit());

        // A pool moves the projectile before it launches it, and it starts exactly there.
        Projectile().Launch(FVector3(100.0f, 0.0f, 0.0f));
        W.Tick(0.1);
        ASSERT_TRUE(Projectile().HasHit());
        Registry.Get<ECS::Write<STransformComponent>>(W.Entity).SetLocation(FVector3(0.0f, 0.0f, 9.0f));
        Projectile().Launch(FVector3(10.0f, 0.0f, 0.0f));
        EXPECT_NEAR(W.Tick(0.1).x, 1.0f, 1e-4f);
    }
}

TEST(SineWaveMovement, StopHoldsTheWaveAndStartCarriesItOn)
{
    FOneSystemWorld W("CMovementComponentSystem");
    const auto Wave = [&]() -> SSineWaveMovementComponent& { return W.World->GetEntityRegistry().Get<SSineWaveMovementComponent>(W.Entity); };
    W.World->GetEntityRegistry().Emplace<SSineWaveMovementComponent>(W.Entity).bAutoStart = false;

    Wave().Start();
    EXPECT_TRUE(Wave().IsActive()) << "started before its first tick";
    EXPECT_NEAR(W.Tick(0.25).y, 1.0f, 1e-4f);

    Wave().Stop();
    EXPECT_FALSE(Wave().IsActive());
    EXPECT_NEAR(W.Tick(0.25).y, 1.0f, 1e-4f) << "held where it stopped";

    Wave().Start();
    EXPECT_NEAR(W.Tick(0.25).y, 0.0f, 1e-4f) << "half a cycle in, rather than back at the start";
}

TEST(SineWaveMovement, AWaveThatDampedOutCanStartAgain)
{
    FOneSystemWorld W("CMovementComponentSystem");
    const auto Wave = [&]() -> SSineWaveMovementComponent& { return W.World->GetEntityRegistry().Get<SSineWaveMovementComponent>(W.Entity); };
    SSineWaveMovementComponent& Spawned = W.World->GetEntityRegistry().Emplace<SSineWaveMovementComponent>(W.Entity);
    Spawned.bDampingEnabled = true;
    Spawned.DampingFactor = 100.0f;

    EXPECT_NEAR(W.Tick(0.25).y, 0.0f, 1e-4f);
    ASSERT_FALSE(Wave().IsActive()) << "damped to nothing";

    Wave().Start();
    EXPECT_GT(W.Tick(0.01).y, 0.0f);
    EXPECT_TRUE(Wave().IsActive());
}

TEST(PathFollow, TheGoalAndTheDistanceLeftAreReadable)
{
    SPathFollowComponent Follower;
    EXPECT_FALSE(Follower.HasTarget());
    Follower.Repath();
    EXPECT_FALSE(Follower.bPathDirty) << "there is no goal to look for a path to";

    Follower.SetTargetLocation(FVector3(1.0f, 0.0f, 3.0f));
    EXPECT_TRUE(Follower.HasTarget());
    EXPECT_EQ(Follower.GetTargetLocation(), FVector3(1.0f, 0.0f, 3.0f));
    EXPECT_EQ(Follower.GetTargetEntity(), ECS::NullEntity);
    EXPECT_EQ(Follower.GetRemainingDistance(FVector3(0.0f)), 0.0f) << "no path yet";

    Follower.PathCorners[0] = FVector3(1.0f, 0.0f, 0.0f);
    Follower.PathCorners[1] = FVector3(1.0f, 0.0f, 3.0f);
    Follower.CornerCount    = 2;
    Follower.CurrentCorner  = 0;
    EXPECT_FLOAT_EQ(Follower.GetRemainingDistance(FVector3(0.0f)), 4.0f);
    Follower.CurrentCorner  = 1;
    EXPECT_FLOAT_EQ(Follower.GetRemainingDistance(FVector3(1.0f, 0.0f, 1.0f)), 2.0f);

    Follower.bPathDirty    = false;
    Follower.StuckAttempts = 2;
    Follower.Repath();
    EXPECT_TRUE(Follower.bPathDirty);
    EXPECT_EQ(Follower.StuckAttempts, 0);
}

class FManagedGameplayTest : public ::testing::Test
{
public:

    static void SetUpTestSuite()
    {
        Paths::InitializePaths();
        DotNet::Initialize();
    }

    static void TearDownTestSuite()
    {
        if (DotNet::IsInitialized())
        {
            DotNet::Shutdown();
        }
    }

    void SetUp() override
    {
        if (!DotNet::IsInitialized())
        {
            GTEST_SKIP() << "the managed host did not start in this process";
        }
    }
};

TEST_F(FManagedGameplayTest, AScriptReachesTheGameplayQueries)
{
    auto* Query = (int32(*)(void*, uint32, uint32, float*))DotNet::ResolveManagedExport("Test_GameplayQueries");
    ASSERT_NE(Query, nullptr);

    FOneSystemWorld W("CProjectileSystem");
    ECS::FRegistry& Registry = W.World->GetEntityRegistry();
    const ECS::FEntity Target = Registry.Create();

    FPerceivedTarget Perceived;
    Perceived.Target = Target;
    Perceived.TimeSinceLastSensed = 1.5f;
    Perceived.LastStrength = 0.25f;
    SPerceptionComponent& Perception = Registry.Emplace<SPerceptionComponent>(W.Entity);
    Perception.PerceivedTargets[Perception.PerceivedCount++] = Perceived;

    SCharacterPhysicsComponent& Character = Registry.Emplace<SCharacterPhysicsComponent>(W.Entity);
    Character.Radius = 0.4f;
    Character.HalfHeight = 0.9f;
    Registry.Emplace<SCharacterControllerComponent>(W.Entity);
    Registry.Emplace<SPathFollowComponent>(W.Entity);
    Registry.Emplace<SProjectileComponent>(W.Entity).Rest = SProjectileComponent::FRest();

    CStaticMesh* Mesh = NewObjectUnowned<CStaticMesh>();
    Mesh->Sockets.AddDefaultedGetRef().SocketName = FName("Tip");
    Registry.Emplace<SStaticMeshComponent>(W.Entity).StaticMesh = Mesh;

    float Out[12] = {};
    ASSERT_EQ(Query(W.World.Get(), W.Entity.Value, Target.Value, Out), 1);
    EXPECT_FLOAT_EQ(Out[0], 1.5f);
    EXPECT_FLOAT_EQ(Out[1], 0.25f);
    EXPECT_LT(Out[2], 0.0f) << "the target perceives nobody";
    EXPECT_FLOAT_EQ(Out[3], 0.4f);
    EXPECT_FLOAT_EQ(Out[4], 0.9f);
    EXPECT_NEAR(Out[5], 1.0f, 1e-5f) << "a yaw of 90 degrees looks along X";
    EXPECT_EQ(Out[6], 1.0f) << "the follower has a goal";
    EXPECT_FLOAT_EQ(Out[7], 4.0f);
    EXPECT_EQ(Out[8], 0.0f) << "the launch cleared the hit";
    EXPECT_EQ(Out[9], 1.0f) << "one socket, named Tip";
    EXPECT_EQ(Out[10], 0.0f) << "no such body";
    EXPECT_FLOAT_EQ(Out[11], 1.0f) << "a missing body still writes the identity rotation";
    EXPECT_EQ(Registry.Get<SProjectileComponent>(W.Entity).Velocity, FVector3(10.0f, 0.0f, 0.0f));
}
