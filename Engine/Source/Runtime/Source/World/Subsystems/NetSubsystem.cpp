#include "RuntimePCH.h"
#include "World/Subsystems/NetSubsystem.h"
#include "World/World.h"

#include "Networking/INetworkRuntime.h"
#include "Networking/NetBackend.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "Scripting/ScriptNet.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace NetSubsystemInternal
    {
        template<typename TEvent>
        void Relay(ECS::FEventQueues& Queues, ECS::TEventReader<TEvent>& Reader, TScriptDelegate<TEvent>& Delegate)
        {
            for (const TEvent& Event : ECS::ReadEvents(Queues, Reader))
            {
                Delegate.Broadcast(Event);
            }
        }
    }

    void CNetSubsystem::DispatchSessionEvents()
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return;
        }
        NetInterpolation::SettleFollowed(*World);

        // Read every frame, even with nothing bound, so a handler bound later never sees a stale join.
        for (const SNetSessionEvent& Event : ECS::ReadEvents(World->GetEvents(), SessionEvents))
        {
            switch (Event.Kind)
            {
                case ENetSessionEventKind::ClientJoined:
                {
                    Kept.ForEach([&](ECS::FComponentTypeID TypeID, const void* Message)
                    {
                        SendMessageOfType({ .Target = ENetMessageTarget::Client, .Connection = Event.ConnectionId }, TypeID, Message);
                    });
                    OnClientJoined.Broadcast(Event.ConnectionId);
                    break;
                }
                case ENetSessionEventKind::ClientLeft:   OnClientLeft.Broadcast(Event.ConnectionId);   break;
                case ENetSessionEventKind::JoinedHost:   OnJoinedHost.Broadcast();                     break;
                case ENetSessionEventKind::LeftHost:     OnLeftHost.Broadcast(Event.Reason);           break;
            }
        }

        using namespace NetSubsystemInternal;
        ECS::FEventQueues& Queues = World->GetEvents();
        Relay(Queues, OwnershipEvents, OnOwnershipChanged);
        Relay(Queues, SpawnEvents, OnEntitySpawned);
        Relay(Queues, DespawnEvents, OnEntityDespawned);
        Relay(Queues, TearOffEvents, OnEntityTornOff);
        Relay(Queues, PredictedSpawnEvents, OnPredictedSpawnResolved);
    }

    bool CNetSubsystem::IsHost()
    {
        CWorld* World = GetWorld();
        return World == nullptr || World->GetNetMode() != ENetMode::Client;
    }

    bool CNetSubsystem::IsOwner(ECS::FEntity Entity)
    {
        return !IsEntityNetworked(Entity) || GetOwner(Entity) == GetLocalConnection();
    }

    bool CNetSubsystem::IsProxy(ECS::FEntity Entity)
    {
        return !IsOwner(Entity);
    }

    uint32 CNetSubsystem::GetRpcCaller()
    {
        return ScriptNet::IsReceiving() ? ScriptNet::ReceivingCaller() : GetLocalConnection();
    }

    uint32 CNetSubsystem::GetLocalConnection()
    {
        return GetNetworkRuntime().GetLocalConnectionId(GetWorld());
    }

    void CNetSubsystem::GetConnections(TVector<uint32>& OutConnections)
    {
        OutConnections.Reset();
        GetNetworkRuntime().GetConnectionIds(GetWorld(), OutConnections);
    }

    FString CNetSubsystem::GetConnectionAddress(uint32 ConnectionId)
    {
        return GetNetworkRuntime().GetConnectionAddress(GetWorld(), ConnectionId);
    }

    uint32 CNetSubsystem::GetPing(uint32 ConnectionId)
    {
        return GetNetworkRuntime().GetConnectionPing(GetWorld(), ConnectionId);
    }

    FString CNetSubsystem::GetConnectionOption(uint32 ConnectionId, const FString& Key)
    {
        return GetNetworkRuntime().GetConnectionOption(GetWorld(), ConnectionId, Key);
    }

    bool CNetSubsystem::Kick(uint32 ConnectionId, bool bBan)
    {
        return GetNetworkRuntime().KickConnection(GetWorld(), ConnectionId, bBan);
    }

    bool CNetSubsystem::TransferClient(uint32 ConnectionId, const FString& Address)
    {
        return IsHost() && GetNetworkRuntime().TransferConnection(GetWorld(), ConnectionId, Address);
    }

    CNetBackend* CNetSubsystem::GetBackend()
    {
        const FWorldContext* Context = GetWorld()->GetWorldContext();
        return Context != nullptr ? Context->Backend.Get() : nullptr;
    }

    bool CNetSubsystem::IsEntityNetworked(ECS::FEntity Entity)
    {
        return GetNetworkRuntime().IsEntityNetworked(GetWorld(), Entity);
    }

    uint32 CNetSubsystem::GetOwner(ECS::FEntity Entity)
    {
        return GetNetworkRuntime().GetEntityOwner(GetWorld(), Entity);
    }

    bool CNetSubsystem::SetOwner(ECS::FEntity Entity, uint32 ConnectionId)
    {
        CWorld* World = GetWorld();
        if (ECS::FCommandBus::ShouldDefer())
        {
            World->GetCommandBus().Enqueue([World, Entity, ConnectionId] { GetNetworkRuntime().SetEntityOwner(World, Entity, ConnectionId); });
            return IsHost();
        }
        return GetNetworkRuntime().SetEntityOwner(World, Entity, ConnectionId);
    }

    bool CNetSubsystem::SetVisibleTo(ECS::FEntity Entity, uint32 ConnectionId, bool bVisible)
    {
        CWorld* World = GetWorld();
        if (ECS::FCommandBus::ShouldDefer())
        {
            World->GetCommandBus().Enqueue([World, Entity, ConnectionId, bVisible] { GetNetworkRuntime().SetEntityVisibleTo(World, Entity, ConnectionId, bVisible); });
            return IsHost();
        }
        return GetNetworkRuntime().SetEntityVisibleTo(World, Entity, ConnectionId, bVisible);
    }

    bool CNetSubsystem::SetVisibleLayers(uint32 ConnectionId, uint32 Layers)
    {
        CWorld* World = GetWorld();
        if (ECS::FCommandBus::ShouldDefer())
        {
            World->GetCommandBus().Enqueue([World, ConnectionId, Layers] { GetNetworkRuntime().SetConnectionLayers(World, ConnectionId, Layers); });
            return IsHost();
        }
        return GetNetworkRuntime().SetConnectionLayers(World, ConnectionId, Layers);
    }

    bool CNetSubsystem::SendScriptMessage(uint32 Target, uint32 Connection, uint32 TypeId, void* Message, ENetFlags Flags, FVector3 Center, float Range)
    {
        const FNetMessageRoute Route{ .Target = static_cast<ENetMessageTarget>(Target), .Connection = Connection, .Flags = Flags, .Center = Center, .Range = Range };
        return Target <= static_cast<uint32>(ENetMessageTarget::Everyone) && SendMessageOfType(Route, static_cast<ECS::FComponentTypeID>(TypeId), Message);
    }

    void CNetSubsystem::RegisterScriptMessage(uint32 TypeId, uint32 SenderOffset, void* EntityOffsets, uint32 NumEntities, void* NameOffsets, uint32 NumNames, const FString& Fields)
    {
        FScriptNetMessageLayout Layout;
        Layout.SenderOffset = SenderOffset;
        Layout.EntityOffsets.Append(static_cast<const uint32*>(EntityOffsets), static_cast<int32>(NumEntities));
        Layout.NameOffsets.Append(static_cast<const uint32*>(NameOffsets), static_cast<int32>(NumNames));
        Scripting::FManagedTypeRegistry::Get().GetNetMessages().RegisterScript(static_cast<ECS::FComponentTypeID>(TypeId), Move(Layout), FStringView(*Fields, Fields.Len()));
    }

    bool CNetSubsystem::SendMessageOfType(const FNetMessageRoute& Route, ECS::FComponentTypeID TypeID, const void* Message)
    {
        if (Message == nullptr)
        {
            return false;
        }
        CWorld* World = GetWorld();
        if (ECS::FCommandBus::ShouldDefer())
        {
            World->GetCommandBus().Enqueue([this, Route, TypeID, Copy = FNetMessageCopy(TypeID, Message)] { SendMessageOfType(Route, TypeID, Copy.GetData()); });
            return true;
        }
        return GetNetworkRuntime().SendNetMessage(World, Route, TypeID, Message);
    }

    bool CNetSubsystem::KeepMessageOfType(ECS::FComponentTypeID TypeID, uint64 Key, const void* Message)
    {
        if (Message == nullptr || !IsHost())
        {
            return false;
        }
        if (ECS::FCommandBus::ShouldDefer())
        {
            GetWorld()->GetCommandBus().Enqueue([this, TypeID, Key, Copy = FNetMessageCopy(TypeID, Message)] { KeepMessageOfType(TypeID, Key, Copy.GetData()); });
            return true;
        }
        Kept.Keep(TypeID, Key, Message);
        SendMessageOfType({ .Target = ENetMessageTarget::Clients }, TypeID, Message);
        return true;
    }

    bool CNetSubsystem::ForgetMessageOfType(ECS::FComponentTypeID TypeID, uint64 Key)
    {
        if (ECS::FCommandBus::ShouldDefer())
        {
            GetWorld()->GetCommandBus().Enqueue([this, TypeID, Key] { Kept.Forget(TypeID, Key); });
            return true;
        }
        return Kept.Forget(TypeID, Key);
    }

    void CNetSubsystem::ForgetMessagesOfType(ECS::FComponentTypeID TypeID)
    {
        GetWorld()->EditStructure([this, TypeID](ECS::FRegistry&) { Kept.ForgetAll(TypeID); });
    }

    bool CNetSubsystem::KeepScriptMessage(uint32 TypeId, uint64 Key, void* Message)
    {
        return KeepMessageOfType(static_cast<ECS::FComponentTypeID>(TypeId), Key, Message);
    }

    bool CNetSubsystem::ForgetScriptMessage(uint32 TypeId, uint64 Key)
    {
        return ForgetMessageOfType(static_cast<ECS::FComponentTypeID>(TypeId), Key);
    }

    void CNetSubsystem::ForgetScriptMessages(uint32 TypeId)
    {
        ForgetMessagesOfType(static_cast<ECS::FComponentTypeID>(TypeId));
    }

    void CNetSubsystem::TearOff(ECS::FEntity Entity)
    {
        CWorld* World = GetWorld();
        World->EditStructure([World, Entity](ECS::FRegistry&) { GetNetworkRuntime().TearOff(World, Entity); });
    }

    void CNetSubsystem::MarkEntityDirty(ECS::FEntity Entity)
    {
        CWorld* World = GetWorld();
        World->EditStructure([World, Entity](ECS::FRegistry&) { GetNetworkRuntime().MarkEntityDirty(World, Entity); });
    }

    uint32 CNetSubsystem::EntityToNetId(ECS::FEntity Entity)
    {
        return GetNetworkRuntime().EntityToNetId(GetWorld(), Entity);
    }

    ECS::FEntity CNetSubsystem::NetIdToEntity(uint32 NetId)
    {
        return GetNetworkRuntime().NetIdToEntity(GetWorld(), NetId);
    }

    bool CNetSubsystem::IsJoined()
    {
        return IsHost() || GetNetworkRuntime().IsJoined(GetWorld());
    }

    ECS::FEntity CNetSubsystem::GetOwnedPawn(uint32 ConnectionId)
    {
        return GetNetworkRuntime().FindOwnedPawn(GetWorld(), ConnectionId);
    }

    void CNetSubsystem::AddRemotePose(ECS::FEntity Entity, double Time, FVector3 Location, FQuat Rotation)
    {
        AddRemoteCharacterPose(Entity, Time, Location, Rotation, false, 0);
    }

    void CNetSubsystem::AddRemoteCharacterPose(ECS::FEntity Entity, double Time, FVector3 Location, FQuat Rotation, bool bCrouched, int32 JumpCount)
    {
        CWorld* World = GetWorld();
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (!Registry.IsValid(Entity) || (IsEntityNetworked(Entity) && IsOwner(Entity)))
        {
            return;
        }

        // A pose that arrives out of order has already been drawn past.
        FNetInterpState& Ring = Registry.GetOrEmplace<FNetInterpolation>(Entity).Ring;
        if (Ring.Count > 0 && Time <= Ring.Newest().Time)
        {
            return;
        }
        Ring.Push(Time, Location, Rotation, FNetCharacterMoveState::Pack(bCrouched, JumpCount));
        NetInterpolation::Follow(*World, Entity);

        FNetInterpClock& Clock = Registry.Ctx().GetOrEmplace<FNetInterpClock>();
        Clock.LatestServerTime = Math::Max(Clock.LatestServerTime, Time);
    }

    void CNetSubsystem::StopRemoteMovement(ECS::FEntity Entity)
    {
        if (CWorld* World = GetWorld(); World->GetEntityRegistry().IsValid(Entity))
        {
            NetInterpolation::Release(*World, Entity);
        }
    }

    void CNetSubsystem::SetSmoothing(const SNetSmoothing& Smoothing)
    {
        GetWorld()->GetEntityRegistry().Ctx().GetOrEmplace<FNetInterpClock>().Smoothing = Smoothing;
    }

    uint32 CNetSubsystem::PredictSpawn(ECS::FEntity StandIn, bool bKeepStandIn)
    {
        return GetNetworkRuntime().PredictSpawn(GetWorld(), StandIn, bKeepStandIn);
    }

    void CNetSubsystem::ConfirmPredictedSpawn(ECS::FEntity Entity, uint32 ConnectionId, uint32 Key)
    {
        CWorld* World = GetWorld();
        World->EditStructure([World, Entity, ConnectionId, Key](ECS::FRegistry&) { GetNetworkRuntime().ConfirmPredictedSpawn(World, Entity, ConnectionId, Key); });
    }

    CNetSubsystem* GetSystemNet(CWorld& World)
    {
        return World.GetNet();
    }
}
