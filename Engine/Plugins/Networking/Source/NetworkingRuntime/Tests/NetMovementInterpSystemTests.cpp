#include <gtest/gtest.h>

#include "Config/NetworkSettings.h"
#include "Core/Object/ObjectCore.h"
#include "Systems/NetMovementInterpSystem.h"
#include "Containers/Algorithm.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr double FrameDt = 1.0 / 60.0;

    const FVector3 ProxyLocation(1.0f, 2.0f, 3.0f);

    // A bare client world running only CNetMovementInterpSystem, with one proxy since the system idles without any.
    struct FInterpWorld
    {
        TStrongObjectPtr<CWorld> World;
        ECS::FEntity             Proxy;
        mutable ECS::FChangeCursor MovedCursor;

        explicit FInterpWorld(ENetRole Role = ENetRole::SimulatedProxy)
        {
            RegisterPendingTypes();
            World = TStrongObjectPtr<CWorld>(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
            FWorldTestAccess::SetWorldType(*World, EWorldType::Game);
            Registry().Ctx().Emplace<CWorld*>(World.Get());
            FWorldTestAccess::KeepOnlySystems(*World, { "CNetMovementInterpSystem" });
            Clock().bNetworked = true;

            Proxy = Registry().Create();
            Registry().Emplace<STransformComponent>(Proxy);
            Registry().Emplace<SNetworkComponent>(Proxy).LocalRole = Role;
            Registry().Emplace<FRepTransform>(Proxy).Ring.Push(0.0, ProxyLocation, FQuat(1.0f, 0.0f, 0.0f, 0.0f));
            MovedCursor.Advance();
        }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        FNetInterpClock& Clock() const { return Registry().Ctx().Get<FNetInterpClock>(); }

        double Tick(double Dt = FrameDt) const
        {
            FWorldTestAccess::TickStage(*World, EUpdateStage::PostPhysics, Dt);
            return Clock().ServerPlaybackTime;
        }

        FVector3 ProxyLocalLocation() const { return Registry().Get<ECS::Read<STransformComponent>>(Proxy).GetLocation(); }
        bool ProxyMoved() const
        {
            return Registry().GetStorage<STransformComponent>().GetSet()->HasChangedSince(Proxy, MovedCursor.Advance());
        }
    };
}

TEST(NetMovementInterpSystem, FirstTickSnapsPlaybackToLatestServerTime)
{
    FInterpWorld Fixture;
    ASSERT_EQ(Fixture.World->Systems.Num(), 1) << "CNetMovementInterpSystem was not found";
    Fixture.Clock().LatestServerTime = 0.3;

    EXPECT_DOUBLE_EQ(Fixture.Tick(), 0.3) << "a small first offset must snap, not ease in";
    EXPECT_TRUE(Fixture.Clock().bInitialized);
}

TEST(NetMovementInterpSystem, SmallDriftClosesAtFourTimesDeltaPerTick)
{
    FInterpWorld Fixture;
    Fixture.Clock().LatestServerTime = 1.0;
    Fixture.Tick();

    EXPECT_NEAR(Fixture.Tick(0.1), 1.1 - 0.1 * 0.4, 1e-9);
    EXPECT_NEAR(Fixture.Tick(0.3), 1.0, 1e-9) << "the closing rate clamps to the full error";
}

TEST(NetMovementInterpSystem, LargeServerJumpResyncsInsteadOfEasing)
{
    FInterpWorld Fixture;
    Fixture.Clock().LatestServerTime = 1.0;
    Fixture.Tick();

    Fixture.Clock().LatestServerTime = 2.0;
    EXPECT_DOUBLE_EQ(Fixture.Tick(), 2.0);

    Fixture.Clock().LatestServerTime = 2.4;
    EXPECT_LT(Fixture.Tick(), 2.1) << "a jump under half a second eases in";
}

TEST(NetMovementInterpSystem, SettledProxyIsNotMovedAgain)
{
    FInterpWorld Fixture;

    Fixture.Tick();
    EXPECT_EQ(Fixture.ProxyLocalLocation(), ProxyLocation);
    ASSERT_TRUE(Fixture.ProxyMoved());

    Fixture.Tick();
    EXPECT_FALSE(Fixture.ProxyMoved());
}

TEST(NetMovementInterpSystem, AutonomousProxyIsSkipped)
{
    FInterpWorld Fixture(ENetRole::AutonomousProxy);

    Fixture.Tick();
    EXPECT_EQ(Fixture.ProxyLocalLocation(), FVector3(0.0f));
    EXPECT_FALSE(Fixture.ProxyMoved());
}

TEST(NetMovementInterpSystem, NullFallbackConstantsMatchSettingsDefaults)
{
    TStrongObjectPtr<CNetworkSettings> Settings(NewObject<CNetworkSettings>());

    EXPECT_FLOAT_EQ(Settings->TeleportDistance, CNetworkSettings::kDefaultTeleportDistance);
    EXPECT_FLOAT_EQ(Settings->MaxExtrapolation, CNetworkSettings::kDefaultMaxExtrapolation);
    EXPECT_FLOAT_EQ(Settings->InterpBufferIntervals, CNetworkSettings::kDefaultInterpBufferIntervals);
}

