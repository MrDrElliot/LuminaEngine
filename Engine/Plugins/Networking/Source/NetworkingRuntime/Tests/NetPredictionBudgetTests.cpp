#include <gtest/gtest.h>

#include "Components/NetworkComponent.h"
#include "Core/Object/ObjectCore.h"
#include "FakeCharacterScene.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "RecordingTransport.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"

using namespace Lumina;

namespace
{
    constexpr uint32 Sender      = 5;
    constexpr uint32 OtherSender = 6;
    constexpr uint32 Guid        = NetGUID_DynamicStart + 1;
    constexpr float  FixedDt     = 1.0f / 60.0f;

    struct FPeer
    {
        ECS::FRegistry       Registry;
        FNetWorldState*      State = nullptr;
        FRecordingTransport* Wire  = nullptr;
        FFakeCharacterScene  Scene;
        ECS::FEntity         Entity;

        FPeer()
        {
            RegisterPendingTypes();
            State = &Registry.Ctx().Emplace<FNetWorldState>();
            Wire  = new FRecordingTransport();
            State->Transport.reset(Wire);
            Entity = Registry.Create();
            State->GuidTable.Register(SNetGUID{ Guid }, Entity);
            SNetworkComponent& Net = Registry.Emplace<SNetworkComponent>(Entity);
            Net.NetGUID.Value = Guid;
            Net.OwningConnectionId = Sender;
            Registry.Emplace<SCharacterControllerComponent>(Entity);
            Registry.Emplace<SCharacterMovementComponent>(Entity).MoveSpeed = FFakeCharacterScene::DefaultMoveSpeed;
            Scene.States[Entity] = Physics::FCharacterNetState{};
        }
    };

    // A client that walks along +X and the host it plays on, each stepped only when the test says so.
    struct FGuestAndHost
    {
        FPeer  Guest;
        FPeer  Host;
        double Now      = 0.0;
        bool   bCrouch  = false;
        int32  MostInAStep = 0;

        FGuestAndHost()
        {
            Guest.Registry.Emplace<FNetPredictionClient>(Guest.Entity);
            NetPrediction::RefreshServerPrediction(Host.Registry, Host.Entity, Sender);
        }

        FNetPredictionServer& Served() { return Host.Registry.Get<ECS::Write<FNetPredictionServer>>(Host.Entity); }
        FNetPredictionClient& Predicted() { return Guest.Registry.Get<ECS::Write<FNetPredictionClient>>(Guest.Entity); }

        void GuestStep()
        {
            SCharacterMovementComponent& Movement = Guest.Registry.Get<ECS::Write<SCharacterMovementComponent>>(Guest.Entity);
            Movement.bHasPendingMoveInput = true;
            Movement.PendingMoveDirection = FVector3(1.0f, 0.0f, 0.0f);
            Movement.PendingMoveThrottle  = 1.0f;
            Movement.bWantsToCrouch       = bCrouch;
            NetPrediction::OnCharacterStep(Guest.Registry, Guest.Scene, FixedDt, false);
            Guest.Scene.SimulateCharacterStep(Guest.Entity, Physics::FCharacterMoveInput{ .Direction = Movement.PendingMoveDirection,
                .Throttle = Movement.PendingMoveThrottle, .MoveSpeed = Movement.MoveSpeed, .bCrouch = bCrouch }, FixedDt, false);
            NetPrediction::OnCharacterStep(Guest.Registry, Guest.Scene, FixedDt, true);
            Now += FixedDt;
        }

        // What the guest would upload now reaches the host.
        void Upload()
        {
            NetPrediction::SendCommands(Guest.Registry, *Guest.State, Now);
            for (const TVector<uint8>& Packet : Guest.Wire->Sent)
            {
                Net::ForEachFramedMessage(Packet.GetData(), static_cast<SIZE_T>(Packet.Num()), [&](const uint8* Msg, SIZE_T Size)
                {
                    NetPrediction::ReceiveCommands(Host.Registry, Sender, Msg, Size);
                });
            }
            Guest.Wire->Sent.Reset();
        }

        void HostStep()
        {
            const int32 Before = Host.Scene.SimulateCalls.Num();
            NetPrediction::TickBudgets(Host.Registry, FixedDt, FixedDt);
            NetPrediction::OnCharacterStep(Host.Registry, Host.Scene, FixedDt, false);
            NetPrediction::OnCharacterStep(Host.Registry, Host.Scene, FixedDt, true);
            MostInAStep = Math::Max(MostInAStep, Host.Scene.SimulateCalls.Num() - Before);
        }

