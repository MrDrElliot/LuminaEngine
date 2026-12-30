#include <gtest/gtest.h>

#include "Components/NetworkComponent.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/NetPropertyDelivery.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Net/NetworkSystemInternal.h"
#include "RecordingTransport.h"
#include "Systems/NetworkSystem.h"
#include "TaskSystem/TaskSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/ProjectileComponent.h"
#include "World/Entity/Components/RagdollLocomotionComponent.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/TransformUtils.h"
#include "World/Net/NetInterpolation.h"
#include "World/Subsystems/WorldSettings.h"

using namespace Lumina;
using namespace Lumina::NetworkSystemInternal;

namespace
{
    constexpr uint32 kPlayer = 1;

    // A host that runs its whole send every tick, and one client that takes what the test lets through.
    struct FHostAndClient
    {
        ECS::FRegistry        Host;
        FNetWorldState*       HostState = nullptr;
        FRecordingTransport*  Wire      = nullptr;
        ECS::FRegistry        Client;
        FNetWorldState*       ClientState = nullptr;
        ECS::FEntity          Pawn = ECS::NullEntity;
        SDefaultWorldSettings Settings;
        FCommandLine          CommandLine;
        bool                  bOwnsCommandLine = Global::GCommandLine == nullptr;
        double                Time = 0.0;

        // What reaches the client, by whether the packet was reliable.
        bool bDropUnreliable = false;
        bool bHoldReliable   = false;

        // Counted as sent, whether or not they arrive.
        uint32 PosesSent   = 0;
        uint32 UpdatesSent = 0;

        TVector<TVector<uint8>> HeldBack;

        FHostAndClient()
        {
            RegisterPendingTypes();
            if (!Jobs::IsRuntimeRunning())
            {
                Jobs::Initialize();
            }
            if (bOwnsCommandLine)
            {
                Global::GCommandLine = &CommandLine;
            }
            HostState           = &Host.Ctx().Emplace<FNetWorldState>();
            HostState->Registry = &Host;
            Wire                = new FRecordingTransport();
            HostState->Transport.reset(Wire);
            HostState->bHost    = true;
            TrackReplicatedChanges(Host, *HostState);
            Host.GetSignals<SNetworkComponent>().OnDestroy.Connect<&OnNetworkComponentDestroyed>();
            ClientState              = &Client.Ctx().Emplace<FNetWorldState>();
            ClientState->Registry    = &Client;
            ClientState->LocalPeerId = kPlayer;

            Pawn = Add(FVector3(0.0f));
            Host.Get<ECS::Write<SNetworkComponent>>(Pawn).OwningConnectionId = kPlayer;
            HostState->ClientViews[kPlayer].bJoined = true;
            HostState->ReadyClientIds.Add(kPlayer);
        }

        ~FHostAndClient()
        {
            if (bOwnsCommandLine)
            {
                Global::GCommandLine = nullptr;
            }
        }

        ECS::FEntity Add(const FVector3& At)
        {
            const ECS::FEntity Entity = Host.Create();
            Host.Emplace<STransformComponent>(Entity).Transform = FTransform(At);
            Host.Emplace<SNetworkComponent>(Entity);
            return Entity;
        }

        // Placed in the map, so both have it from the start.
        ECS::FEntity Place(const FVector3& At, uint32 Guid)
        {
            const ECS::FEntity Entity = Add(At);
            Host.Emplace<SProjectileComponent>(Entity);
            Host.Get<ECS::Write<SNetworkComponent>>(Entity).NetGUID = SNetGUID{ Guid };
            HostState->GuidTable.Register(SNetGUID{ Guid }, Entity);

            const ECS::FEntity Mirror = Client.Create();
            Client.Emplace<STransformComponent>(Mirror).Transform = FTransform(At);
            Client.Emplace<SProjectileComponent>(Mirror);
            Client.Emplace<SNetworkComponent>(Mirror).NetGUID = SNetGUID{ Guid };
            ClientState->GuidTable.Register(SNetGUID{ Guid }, Mirror);
            return Entity;
        }

        void MoveTo(ECS::FEntity Entity, const FVector3& At)
        {
            Host.Get<ECS::Write<STransformComponent>>(Entity).Transform.SetLocation(At);
        }

