#include <gtest/gtest.h>
#include "World/ECS/Registry.h"

#include "Net/NetPrediction.h"
#include "Net/NetWorldState.h"
#include "FakeCharacterScene.h"
#include "RecordingTransport.h"
#include "Components/NetworkComponent.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"

using namespace Lumina;

namespace
{
    constexpr uint32 OwnerA = 2;
    constexpr uint32 OwnerB = 3;
    constexpr uint32 LongSessionSeq = 36000;

    FNetPredictionServer& ServeLongSession(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        NetPrediction::RefreshServerPrediction(Registry, Entity, OwnerA);
        FNetPredictionServer& Prediction = Registry.Get<ECS::Write<FNetPredictionServer>>(Entity);
        Prediction.LastProcessed = LongSessionSeq;
        Prediction.bAckPending = true;
        return Prediction;
    }
}

TEST(NetPrediction, ANewOwnerRestartsTheHostsMoveSequence)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    ServeLongSession(Registry, Entity);

    NetPrediction::RefreshServerPrediction(Registry, Entity, OwnerB);

    const FNetPredictionServer& Prediction = Registry.Get<ECS::Read<FNetPredictionServer>>(Entity);
    const uint32 FirstSeqFromB = FNetPredictionClient{}.NextSeq;
    EXPECT_EQ(Prediction.OwningConnectionId, OwnerB);
    EXPECT_EQ(Prediction.LastProcessed, 0u);
    EXPECT_GT(FirstSeqFromB, Prediction.LastProcessed);
    EXPECT_FALSE(Prediction.bAckPending);
}

TEST(NetPrediction, AnUnchangedOwnerKeepsTheHostsMoveSequence)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    ServeLongSession(Registry, Entity);

    NetPrediction::RefreshServerPrediction(Registry, Entity, OwnerA);

    const FNetPredictionServer& Prediction = Registry.Get<ECS::Read<FNetPredictionServer>>(Entity);
    EXPECT_EQ(Prediction.LastProcessed, LongSessionSeq);
    EXPECT_TRUE(Prediction.bAckPending);
}

TEST(NetPrediction, LosingTheOwnerRemovesTheHostsMoveSequence)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    ServeLongSession(Registry, Entity);

    NetPrediction::RefreshServerPrediction(Registry, Entity, 0);

    EXPECT_FALSE(Registry.HasAll<FNetPredictionServer>(Entity));
}

TEST(NetPrediction, ACharacterThatLosesItsBodyIsToldItsDriveAgainOnTheNext)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SCharacterControllerComponent>(Entity);
    Registry.Emplace<SCharacterMovementComponent>(Entity);
    Registry.Emplace<SCharacterPhysicsComponent>(Entity);
    Registry.Emplace<FNetCharacterDrive>(Entity).Drive = (uint8)Physics::ECharacterNetDrive::Commands;
    Registry.Emplace<FNetPredictionClient>(Entity);

    NetPrediction::ForgetLostCharacters(Registry);
    EXPECT_TRUE(Registry.HasAll<FNetCharacterDrive>(Entity)) << "a body that is still there keeps its drive";

    Registry.Remove<SCharacterPhysicsComponent>(Entity);
    NetPrediction::ForgetLostCharacters(Registry);
    EXPECT_FALSE(Registry.HasAll<FNetCharacterDrive>(Entity));
    EXPECT_FALSE(Registry.HasAll<FNetPredictionClient>(Entity)) << "its unconfirmed moves went with it";
}

TEST(NetPrediction, ACharacterStepRecordsOnePendingMoveWithItsResult)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<FNetPredictionClient>(Entity);
    Registry.Emplace<SCharacterControllerComponent>(Entity);
    SCharacterMovementComponent& Movement = Registry.Emplace<SCharacterMovementComponent>(Entity);
    Movement.bHasPendingMoveInput = true;
    Movement.PendingMoveDirection = FVector3(1.0f, 0.0f, 0.0f);
    Movement.PendingMoveThrottle  = 1.0f;
    Movement.MoveSpeed            = 6.0f;

    FFakeCharacterScene Scene;
    NetPrediction::OnCharacterStep(Registry, Scene, 1.0f / 60.0f, false);
    Scene.SimulateCharacterStep(Entity, Physics::FCharacterMoveInput{ .Direction = Movement.PendingMoveDirection,
        .Throttle = Movement.PendingMoveThrottle, .MoveSpeed = Movement.MoveSpeed }, 1.0f / 60.0f, false);
    NetPrediction::OnCharacterStep(Registry, Scene, 1.0f / 60.0f, true);

    const FNetPredictionClient& Prediction = Registry.Get<ECS::Read<FNetPredictionClient>>(Entity);
    ASSERT_EQ(Prediction.Pending.Num(), 1);
    const FPredictedMove& Move = Prediction.Pending[0];
    const Physics::FCharacterNetState& Stepped = Scene.States[Entity];
    EXPECT_EQ(Move.Command.Seq, 1u);
    EXPECT_EQ(Prediction.NextSeq, 2u);
    EXPECT_TRUE(Move.bHasAfter);
    EXPECT_GT(Stepped.Position.x, 0.0f);
    EXPECT_EQ(Move.After.Position, Stepped.Position);
    EXPECT_EQ(Move.After.Velocity, Stepped.Velocity);
}

TEST(NetPrediction, MovesAreUploadedOncePerStepHoweverManyFramesPass)
{
    ECS::FRegistry Registry;
    FNetWorldState State;
    TUniquePtr<FRecordingTransport> Recorder = MakeUnique<FRecordingTransport>();
    const FRecordingTransport& Transport = *Recorder;
    State.Transport = Move(Recorder);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SNetworkComponent>(Entity).NetGUID.Value = NetGUID_DynamicStart + 1;
    FNetPredictionClient& Prediction = Registry.Emplace<FNetPredictionClient>(Entity);
    Prediction.Pending.AddGetRef({}).Command.Seq = 1;

    for (int32 Frame = 1; Frame <= 20; ++Frame) { NetPrediction::SendCommands(Registry, State, Frame * 0.004); }
    EXPECT_EQ(Transport.Sent.Num(), 1);

    Prediction.Pending.AddGetRef({}).Command.Seq = 2;
    NetPrediction::SendCommands(Registry, State, 0.084);
    EXPECT_EQ(Transport.Sent.Num(), 2);

    NetPrediction::SendCommands(Registry, State, 0.2);
    EXPECT_EQ(Transport.Sent.Num(), 3) << "nothing new came, and the host may have missed the last";
}
