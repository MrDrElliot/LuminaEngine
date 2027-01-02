#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Net/NetInterpolation.h"

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Systems/NetworkSystem.h"

using namespace Lumina;
using namespace Lumina::NetworkSystemInternal;

namespace
{
    constexpr uint32 NumOwned   = 3000;
    constexpr uint32 SenderConn = 3;
    constexpr uint32 FirstGuid  = NetGUID_DynamicStart + 1;

    FVector3 PoseOf(uint32 Index)
    {
        return FVector3(static_cast<float>(Index), 2.0f, -static_cast<float>(Index) * 0.5f);
    }

    ECS::FEntity CreateOwned(ECS::FRegistry& Registry, uint32 Index, ENetRole Role)
    {
        const ECS::FEntity Entity = Registry.Create();
        SNetworkComponent& Net = Registry.Emplace<SNetworkComponent>(Entity);
        Net.NetGUID            = SNetGUID{ FirstGuid + Index };
        Net.LocalRole          = Role;
        Net.OwningConnectionId = SenderConn;
        Net.bOwnerMoves        = true;
        Registry.Emplace<STransformComponent>(Entity).SetLocation(PoseOf(Index));
        return Entity;
    }
}

TEST(NetClientTransformChunk, ALargeOwnedUploadSplitsAndTheServerAppliesEveryRecord)
{
    ECS::FRegistry Client;
    for (uint32 Index = 0; Index < NumOwned; ++Index)
    {
        const ECS::FEntity Entity = CreateOwned(Client, Index, ENetRole::AutonomousProxy);
        Client.Emplace<FNetUploadedPose>(Entity);
    }

    TVector<uint8> Batch;
    WriteOwnedTransforms(Client, 1.0f, Batch);

    ECS::FRegistry Server;
    FNetWorldState& ServerState = Server.Ctx().Emplace<FNetWorldState>();
    TVector<ECS::FEntity> ServerEntities;
    for (uint32 Index = 0; Index < NumOwned; ++Index)
    {
        ServerEntities.Add(CreateOwned(Server, Index, ENetRole::Authority));
        ServerState.GuidTable.Register(SNetGUID{ FirstGuid + Index }, ServerEntities.Last());
    }

    uint32 TotalCount  = 0;
    uint32 NumMessages = 0;
    Net::ForEachFramedMessage(Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), [&](const uint8* Msg, SIZE_T Size)
    {
        EXPECT_LE(Size, static_cast<SIZE_T>(NetProperties::kPacketBudgetBytes));
        FNetArchive Reader(Msg, Size);
        uint8 Type = 0;
        Reader << Type;
        EXPECT_EQ(Type, static_cast<uint8>(ENetMessage::ClientTransform));
        EXPECT_TRUE(ReadPoseRuns(Reader, [&](uint32, FNetReceivedPose&) { ++TotalCount; }));
        ++NumMessages;
        ApplyClientTransform(Server, ServerState, SenderConn, 1.0, Msg, Size);
    });

    EXPECT_GT(NumMessages, 1u);
    EXPECT_EQ(TotalCount, NumOwned);
    for (uint32 Index = 0; Index < NumOwned; ++Index)
    {
        const FNetInterpolation* Remote = Server.TryGet<ECS::Read<FNetInterpolation>>(ServerEntities[Index]);
        ASSERT_NE(Remote, nullptr) << "record " << Index;
        ASSERT_EQ(Remote->Ring.Count, 1);
        EXPECT_NEAR(Remote->Ring.Newest().Pos.x, PoseOf(Index).x, 0.01f);
        EXPECT_NEAR(Remote->Ring.Newest().Pos.z, PoseOf(Index).z, 0.01f);
    }
}

TEST(NetClientTransformChunk, AnOwnerMovesOnlyWhatItWasLetTo)
{
    ECS::FRegistry Client;
    Client.Emplace<FNetUploadedPose>(CreateOwned(Client, 0, ENetRole::AutonomousProxy));
    TVector<uint8> Batch;
    WriteOwnedTransforms(Client, 1.0f, Batch);

    ECS::FRegistry Server;
    FNetWorldState& State = Server.Ctx().Emplace<FNetWorldState>();
    const ECS::FEntity Crate = CreateOwned(Server, 0, ENetRole::Authority);
    State.GuidTable.Register(SNetGUID{ FirstGuid }, Crate);
    const auto Receive = [&]
    {
        Net::ForEachFramedMessage(Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), [&](const uint8* Msg, SIZE_T Size)
        {
            ApplyClientTransform(Server, State, SenderConn, 1.0, Msg, Size);
        });
        return Server.HasAny<FNetInterpolation>(Crate);
    };

    Server.Get<ECS::Write<SNetworkComponent>>(Crate).bOwnerMoves = false;
    EXPECT_FALSE(Receive()) << "owning it is no leave to put it anywhere";
    Server.Get<ECS::Write<SNetworkComponent>>(Crate).bOwnerMoves = true;
    EXPECT_TRUE(Receive());
}

TEST(NetClientTransformChunk, AnUploadRepeatsWhereItCameToRestAndThenFallsSilent)
{
    ECS::FRegistry Client;
    const ECS::FEntity Entity = CreateOwned(Client, 0, ENetRole::AutonomousProxy);
    Client.Emplace<FNetUploadedPose>(Entity);

    const auto SentOver = [&](int32 Ticks)
    {
        int32 Sent = 0;
        for (int32 Tick = 0; Tick < Ticks; ++Tick)
        {
            TVector<uint8> Batch;
            WriteOwnedTransforms(Client, 1.0f / 60.0f, Batch);
            Sent += Batch.IsEmpty() ? 0 : 1;
        }
        return Sent;
    };
    EXPECT_EQ(SentOver(120), 4) << "once, and three times more in case that was lost";
    EXPECT_EQ(SentOver(600), 0);

    Client.Get<ECS::Write<STransformComponent>>(Entity).SetLocation(FVector3(1.0f, 0.0f, 0.0f));
    EXPECT_EQ(SentOver(120), 4);
}
