#include <gtest/gtest.h>

#include "Components/NetworkComponent.h"
#include "Config/NetworkSettings.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Net/NetworkSystemInternal.h"
#include "RecordingTransport.h"
#include "World/ECS/Registry.h"
#include "World/World.h"

using namespace Lumina;

namespace
{
    constexpr uint32 kClient    = 7;
    constexpr uint32 kBystander = 8;

    // A host with one connection that has not finished joining.
    struct FJoinHost
    {
        TStrongObjectPtr<CWorld> World{ NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient) };
        FNetWorldState           State;
        FRecordingTransport*     Transport = nullptr;

        FJoinHost()
        {
            TUniquePtr<FRecordingTransport> Recorder = MakeUnique<FRecordingTransport>();
            Transport         = Recorder.Get();
            State.Transport   = Move(Recorder);
            State.Registry    = &World->GetEntityRegistry();
            State.MapSerial   = 3;
            State.Schema      = FNetSchema{ .Format = 1, .Components = 2, .Scripts = 3, .Messages = 4 };
            State.ClientViews.Add(kClient, FNetClientView{});
            State.PendingJoins.Add(kClient, 0.0);
        }

        void ReceiveReady(FNetSchema Schema, uint32 MapSerial)
        {
            TVector<uint8> Bytes;
            FNetArchive Writer(Bytes);
            uint8  Type   = static_cast<uint8>(ENetMessage::ClientReady);
            uint16 Length = 0;
            Writer << Type;
            Schema.Serialize(Writer);
            Writer << MapSerial;
            Writer << Length;
            NetworkSystemInternal::HandleSessionMessage(World.Get(), *State.Registry, State, true, FConnectionHandle{ kClient },
                ENetMessage::ClientReady, Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        }

        bool HasJoined() const { return State.ReadyClientIds.Contains(kClient); }
    };

    // A host with two joined clients, only the first of which holds the entity.
    struct FCallHost
    {
        ECS::FRegistry Registry;
        FNetWorldState State;
        ECS::FEntity   Entity = Registry.Create();

        FCallHost()
        {
            State.Registry = &Registry;
            Registry.Emplace<SNetworkComponent>(Entity);
            for (const uint32 Client : { kClient, kBystander })
            {
                State.ReadyClientIds.Add(Client);
                State.ClientViews[Client].bJoined = true;
            }
        }

        // Gives the entity its id, as the tick after a spawn does.
        uint32 Mint()
        {
            NetworkSystemInternal::MaintainDynamicLifetime(Registry, State);
            const uint32 Guid = Registry.Get<ECS::Read<SNetworkComponent>>(Entity).NetGUID.Value;
            State.ClientViews[kClient].Relevant.FindOrAdd(Guid, FRelevantEntry{});
            return Guid;
        }

        bool IsOwed(uint32 Client) { return !State.PendingMessages[Client].IsEmpty(); }
    };
}

TEST(NetJoin, AClientOfTheSameBuildReadyForThisMapJoins)
{
    FJoinHost Host;
    Host.ReceiveReady(Host.State.Schema, Host.State.MapSerial);
    EXPECT_TRUE(Host.HasJoined());
    EXPECT_TRUE(Host.Transport->CloseReasons.IsEmpty());
}

TEST(NetJoin, AClientWhoseTypesDifferIsRefusedAndToldWhy)
{
    FJoinHost Host;
    FNetSchema Other = Host.State.Schema;
    ++Other.Scripts;
    Host.ReceiveReady(Other, Host.State.MapSerial);
    EXPECT_FALSE(Host.HasJoined());
    ASSERT_EQ(Host.Transport->CloseReasons.Num(), 1);
    EXPECT_EQ(Host.Transport->CloseReasons[0], static_cast<uint32>(ENetLeaveReason::ProtocolMismatch));
}

