#pragma once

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
#include "World/Entity/Components/TransformComponent.h"
#include "World/Net/NetInterpolation.h"
#include "World/Subsystems/WorldSettings.h"

namespace Lumina::NetworkSystemInternal
{
    inline constexpr uint32 kPlayer = 1;

    // A host that runs its whole send every tick, one client that takes what the test lets through, and any number that take everything.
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
        uint32 SpawnsSent  = 0;
        uint32 SpawnBytes  = 0;

        TVector<TVector<uint8>> HeldBack;

        // What the others were sent in the last tick, by connection.
        THashMap<uint32, TVector<TVector<uint8>>> SentToOthers;
        TVector<TVector<uint8>>                   SentToClient;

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

            Pawn = Join(kPlayer, FVector3(0.0f));
        }

        ~FHostAndClient()
        {
            if (bOwnsCommandLine)
            {
                Global::GCommandLine = nullptr;
            }
        }

        // Returns the pawn of the player.
        ECS::FEntity Join(uint32 Connection, const FVector3& At)
        {
            const ECS::FEntity Body = Add(At);
            Host.Get<ECS::Write<SNetworkComponent>>(Body).OwningConnectionId = Connection;
            HostState->ClientViews[Connection].bJoined = true;
            HostState->ReadyClientIds.Add(Connection);
            return Body;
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

            if (!bHoldReliable)
            {
                for (const TVector<uint8>& Late : HeldBack) { Take(Late); }
                HeldBack.Reset();
            }
            SentToOthers.Empty();
            SentToClient.Reset();
            for (int32 Index = 0; Index < Wire->Sent.Num(); ++Index)
            {
                const TVector<uint8>& Packet = Wire->Sent[Index];
                if (Wire->To[Index] != kPlayer)
                {
                    SentToOthers[Wire->To[Index]].Add(Packet);
                    if (Wire->Modes[Index] != ESendMode::Reliable) { Confirm(Wire->To[Index], Packet); }
                    continue;
                }
                SentToClient.Add(Packet);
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
            Wire->To.Reset();

            RefreshNetRoles(Client, *ClientState, false);
            DropFollowedPoses(Client);
            ReleaseHeldPoses(Client, *ClientState);

            TVector<uint8> Ack;
            if (NetProperties::WriteAck(ClientState->PropertyAcks, Time, Ack))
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

        void Confirm(uint32 Connection, const TVector<uint8>& Packet)
        {
            Net::ForEachFramedMessage(Packet.GetData(), static_cast<SIZE_T>(Packet.Num()), [&](const uint8* Msg, SIZE_T Size)
            {
                uint32 Seq = 0;
                NetProperties::ReadPacketHeader(Msg, Size, Seq);
                NetProperties::ApplyAck(HostState->ClientViews[Connection].Properties, Seq, ~0ull);
            });
        }

        void Count(const TVector<uint8>& Packet)
        {
            Net::ForEachFramedMessage(Packet.GetData(), static_cast<SIZE_T>(Packet.Num()), [&](const uint8* Msg, SIZE_T Size)
            {
                if (static_cast<ENetMessage>(Msg[0]) == ENetMessage::TransformSnapshot)
                {
                    FNetArchive Reader(Msg, Size);
                    uint8  Type = 0;
                    uint32 Seq  = 0;
                    double At   = 0.0;
                    Reader << Type << Seq << At;
                    EXPECT_TRUE(ReadPoseRuns(Reader, [&](uint32, FNetReceivedPose&) { ++PosesSent; }));
                }
                else if (static_cast<ENetMessage>(Msg[0]) == ENetMessage::PropertyPacket)
                {
                    ++UpdatesSent;
                }
                else if (static_cast<ENetMessage>(Msg[0]) == ENetMessage::SpawnEntity)
                {
                    ++SpawnsSent;
                    SpawnBytes += static_cast<uint32>(Size);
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
                case ENetMessage::OwnershipUpdate:   ApplyOwnershipUpdate(Client, *ClientState, Msg, Size); break;
                case ENetMessage::NameExport:        Net::ApplyNameExport(ClientState->InNames, Msg, Size); break;
                case ENetMessage::ObjectExport:      Net::ApplyObjectExport(ClientState->InObjects, Msg, Size); break;
                default: break;
                }
            });
        }
    };
}