        ECS::FEntity OnClient(ECS::FEntity Entity) const
        {
            return ClientState->GuidTable.Find(Host.Get<ECS::Read<SNetworkComponent>>(Entity).NetGUID);
        }

        // Where the client has the entity once its smoothing has caught up.
        FVector3 ShownAt(ECS::FEntity Entity) const
        {
            const ECS::FEntity Mirror = OnClient(Entity);
            const FNetInterpolation* Remote = Client.TryGet<ECS::Read<FNetInterpolation>>(Mirror);
            return Remote != nullptr && Remote->Ring.Count > 0 ? Remote->Ring.Newest().Pos : Client.Get<ECS::Read<STransformComponent>>(Mirror).GetLocation();
        }

        void Tick(int32 Ticks = 1)
        {
            for (int32 Index = 0; Index < Ticks; ++Index)
            {
                TickOnce();
            }
        }

    private:

        void TickOnce()
        {
            Time += 1.0 / 60.0;
            RefreshNetRoles(Host, *HostState, true);
            DropFollowedPoses(Host);
            MarkSyncChanges(Host, *HostState);
            MaintainDynamicLifetime(Host, *HostState);
            ReplicateMapDespawns(*HostState);
            ServerReplicateRelevant(Host, *HostState, Settings, 1.0f / 60.0f, Time);

            for (int32 Index = 0; Index < Wire->Sent.Num(); ++Index)
            {
                const TVector<uint8>& Packet = Wire->Sent[Index];
                Count(Packet);
                if (Wire->Modes[Index] != ESendMode::Reliable)
                {
                    if (!bDropUnreliable) { Take(Packet); }
                }
                else if (bHoldReliable)
                {
                    HeldBack.Add(Packet);
                }
                else
                {
                    Take(Packet);
                }
            }
            Wire->Sent.Reset();
            Wire->Modes.Reset();

            if (!bHoldReliable)
            {
                for (const TVector<uint8>& Late : HeldBack) { Take(Late); }
                HeldBack.Reset();
            }
            RefreshNetRoles(Client, *ClientState, false);
            DropFollowedPoses(Client);
            ReleaseHeldPoses(Client, *ClientState);

            TVector<uint8> Ack;
            if (NetProperties::WriteAck(ClientState->PropertyAcks, Ack))
            {
                Net::ForEachFramedMessage(Ack.GetData(), static_cast<SIZE_T>(Ack.Num()), [&](const uint8* Msg, SIZE_T Size)
                {
                    uint32 Latest = 0;
                    uint64 Bits   = 0;
                    EXPECT_TRUE(NetProperties::ReadAck(Msg, Size, Latest, Bits));
                    NetProperties::ApplyAck(HostState->ClientViews[kPlayer].Properties, Latest, Bits);
                });
            }
        }

        void Count(const TVector<uint8>& Packet)
        {
            Net::ForEachFramedMessage(Packet.GetData(), static_cast<SIZE_T>(Packet.Num()), [&](const uint8* Msg, SIZE_T Size)
            {
                if (static_cast<ENetMessage>(Msg[0]) == ENetMessage::TransformSnapshot)
                {
                    FNetArchive Reader(Msg, Size);
                    uint8  Type  = 0;
                    uint32 Seq   = 0;
                    double At    = 0.0;
                    uint16 Poses = 0;
                    Reader << Type << Seq << At << Poses;
                    PosesSent += Poses;
                }
                else if (static_cast<ENetMessage>(Msg[0]) == ENetMessage::PropertyPacket)
                {
                    ++UpdatesSent;
                }
            });
        }

        void Take(const TVector<uint8>& Packet)
        {
            Net::ForEachFramedMessage(Packet.GetData(), static_cast<SIZE_T>(Packet.Num()), [&](const uint8* Msg, SIZE_T Size)
            {
                switch (static_cast<ENetMessage>(Msg[0]))
                {
                case ENetMessage::TransformSnapshot: ApplyTransformSnapshot(Client, *ClientState, Msg, Size); break;
                case ENetMessage::SpawnEntity:       ApplySpawnEntity(Client, *ClientState, Msg, Size); break;
                case ENetMessage::DespawnEntity:     ApplyDespawnEntity(Client, *ClientState, Msg, Size); break;
                case ENetMessage::PropertyUpdate:    ApplyPropertyUpdate(Client, *ClientState, Msg, Size); break;
                case ENetMessage::PropertyPacket:    ApplyPropertyPacket(Client, *ClientState, Msg, Size); break;
                case ENetMessage::PropertyFence:     ApplyPropertyFence(*ClientState, Msg, Size); break;
                case ENetMessage::NameExport:        Net::ApplyNameExport(ClientState->InNames, Msg, Size); break;
                default: break;
                }
            });
        }
    };
}