// The host changed level while the client was loading the last one, so its ids would name other entities.
TEST(NetJoin, AClientReadyForAMapTheHostHasLeftWaitsForTheNextOne)
{
    FJoinHost Host;
    Host.ReceiveReady(Host.State.Schema, Host.State.MapSerial - 1);
    EXPECT_FALSE(Host.HasJoined());
    EXPECT_TRUE(Host.Transport->CloseReasons.IsEmpty()) << "it is on its way here, not at fault";

    Host.ReceiveReady(Host.State.Schema, Host.State.MapSerial);
    EXPECT_TRUE(Host.HasJoined());
}

TEST(NetJoin, OnlyAClientThatKeepsSendingTooMuchIsKicked)
{
    FJoinHost Host;
    Host.ReceiveReady(Host.State.Schema, Host.State.MapSerial);
    const int32  Allowed    = GetDefault<CNetworkSettings>()->MaxBytesFromClient;
    const SIZE_T PerMessage = 1024;
    const int32  PerSecond  = Allowed / static_cast<int32>(PerMessage);

    double Now = 100.0;
    for (int32 Second = 0; Second < 60; ++Second, Now += 1.0)
    {
        for (int32 Index = 0; Index < PerSecond; ++Index)
        {
            ASSERT_TRUE(NetworkSystemInternal::MaySend(Host.State, kClient, PerMessage, Now)) << "within what it may send";
        }
    }

    bool bServed = true;
    for (int32 Second = 0; Second < 15 && bServed; ++Second, Now += 1.0)
    {
        for (int32 Index = 0; Index < PerSecond * 2 && bServed; ++Index)
        {
            bServed = NetworkSystemInternal::MaySend(Host.State, kClient, PerMessage, Now);
        }
    }
    EXPECT_FALSE(bServed);
    ASSERT_EQ(Host.Transport->CloseReasons.Num(), 1);
    EXPECT_EQ(Host.Transport->CloseReasons[0], static_cast<uint32>(ENetLeaveReason::Kicked));
    EXPECT_FALSE(Host.State.ClientViews[kClient].bJoined);
}

TEST(NetRpc, ACallOnAnEntityWithoutAnIdGoesOutOnceItHasOne)
{
    FCallHost Host;
    Host.State.EarlyCalls.Add(FNetEarlyCall{ Host.Entity, FScriptRpcCall{ .RpcId = 5, .Target = ERpcTarget::Broadcast } });
    Host.Mint();
    NetworkSystemInternal::SendEarlyCalls(Host.Registry, Host.State);
    EXPECT_TRUE(Host.State.EarlyCalls.IsEmpty());
    EXPECT_TRUE(Host.IsOwed(kClient));
}

TEST(NetRpc, AReliableCallIsKeptForAClientStillWaitingForTheEntity)
{
    FCallHost Host;
    const uint32 Guid = Host.Mint();
    FScriptRpcCall Call{ .RpcId = 5, .Target = ERpcTarget::Broadcast };
    NetworkSystemInternal::SendToClients(Host.State, Guid, 0, Call);
    EXPECT_TRUE(Host.IsOwed(kClient));
    EXPECT_FALSE(Host.IsOwed(kBystander)) << "it could not tell what the call is about";
    ASSERT_EQ(Host.State.MissedCalls.Num(), 1);
    EXPECT_EQ(Host.State.MissedCalls[0].Guid, Guid);

    Call.Flags = ENetFlags::Unreliable;
    NetworkSystemInternal::SendToClients(Host.State, Guid, 0, Call);
    EXPECT_EQ(Host.State.MissedCalls.Num(), 1) << "an unreliable call is about now, so nobody keeps it";
}

TEST(NetRpc, ACallForTheOwnerReachesNobodyElse)
{
    FCallHost Host;
    const uint32 Guid = Host.Mint();
    Host.State.ClientViews[kBystander].Relevant.FindOrAdd(Guid, FRelevantEntry{});
    FScriptRpcCall Call{ .RpcId = 5, .Target = ERpcTarget::Owner };
    NetworkSystemInternal::SendToClients(Host.State, Guid, kBystander, Call);
    EXPECT_FALSE(Host.IsOwed(kClient));
    EXPECT_TRUE(Host.IsOwed(kBystander));
}