// The speed between the samples around the rendered time, and the movement state sent with the newest of them.
TEST(NetMovementInterpSystem, ProxyCharacterTakesVelocityAndMoveStateFromItsSamples)
{
    FInterpWorld Fixture;
    ECS::FRegistry& Registry = Fixture.Registry();
    const ECS::FEntity Character = Registry.Create();
    Registry.Emplace<STransformComponent>(Character);
    Registry.Emplace<SNetworkComponent>(Character).LocalRole = ENetRole::SimulatedProxy;
    Registry.Emplace<SCharacterMovementComponent>(Character);
    Registry.Emplace<SCharacterControllerComponent>(Character);

    constexpr double SampleInterval = 0.05;
    const uint8 CrouchedAfterAJump = FNetCharacterMoveState::Pack(true, true, 1);
    FNetInterpState& Ring = Registry.Emplace<FRepTransform>(Character).Ring;
    for (int32 Sample = 0; Sample <= 4; ++Sample)
    {
        Ring.Push(Sample * SampleInterval, FVector3(Sample * 0.1f, 0.0f, 0.0f), FQuat(1.0f, 0.0f, 0.0f, 0.0f), Sample == 0 ? 0 : CrouchedAfterAJump);
    }
    Fixture.Clock().LatestServerTime = 4 * SampleInterval;
    Fixture.Tick();

    const SCharacterMovementComponent& Movement = Registry.Get<ECS::Read<SCharacterMovementComponent>>(Character);
    EXPECT_NEAR(Movement.Velocity.x, 2.0f, 1e-3f);
    EXPECT_TRUE(Movement.bGrounded);
    EXPECT_TRUE(Movement.bWantsToCrouch) << "crouch is asked for, so the physics step resizes the capsule";
    EXPECT_FALSE(Movement.bIsCrouched);
    EXPECT_EQ(Movement.JumpCount, 1);
}

// A proxy lands and jumps when its rendered samples do, but the first state it is given only primes it.
TEST(NetMovementInterpSystem, ProxyCharacterRaisesLandedAndJumpedFromItsSamples)
{
    FInterpWorld Fixture;
    ECS::FRegistry& Registry = Fixture.Registry();
    const ECS::FEntity Character = Registry.Create();
    Registry.Emplace<STransformComponent>(Character);
    Registry.Emplace<SNetworkComponent>(Character).LocalRole = ENetRole::SimulatedProxy;
    Registry.Emplace<SCharacterMovementComponent>(Character);
    Registry.Emplace<SCharacterControllerComponent>(Character);

    constexpr double SampleInterval = 0.05;
    const uint8 Airborne = FNetCharacterMoveState::Pack(false, false, 1);
    const uint8 Grounded = FNetCharacterMoveState::Pack(true, false, 0);
    const float  Heights[] = { 0.2f, 0.1f, 0.0f, 0.0f, 0.1f, 0.2f };
    const uint8  States[]  = { Airborne, Airborne, Grounded, Grounded, Airborne, Airborne };
    FNetInterpState& Ring = Registry.Emplace<FRepTransform>(Character).Ring;
    for (int32 Sample = 0; Sample < 6; ++Sample)
    {
        Ring.Push(Sample * SampleInterval, FVector3(0.0f, Heights[Sample], 0.0f), FQuat(1.0f, 0.0f, 0.0f, 0.0f), States[Sample]);
    }

    ECS::TEventReader<SCharacterLandedEvent> Landed;
    ECS::TEventReader<SCharacterJumpedEvent> Jumped;
    EXPECT_TRUE(ECS::ReadEvents(Fixture.World->GetEvents(), Landed).IsEmpty());
    EXPECT_TRUE(ECS::ReadEvents(Fixture.World->GetEvents(), Jumped).IsEmpty());

    // Rendered one and a half sample intervals behind the playback time.
    const auto TickAt = [&](double PlaybackTime)
    {
        Fixture.Clock().LatestServerTime   = PlaybackTime;
        Fixture.Clock().ServerPlaybackTime = PlaybackTime - FrameDt;
        Fixture.Tick();
    };

    TickAt(0.1);
    EXPECT_TRUE(ECS::ReadEvents(Fixture.World->GetEvents(), Landed).IsEmpty()) << "the first state primes the character";
    EXPECT_TRUE(ECS::ReadEvents(Fixture.World->GetEvents(), Jumped).IsEmpty()) << "a proxy that appears mid-jump did not just jump";

    TickAt(0.2);
    const ECS::TEventRange<SCharacterLandedEvent> Landings = ECS::ReadEvents(Fixture.World->GetEvents(), Landed);
    ASSERT_EQ(Landings.Num(), 1u);
    EXPECT_EQ((*Landings.begin()).Entity, Character);
    EXPECT_NEAR((*Landings.begin()).ImpactSpeed, 2.0f, 1e-3f) << "the speed it was falling at before touching down";
    EXPECT_TRUE(ECS::ReadEvents(Fixture.World->GetEvents(), Jumped).IsEmpty()) << "a landing resets the jump count, which is not a jump";

    TickAt(0.3);
    const ECS::TEventRange<SCharacterJumpedEvent> Jumps = ECS::ReadEvents(Fixture.World->GetEvents(), Jumped);
    ASSERT_EQ(Jumps.Num(), 1u);
    EXPECT_EQ((*Jumps.begin()).Entity, Character);
    EXPECT_EQ((*Jumps.begin()).JumpCount, 1);
    EXPECT_NEAR((*Jumps.begin()).Velocity.y, 2.0f, 1e-3f);
    EXPECT_TRUE(ECS::ReadEvents(Fixture.World->GetEvents(), Landed).IsEmpty());
}