TEST(NetHostToClient, WhatNeverMovesCostsNothingOnceItIsKnown)
{
    FHostAndClient Scene;
    for (int32 Index = 0; Index < 50; ++Index)
    {
        Scene.Add(FVector3(static_cast<float>(Index), 0.0f, 5.0f));
        Scene.Place(FVector3(static_cast<float>(Index), 0.0f, -5.0f), static_cast<uint32>(Index + 1));
    }
    Scene.Tick(120);
    EXPECT_GT(Scene.PosesSent, 0u);

    Scene.PosesSent   = 0;
    Scene.UpdatesSent = 0;
    Scene.Tick(600);
    EXPECT_EQ(Scene.PosesSent, 0u);
    EXPECT_EQ(Scene.UpdatesSent, 0u);
}

TEST(NetHostToClient, ALostLastMoveIsSentAgain)
{
    FHostAndClient Scene;
    const ECS::FEntity Crate = Scene.Add(FVector3(3.0f, 0.0f, 0.0f));
    Scene.Tick(60);

    Scene.bDropUnreliable = true;
    Scene.MoveTo(Crate, FVector3(8.0f, 0.0f, 0.0f));
    Scene.Tick(30);
    EXPECT_NEAR(Scene.ShownAt(Crate).x, 3.0f, 0.01f);

    Scene.bDropUnreliable = false;
    Scene.Tick(30);
    EXPECT_NEAR(Scene.ShownAt(Crate).x, 8.0f, 0.01f);
}

TEST(NetHostToClient, APoseThatOvertakesItsSpawnWaitsForIt)
{
    FHostAndClient Scene;
    Scene.Tick(30);

    Scene.bHoldReliable = true;
    const ECS::FEntity Crate = Scene.Add(FVector3(3.0f, 0.0f, 0.0f));
    Scene.Tick(10);
    Scene.MoveTo(Crate, FVector3(6.0f, 0.0f, 0.0f));
    Scene.Tick(30);
    EXPECT_EQ(Scene.OnClient(Crate), ECS::NullEntity);
    EXPECT_TRUE(Scene.ClientState->HeldPoses.Contains(Scene.Host.Get<ECS::Read<SNetworkComponent>>(Crate).NetGUID.Value));

    Scene.PosesSent     = 0;
    Scene.bHoldReliable = false;
    Scene.Tick(2);
    EXPECT_NEAR(Scene.ShownAt(Crate).x, 6.0f, 0.01f);
    EXPECT_EQ(Scene.PosesSent, 0u) << "the host was told it had arrived";
}

TEST(NetHostToClient, AChangeOutOfSightIsToldWhenItComesIntoView)
{
    FHostAndClient Scene;
    const ECS::FEntity Far = Scene.Place(FVector3(1000.0f, 0.0f, 0.0f), 1);
    Scene.Tick(30);

    Scene.UpdatesSent = 0;
    Scene.Host.Get<ECS::Write<SProjectileComponent>>(Far).GravityScale = 7.0f;
    Scene.Tick(60);
    EXPECT_EQ(Scene.UpdatesSent, 0u);

    Scene.MoveTo(Scene.Pawn, FVector3(990.0f, 0.0f, 0.0f));
    Scene.Tick(30);
    EXPECT_FLOAT_EQ(Scene.Client.Get<ECS::Read<SProjectileComponent>>(Scene.OnClient(Far)).GravityScale, 7.0f);
}

TEST(NetHostToClient, AnEntityWithNoPlaceInTheWorldReachesEveryone)
{
    FHostAndClient Scene;
    const ECS::FEntity Score = Scene.Host.Create();
    Scene.Host.Emplace<SNetworkComponent>(Score);
    Scene.Host.Emplace<SProjectileComponent>(Score).GravityScale = 3.0f;
    Scene.MoveTo(Scene.Pawn, FVector3(4000.0f, 0.0f, 0.0f));
    Scene.Tick(30);

    ASSERT_NE(Scene.OnClient(Score), ECS::NullEntity);
    EXPECT_FLOAT_EQ(Scene.Client.Get<ECS::Read<SProjectileComponent>>(Scene.OnClient(Score)).GravityScale, 3.0f);
}