        void Confirm()
        {
            NetPrediction::SendAcks(Host.Registry, *Host.State, 1.0f);
            for (const TVector<uint8>& Packet : Host.Wire->Sent)
            {
                Net::ForEachFramedMessage(Packet.GetData(), static_cast<SIZE_T>(Packet.Num()), [&](const uint8* Msg, SIZE_T Size)
                {
                    NetPrediction::ReceiveAck(Guest.Registry, *Guest.State, Guest.Scene, FixedDt, Msg, Size);
                });
            }
            Host.Wire->Sent.Reset();
        }

        // The guest stops, and everything it did reaches the host.
        void Settle()
        {
            Upload();
            for (int32 Step = 0; Step < 3; ++Step) { HostStep(); }
            Confirm();
        }

        void Play(int32 Steps)
        {
            for (int32 Step = 0; Step < Steps; ++Step)
            {
                GuestStep();
                Upload();
                HostStep();
                Confirm();
            }
        }
    };
}

TEST(NetPredictionBudget, MovesThatArriveInBurstsAreStillSteppedOneAStep)
{
    FGuestAndHost Scene;
    Scene.Play(10);

    Scene.Host.Scene.SimulateCalls.Reset();
    Scene.MostInAStep = 0;
    constexpr int32 kBurst = 3;
    for (int32 Step = 1; Step <= 30 * kBurst; ++Step)
    {
        Scene.GuestStep();
        if (Step % kBurst == 0) { Scene.Upload(); }
        Scene.HostStep();
    }
    EXPECT_EQ(Scene.MostInAStep, 1);
    EXPECT_GE(Scene.Host.Scene.SimulateCalls.Num(), 30 * kBurst - kBurst) << "only the first burst was waited for";
    EXPECT_EQ(Scene.Served().SkippedMoves, 0u);
}

TEST(NetPredictionBudget, AHostWithNoMovesWaitsForThemAndStepsEachInTurn)
{
    FGuestAndHost Scene;
    Scene.Play(5);
    Scene.Host.Scene.SimulateCalls.Reset();

    constexpr int32 kLate = 6;
    for (int32 Step = 0; Step < kLate; ++Step) { Scene.GuestStep(); Scene.HostStep(); }
    EXPECT_TRUE(Scene.Host.Scene.SimulateCalls.IsEmpty());

    Scene.Upload();
    for (int32 Step = 0; Step < kLate; ++Step) { Scene.HostStep(); }
    EXPECT_EQ(Scene.Host.Scene.SimulateCalls.Num(), kLate);
    EXPECT_EQ(Scene.Served().LastProcessed, Scene.Predicted().NextSeq - 1);
    EXPECT_NEAR(Scene.Host.Scene.States[Scene.Host.Entity].Position.x, Scene.Guest.Scene.States[Scene.Guest.Entity].Position.x, 1.0e-3f);
}

TEST(NetPredictionBudget, WhatALateBurstLeftWaitingIsWorkedOffOneMoreAStep)
{
    FGuestAndHost Scene;
    Scene.Play(5);
    Scene.MostInAStep = 0;
    for (int32 Step = 0; Step < 8; ++Step) { Scene.GuestStep(); Scene.HostStep(); }
    Scene.Play(1);
    EXPECT_GE(Scene.Served().Waiting.Num(), 7);

    Scene.Play(150);
    EXPECT_LE(Scene.Served().Waiting.Num(), 1);
    EXPECT_EQ(Scene.MostInAStep, 2);
    EXPECT_EQ(Scene.Served().SkippedMoves, 0u);
    EXPECT_EQ(Scene.Predicted().Corrections, 0u) << "every move was stepped in the end, so nothing was predicted wrong";
}

// Unsent moves would otherwise leave a character hanging in the air where nothing pushes it.
TEST(NetPredictionBudget, ASilentClientsCharacterIsSteppedWithoutItsMoves)
{
    FGuestAndHost Scene;
    Scene.bCrouch = true;
    Scene.Play(5);
    const uint32 Last = Scene.Served().LastProcessed;
    Scene.Host.Scene.SimulateCalls.Reset();

    for (int32 Step = 0; Step < 14; ++Step) { Scene.HostStep(); }
    EXPECT_TRUE(Scene.Host.Scene.SimulateCalls.IsEmpty()) << "a short gap is only lag";

    for (int32 Step = 0; Step < 60; ++Step) { Scene.HostStep(); }
    ASSERT_GE(Scene.Host.Scene.SimulateCalls.Num(), 58);
    EXPECT_FALSE(Scene.Host.Scene.SimulateCalls.Last().Input.bHasMove);
    EXPECT_TRUE(Scene.Host.Scene.SimulateCalls.Last().Input.bCrouch);
    EXPECT_EQ(Scene.Served().LastProcessed, Last);

    Scene.Play(120);
    Scene.Settle();
    EXPECT_EQ(Scene.Served().LastProcessed, Scene.Predicted().NextSeq - 1);
}