TEST(NetHostToClient, AnEntityThatStreamsAgainSaysWhereItIs)
{
    FHostAndClient Scene;
    const ECS::FEntity Crate = Scene.Add(FVector3(3.0f, 0.0f, 0.0f));
    Scene.Tick(60);

    Scene.Host.Get<ECS::Write<SNetworkComponent>>(Crate).bReplicatesMovement = false;
    Scene.Tick(10);
    Scene.MoveTo(Crate, FVector3(9.0f, 0.0f, 0.0f));
    Scene.Tick(10);
    Scene.Host.Get<ECS::Write<SNetworkComponent>>(Crate).bReplicatesMovement = true;
    Scene.Tick(20);
    EXPECT_NEAR(Scene.ShownAt(Crate).x, 9.0f, 0.01f);
}

TEST(NetHostToClient, WhatASocketLetsGoOfSaysWhereItLands)
{
    FHostAndClient Scene;
    const ECS::FEntity Rifle = Scene.Add(FVector3(3.0f, 0.0f, 0.0f));
    Scene.Host.Emplace<SSocketAttachmentComponent>(Rifle);
    Scene.Tick(60);

    Scene.PosesSent = 0;
    Scene.MoveTo(Rifle, FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(30);
    EXPECT_EQ(Scene.PosesSent, 0u) << "a socket places it on every peer";

    Scene.Host.Remove<SSocketAttachmentComponent>(Rifle);
    if (Scene.Client.HasAll<SSocketAttachmentComponent>(Scene.OnClient(Rifle)))
    {
        Scene.Client.Remove<SSocketAttachmentComponent>(Scene.OnClient(Rifle));
    }
    Scene.Tick(30);
    EXPECT_NEAR(Scene.ShownAt(Rifle).x, 5.0f, 0.01f);
}

TEST(NetHostToClient, AMapEntityDestroyedOnTheHostGoesFromTheClientToo)
{
    FHostAndClient Scene;
    const ECS::FEntity Seen   = Scene.Place(FVector3(5.0f, 0.0f, 0.0f), 1);
    const ECS::FEntity Unseen = Scene.Place(FVector3(1000.0f, 0.0f, 0.0f), 2);
    Scene.Tick(30);
    ASSERT_NE(Scene.OnClient(Seen), ECS::NullEntity);

    Scene.Host.Destroy(Seen);
    Scene.Host.Destroy(Unseen);
    Scene.Tick(10);
    EXPECT_EQ(Scene.ClientState->GuidTable.Find(SNetGUID{ 1 }), ECS::NullEntity);
    EXPECT_EQ(Scene.ClientState->GuidTable.Find(SNetGUID{ 2 }), ECS::NullEntity) << "its map gave it a copy, however far off";
    EXPECT_FALSE(Scene.HostState->MapRemovals.IsEmpty()) << "whoever joins later loads the map with both of them";
}

TEST(NetHostToClient, WhatOnlyItsOwnerMayKnowOfReachesNobodyElse)
{
    FHostAndClient Pair;
    const ECS::FEntity Pouch = Pair.Add(FVector3(2.0f, 0.0f, 0.0f));
    Pair.Host.Get<ECS::Write<SNetworkComponent>>(Pouch).bOnlyForOwner = true;
    Pair.Tick(3);
    EXPECT_EQ(Pair.OnClient(Pouch), ECS::NullEntity);

    Pair.Host.Get<ECS::Write<SNetworkComponent>>(Pouch).OwningConnectionId = kPlayer;
    Pair.Tick(3);
    EXPECT_NE(Pair.OnClient(Pouch), ECS::NullEntity);

    Pair.Host.Get<ECS::Write<SNetworkComponent>>(Pouch).OwningConnectionId = 0;
    Pair.Tick(3);
    EXPECT_EQ(Pair.OnClient(Pouch), ECS::NullEntity);
}

TEST(NetHostToClient, AHiddenEntityGoesAtOnceWithItsChildrenAndComesBackWhole)
{
    FHostAndClient Pair;
    const ECS::FEntity Ghost = Pair.Add(FVector3(2.0f, 0.0f, 0.0f));
    const ECS::FEntity Lamp  = Pair.Host.Create();
    Pair.Host.Emplace<STransformComponent>(Lamp);
    ECS::Utils::ReparentEntity(Pair.Host, Lamp, Ghost, false);
    InheritNetworking(Pair.Host, Ghost, nullptr);
    Pair.Tick(3);
    ASSERT_NE(Pair.OnClient(Ghost), ECS::NullEntity);
    ASSERT_NE(Pair.OnClient(Lamp), ECS::NullEntity);

    NetGraph::SetVisibleTo(Pair.Host, Ghost, kPlayer, false);
    Pair.Tick(2);
    EXPECT_EQ(Pair.OnClient(Ghost), ECS::NullEntity);
    EXPECT_EQ(Pair.OnClient(Lamp), ECS::NullEntity);

    const uint32 Updates = Pair.UpdatesSent;
    Pair.Host.Get<ECS::Write<SNetworkComponent>>(Ghost).NetUpdateFrequency = 12.0f;
    Pair.Tick(3);
    EXPECT_EQ(Pair.UpdatesSent, Updates);

    NetGraph::SetVisibleTo(Pair.Host, Ghost, kPlayer, true);
    Pair.Tick(3);
    ASSERT_NE(Pair.OnClient(Ghost), ECS::NullEntity);
    EXPECT_NE(Pair.OnClient(Lamp), ECS::NullEntity);
    EXPECT_FLOAT_EQ(Pair.Client.Get<ECS::Read<SNetworkComponent>>(Pair.OnClient(Ghost)).NetUpdateFrequency, 12.0f);
    EXPECT_FALSE(Pair.Host.HasAll<FNetHiddenFrom>(Ghost));
}

TEST(NetHostToClient, AClientSeesOnlyTheLayersItWasLeft)
{
    FHostAndClient Pair;
    const ECS::FEntity Here  = Pair.Add(FVector3(2.0f, 0.0f, 0.0f));
    const ECS::FEntity Other = Pair.Add(FVector3(3.0f, 0.0f, 0.0f));
    Pair.Host.Get<ECS::Write<SNetworkComponent>>(Other).VisibilityLayers = 2;
    Pair.Tick(3);
    EXPECT_NE(Pair.OnClient(Other), ECS::NullEntity);

    Pair.HostState->ClientViews[kPlayer].Layers = 1;
    Pair.Tick(3);
    EXPECT_NE(Pair.OnClient(Here), ECS::NullEntity);
    EXPECT_EQ(Pair.OnClient(Other), ECS::NullEntity);

    Pair.HostState->ClientViews[kPlayer].Layers = 2;
    Pair.Tick(3);
    EXPECT_EQ(Pair.OnClient(Here), ECS::NullEntity);
    EXPECT_NE(Pair.OnClient(Other), ECS::NullEntity);
    EXPECT_NE(Pair.OnClient(Pair.Pawn), ECS::NullEntity) << "its own pawn stays whatever layer it is on";
}

TEST(NetHostToClient, WhatTheOwnerWorksOutItselfIsKeptFromItAlone)
{
    FHostAndClient Pair;
    const ECS::FEntity Walker = Pair.Add(FVector3(2.0f, 0.0f, 0.0f));
    Pair.Host.Get<ECS::Write<SNetworkComponent>>(Walker).OwningConnectionId = kPlayer;
    Pair.Host.Emplace<SRagdollLocomotionComponent>(Walker).MoveInput = FVector3(1.0f, 0.0f, 0.0f);
    Pair.Tick(3);
    const auto Shown = [&] { return Pair.Client.Get<ECS::Read<SRagdollLocomotionComponent>>(Pair.OnClient(Walker)).MoveInput.x; };
    EXPECT_FLOAT_EQ(Shown(), 0.0f);

    Pair.Host.Get<ECS::Write<SRagdollLocomotionComponent>>(Walker).MoveInput.x = 0.5f;
    Pair.Tick(3);
    EXPECT_FLOAT_EQ(Shown(), 0.0f);

    Pair.Host.Get<ECS::Write<SNetworkComponent>>(Walker).OwningConnectionId = 0;
    NoteOwnerChange(Pair.Host, *Pair.HostState, Walker);
    Pair.Tick(3);
    EXPECT_FLOAT_EQ(Shown(), 0.5f);
}