TEST(NetPredictionBudget, AClientThatNeverSentAMoveIsLeftAlone)
{
    FGuestAndHost Scene;
    for (int32 Step = 0; Step < 120; ++Step) { Scene.HostStep(); }
    EXPECT_TRUE(Scene.Host.Scene.SimulateCalls.IsEmpty());
}

TEST(NetPredictionBudget, AClientThatRunsFasterThanTimeMovesNoFartherThanTimeAllows)
{
    FGuestAndHost Scene;
    constexpr int32 kSteps = 600;
    for (int32 Step = 0; Step < kSteps; ++Step)
    {
        Scene.GuestStep();
        Scene.GuestStep();
        Scene.Upload();
        Scene.HostStep();
        Scene.Confirm();
    }
    const float Slack = 0.25f / FixedDt + 6.0f;
    EXPECT_LE(static_cast<float>(Scene.Host.Scene.SimulateCalls.Num()), kSteps + Slack);
    EXPECT_GT(Scene.Served().SkippedMoves, 0u);
    EXPECT_LE(Scene.Served().Waiting.Num(), static_cast<int32>(NetPrediction::MaxMovesPerUpload));
}

TEST(NetPredictionBudget, TickBudgetsNeverExceedsTheCap)
{
    FGuestAndHost Scene;
    NetPrediction::TickBudgets(Scene.Host.Registry, FixedDt, 1000.0f);
    EXPECT_NEAR(Scene.Served().Budget, 0.25f / FixedDt + 4.0f, 1.0e-4f);
}

TEST(NetPredictionBudget, TheHostCrouchesOnTheMoveTheClientDid)
{
    FGuestAndHost Scene;
    Scene.Play(10);
    Scene.bCrouch = true;
    Scene.Play(30);

    EXPECT_TRUE(Scene.Host.Registry.Get<ECS::Read<SCharacterControllerComponent>>(Scene.Host.Entity).bWantsToCrouch);
    EXPECT_TRUE(Scene.Host.Scene.States[Scene.Host.Entity].bCrouched);
    EXPECT_EQ(Scene.Predicted().Corrections, 0u);
}

TEST(NetPredictionBudget, MovesThatFellOutOfTheUploadResyncTheHostAndRebaselineTheClient)
{
    FGuestAndHost Scene;
    Scene.Play(5);
    constexpr uint32 kStalled = NetPrediction::MaxMovesPerUpload * 2 + 6;
    for (uint32 Step = 0; Step < kStalled; ++Step) { Scene.GuestStep(); Scene.HostStep(); }
    Scene.Play(150);
    EXPECT_LE(Scene.Served().Waiting.Num(), 1) << "a stall is over once it is over";
    Scene.Settle();

    EXPECT_GE(Scene.Served().SkippedMoves, kStalled - NetPrediction::MaxMovesPerUpload);
    EXPECT_EQ(Scene.Served().LastProcessed, Scene.Predicted().NextSeq - 1);
    EXPECT_TRUE(Scene.Predicted().Pending.IsEmpty());
    EXPECT_GT(Scene.Predicted().Corrections, 0u);
    EXPECT_NEAR(Scene.Guest.Scene.States[Scene.Guest.Entity].Position.x, Scene.Host.Scene.States[Scene.Host.Entity].Position.x, 0.02f);
}

TEST(NetPredictionBudget, CommandsFromAConnectionThatDoesNotOwnTheEntityAreIgnored)
{
    FGuestAndHost Scene;
    const FNetMoveCommand Move = NetPrediction::MakeMoveCommand(1, FVector3(1.0f, 0.0f, 0.0f), 0.0f, 0);
    TVector<uint8> Packet;
    NetPrediction::WriteMoveCommands(Packet, Guid, &Move, 1);

    NetPrediction::ReceiveCommands(Scene.Host.Registry, OtherSender, Packet.GetData(), static_cast<SIZE_T>(Packet.Num()));
    EXPECT_TRUE(Scene.Served().Waiting.IsEmpty());
}
