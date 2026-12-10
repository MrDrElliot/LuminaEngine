#include "LuminaNetworkRuntime.h"
#include "Core/Engine/EngineURL.h"
#include "Net/NetMultiTransport.h"
#include "Net/NetworkSystemInternal.h"
#include "Net/NetTransportProvider.h"
#include "Networking/NetworkEvents.h"
#include "Net/NetSimulation.h"
#include "World/ECS/Registry.h"

#include "NetworkGlobals.h"
#include "Components/NetworkComponent.h"
#include "Net/NetReplication.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/WorldManager.h"
#include "Net/NetWorldState.h"
#include "Net/NetLoadBots.h"
#include "Config/NetworkSettings.h"
#include "Core/Object/ObjectCore.h"
#include "Platform/Time/PlatformTime.h"
#include "Systems/NetworkSystem.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "Networking/INetworkTransport.h"

namespace Lumina
{
    FLuminaNetworkRuntime& FLuminaNetworkRuntime::Get()
    {
        static FLuminaNetworkRuntime Instance;
        return Instance;
    }

    void FLuminaNetworkRuntime::Initialize()
    {
        Network::Initialize();
        BotSwarm = FNetLoadBotSwarm::CreateFromCommandLine();
    }

    void FLuminaNetworkRuntime::Shutdown()
    {
        BotSwarm.reset();
        TravelCarries.Reset();
        Sessions.Leave();
        Network::Shutdown();
    }

    void FLuminaNetworkRuntime::Update()
    {
        for (INetTransportProvider* Provider : TransportProviders)
        {
            Provider->Tick();
        }
        if (BotSwarm != nullptr)
        {
            BotSwarm->Tick();
        }
        Sessions.Tick();
    }

    void FLuminaNetworkRuntime::RegisterSessionService(INetSessionService* Service)
    {
        Sessions.AddService(Service);
    }

    void FLuminaNetworkRuntime::UnregisterSessionService(INetSessionService* Service)
    {
        Sessions.RemoveService(Service);
    }

    bool FLuminaNetworkRuntime::CreateSession(CWorld* World, const SNetSessionSettings& Settings)
    {
        return Sessions.Create(World, Settings);
    }

    void FLuminaNetworkRuntime::LeaveSession()
    {
        Sessions.Leave();
    }

    const SNetSessionInfo* FLuminaNetworkRuntime::GetSession() const
    {
        return Sessions.GetSession();
    }

    bool FLuminaNetworkRuntime::FindSessions(FStringView Service)
    {
        return Sessions.Find(Service);
    }

    bool FLuminaNetworkRuntime::IsFindingSessions() const
    {
        return Sessions.IsFinding();
    }

    TSpan<const SNetSessionInfo> FLuminaNetworkRuntime::GetFoundSessions() const
    {
        return Sessions.GetFound();
    }

    bool FLuminaNetworkRuntime::JoinSession(CWorld* World, const SNetSessionInfo& Session, FStringView Options)
    {
        return Sessions.Join(World, Session, Options);
    }

    void FLuminaNetworkRuntime::RegisterTransportProvider(INetTransportProvider* Provider)
    {
        if (FindTransportProvider(Provider->GetName()) != nullptr)
        {
            LOG_ERROR("[Net] Transport '{}' is already registered, so a second plugin providing it is ignored.", Provider->GetName());
            return;
        }
        TransportProviders.Add(Provider);
        LOG_INFO("[Net] Transport '{}' registered.", Provider->GetName());
    }

    void FLuminaNetworkRuntime::UnregisterTransportProvider(INetTransportProvider* Provider)
    {
        TransportProviders.Remove(Provider);
    }

    INetTransportProvider* FLuminaNetworkRuntime::FindTransportProvider(FStringView Name) const
    {
        for (INetTransportProvider* Provider : TransportProviders)
        {
            if (Provider->GetName() == Name)
            {
                return Provider;
            }
        }
        return nullptr;
    }

    TUniquePtr<INetworkTransport> FLuminaNetworkRuntime::CreateClientTransport(FStringView Host)
    {
        for (INetTransportProvider* Provider : TransportProviders)
        {
            if (Provider->HandlesAddress(Host))
            {
                return Provider->CreateClientTransport(Host);
            }
        }
        return TUniquePtr<INetworkTransport>(Network::CreateTransport());
    }

    TUniquePtr<INetworkTransport> FLuminaNetworkRuntime::CreateServerTransport(const FWorldContext* Context)
    {
        TVector<TUniquePtr<INetworkTransport>> Transports;
        Transports.Emplace(Network::CreateTransport());
        if (Context != nullptr)
        {
            for (INetTransportProvider* Provider : TransportProviders)
            {
                if (TUniquePtr<INetworkTransport> Transport = Provider->CreateServerTransport(*Context))
                {
                    Transports.Add(Move(Transport));
                }
            }
        }
        if (Transports.Num() == 1)
        {
            return Move(Transports[0]);
        }
        return MakeUnique<FNetMultiTransport>(Move(Transports));
    }

    void FLuminaNetworkRuntime::OnWorldEntitiesLoaded(CWorld* World)
    {
        if (World == nullptr || World->GetNetMode() != ENetMode::Client)
        {
            return;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();

        // A server-only parent's children inherit that, and go with it.
        TVector<ECS::FEntity> Networked;
        for (ECS::FEntity Entity : Registry.View<ECS::Read<SNetworkComponent>>())
        {
            Networked.Add(Entity);
        }
        for (ECS::FEntity Entity : Networked)
        {
            NetworkSystemInternal::InheritNetworking(Registry, Entity);
        }

        // Collected first, since destroying while iterating the view it came from is the hazard.
        TVector<ECS::FEntity> ServerOnly;
        for (ECS::FEntity Entity : Registry.View<ECS::Read<SNetworkComponent>>())
        {
            if (!Registry.Get<ECS::Read<SNetworkComponent>>(Entity).bNetLoadOnClient)
            {
                ServerOnly.Add(Entity);
            }
        }

        for (ECS::FEntity Entity : ServerOnly)
        {
            Registry.Destroy(Entity);
        }
    }

    void FLuminaNetworkRuntime::OnLevelInstantiated(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities)
    {
        NetworkSystemInternal::OnLevelInstantiated(World, Instance, Entities);
    }

    void FLuminaNetworkRuntime::OnLevelUnloading(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities)
    {
        NetworkSystemInternal::OnLevelUnloading(World, Instance, Entities);
    }

    void FLuminaNetworkRuntime::OnEntityAttachmentChanged(CWorld* World, ECS::FEntity Entity)
    {
        if (World == nullptr)
        {
            return;
        }

        const ENetMode Mode = World->GetNetMode();
        if (Mode != ENetMode::ListenServer && Mode != ENetMode::DedicatedServer)
        {
            return;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();

        // An entity attached under a networked parent joins its replication, with its own children.
        const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity);
        if (Parent != ECS::NullEntity && Registry.HasAll<SNetworkComponent>(Parent))
        {
            NetworkSystemInternal::InheritNetworking(Registry, Parent);
        }
        if (Registry.HasAll<SNetworkComponent>(Entity))
        {
            Registry.EmplaceOrReplace<FNetDirty>(Entity);
        }
    }

    namespace
    {
        bool IsServerWorld(const CWorld* World)
        {
            const ENetMode Mode = World->GetNetMode();
            return Mode == ENetMode::ListenServer || Mode == ENetMode::DedicatedServer;
        }

        ECS::FRegistry& RegistryOf(const CWorld* World)
        {
            return const_cast<CWorld*>(World)->GetEntityRegistry();
        }

        FNetWorldState* StateOf(const CWorld* World)
        {
            if (World == nullptr || World->GetNetMode() == ENetMode::Standalone)
            {
                return nullptr;
            }
            return RegistryOf(World).Ctx().Find<FNetWorldState>();
        }

        const SNetworkComponent* NetOf(const CWorld* World, ECS::FEntity Entity)
        {
            ECS::FRegistry& Registry = RegistryOf(World);
            return Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
        }
    }

    int32 FLuminaNetworkRuntime::GetConnectedClientCount(const CWorld* World) const
    {
        const FNetWorldState* State = StateOf(World);
        return State != nullptr ? State->ReadyClientIds.Num() : 0;
    }

    void FLuminaNetworkRuntime::OnWorldTraveling(CWorld* OldWorld, CWorld* NewWorld, ENetMode NewMode)
    {
        FNetWorldState* State = StateOf(OldWorld);
        if (State == nullptr || State->Transport == nullptr)
        {
            return;
        }

        // A world that changes role, such as a client leaving for a menu, lets its connections close with it.
        FNetTravelCarry Carry;
        const bool bStaysServer = NewMode == ENetMode::ListenServer || NewMode == ENetMode::DedicatedServer;
        if (IsServerWorld(OldWorld) && bStaysServer)
        {
            const FWorldContext* Context = Global::GWorldManager->FindContext(OldWorld);
            Carry.bServer = true;
            Carry.Port    = Context != nullptr ? Context->NetPort : 0;
            for (const auto& [Connection, View] : State->ClientViews)
            {
                Carry.Clients.Add(Connection);
            }
        }
        else if (OldWorld->GetNetMode() == ENetMode::Client && NewMode == ENetMode::Client && State->bClientConnected)
        {
            Carry.ServerConnection  = State->ServerConnection;
            Carry.LocalPeerId       = State->LocalPeerId;
            State->bClientConnected = false;
        }
        else
        {
            return;
        }
        Carry.Transport         = Move(State->Transport);
        Carry.CountingTransport = State->CountingTransport;
        TravelCarries.Add(NewWorld, Move(Carry));
    }

    bool FLuminaNetworkRuntime::TakeTravelCarry(const CWorld* World, FNetTravelCarry& OutCarry)
    {
        return TravelCarries.RemoveAndCopyValue(World, OutCarry);
    }

    bool FLuminaNetworkRuntime::IsJoined(const CWorld* World) const
    {
        const FNetWorldState* State = StateOf(World);
        return State != nullptr && !IsServerWorld(World) && State->bJoinDispatched && State->bClientConnected;
    }

    ECS::FEntity FLuminaNetworkRuntime::FindOwnedPawn(const CWorld* World, uint32 ConnectionId) const
    {
        if (World == nullptr || StateOf(World) == nullptr)
        {
            return ECS::NullEntity;
        }
        ECS::FRegistry& Registry = RegistryOf(World);
        ECS::FEntity Fallback = ECS::NullEntity;
        for (ECS::FEntity Entity : Registry.View<ECS::Read<SNetworkComponent>>())
        {
            if (Registry.Get<ECS::Read<SNetworkComponent>>(Entity).OwningConnectionId != ConnectionId)
            {
                continue;
            }
            if (Registry.HasAll<SCharacterControllerComponent>(Entity))
            {
                return Entity;
            }
            if (Fallback == ECS::NullEntity)
            {
                Fallback = Entity;
            }
        }
        return Fallback;
    }

    uint32 FLuminaNetworkRuntime::PredictSpawn(CWorld* World, ECS::FEntity StandIn, bool bKeepStandIn)
    {
        FNetWorldState* State = StateOf(World);
        if (State == nullptr || IsServerWorld(World) || !RegistryOf(World).IsValid(StandIn))
        {
            return 0;
        }
        const double Expire = PlatformTime::Seconds() + GetDefault<CNetworkSettings>()->PredictedSpawnTimeout;
        return NetworkSystemInternal::BeginPredictedSpawn(*State, StandIn, bKeepStandIn, Expire);
    }

    void FLuminaNetworkRuntime::ConfirmPredictedSpawn(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId, uint32 Key)
    {
        ECS::FRegistry& Registry = RegistryOf(World);
        if (StateOf(World) == nullptr || !IsServerWorld(World) || Key == 0 || !Registry.IsValid(Entity))
        {
            return;
        }
        SNetworkComponent& Net = Registry.GetOrEmplace<SNetworkComponent>(Entity);
        Net.PredictedBy   = ConnectionId;
        Net.PredictionKey = Key;
    }

    void FLuminaNetworkRuntime::BindEntityIds(const CWorld* World, FNetArchive& Ar) const
    {
        if (FNetWorldState* State = StateOf(World))
        {
            Net::BindEntityIds(Ar, *State);
        }
    }

    uint32 FLuminaNetworkRuntime::GetLocalConnectionId(const CWorld* World) const
    {
        const FNetWorldState* State = StateOf(World);
        return (State != nullptr && !IsServerWorld(World)) ? State->LocalPeerId : 0u;
    }

    void FLuminaNetworkRuntime::GetConnectionIds(const CWorld* World, TVector<uint32>& OutIds) const
    {
        OutIds.Reset();
        if (const FNetWorldState* State = StateOf(World))
        {
            OutIds = State->ReadyClientIds;
        }
    }

    FString FLuminaNetworkRuntime::GetConnectionAddress(const CWorld* World, uint32 ConnectionId) const
    {
        const FNetWorldState* State = StateOf(World);
        if (State == nullptr || State->Transport == nullptr)
        {
            return {};
        }
        const FConnectionHandle Connection = ConnectionId == 0 && !IsServerWorld(World) ? State->ServerConnection : FConnectionHandle{ ConnectionId };
        return State->Transport->GetRemoteAddress(Connection);
    }

    uint32 FLuminaNetworkRuntime::GetConnectionPing(const CWorld* World, uint32 ConnectionId) const
    {
        const FNetWorldState* State = StateOf(World);
        if (State == nullptr || State->Transport == nullptr)
        {
            return 0;
        }
        const uint32 Wanted = ConnectionId == 0 && !IsServerWorld(World) ? State->ServerConnection.Value : ConnectionId;
        State->Transport->GetConnectionStats(StatsScratch);
        for (const FConnectionStats& Stats : StatsScratch)
        {
            if (Stats.ConnectionId == Wanted)
            {
                return Stats.RoundTripTimeMs;
            }
        }
        return 0;
    }

    FString FLuminaNetworkRuntime::GetConnectionOption(const CWorld* World, uint32 ConnectionId, FStringView Key) const
    {
        const FNetWorldState* State = StateOf(World);
        const FString* Options = State != nullptr ? State->ClientOptions.Find(ConnectionId) : nullptr;
        // The password a client joined with is the host's to check and nobody's to read back.
        return Options != nullptr && Key != FStringView("password") ? FURL::FindOption(*Options, Key) : FString();
    }

    bool FLuminaNetworkRuntime::KickConnection(CWorld* World, uint32 ConnectionId, bool bBan)
    {
        FNetWorldState* State = StateOf(World);
        if (State == nullptr || !IsServerWorld(World) || State->Transport == nullptr || !State->ClientViews.Contains(ConnectionId))
        {
            return false;
        }
        if (bBan)
        {
            const FString Host = FURL::Parse(State->Transport->GetRemoteAddress(FConnectionHandle{ ConnectionId })).Host;
            if (!Host.IsEmpty() && !IsBanned(Host))
            {
                BannedHosts.Add(Host);
            }
        }
        LOG_DISPLAY("[Net][Server] {} client {}", bBan ? "Banning" : "Kicking", ConnectionId);
        NetworkSystemInternal::RefuseClient(*State, ConnectionId, bBan ? ENetLeaveReason::Banned : ENetLeaveReason::Kicked);
        return true;
    }

    bool FLuminaNetworkRuntime::IsBanned(FStringView Host) const
    {
        for (const FString& Banned : BannedHosts)
        {
            if (FStringView(*Banned, Banned.Len()) == Host)
            {
                return true;
            }
        }
        return false;
    }

    bool FLuminaNetworkRuntime::IsEntityNetworked(const CWorld* World, ECS::FEntity Entity) const
    {
        const SNetworkComponent* Net = World != nullptr ? NetOf(World, Entity) : nullptr;
        // Not keyed on the id, since a freshly spawned entity runs its scripts before the host assigns one.
        return Net != nullptr && Net->bReplicates && Net->bNetLoadOnClient;
    }

    uint32 FLuminaNetworkRuntime::GetEntityOwner(const CWorld* World, ECS::FEntity Entity) const
    {
        const SNetworkComponent* Net = World != nullptr ? NetOf(World, Entity) : nullptr;
        return Net != nullptr ? Net->OwningConnectionId : 0u;
    }

    bool FLuminaNetworkRuntime::SetEntityOwner(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId)
    {
        FNetWorldState* State = StateOf(World);
        if (State == nullptr || !IsServerWorld(World))
        {
            return false;
        }
        ECS::FRegistry& Registry = RegistryOf(World);
        if (!Registry.IsValid(Entity))
        {
            return false;
        }
        SNetworkComponent& Net = Registry.GetOrEmplace<SNetworkComponent>(Entity);
        if (Net.OwningConnectionId != ConnectionId)
        {
            SNetOwnershipChangedEvent Changed;
            Changed.Entity             = Entity;
            Changed.PreviousOwner      = Net.OwningConnectionId;
            Changed.OwningConnectionId = ConnectionId;

            Net.OwningConnectionId = ConnectionId;
            Net.RemoteRole = ConnectionId != 0 ? ENetRole::AutonomousProxy : ENetRole::SimulatedProxy;
            State->OwnershipChanged.Add(Entity);
            ECS::SendEventIfRead(State->Events, Changed);
        }

        // Children that inherited their networking follow the owner of the entity they inherited it from.
        Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
        {
            const SNetworkComponent* ChildNet = Registry.TryGet<ECS::Read<SNetworkComponent>>(Child);
            if (ChildNet != nullptr && ChildNet->bInherited)
            {
                SetEntityOwner(World, Child, ConnectionId);
            }
        });
        return true;
    }

    bool FLuminaNetworkRuntime::StartSimulationSession(CWorld* World, const CStruct* InputStruct, uint64 Seed)
    {
        FNetWorldState* State = StateOf(World);
        return State != nullptr && IsServerWorld(World) && NetSimulation::StartSession(World, *State, InputStruct, Seed);
    }

    bool FLuminaNetworkRuntime::SendNetMessage(CWorld* World, ENetMessageTarget Target, uint32 Connection, ECS::FComponentTypeID TypeID, const void* Message)
    {
        FNetWorldState* State = StateOf(World);
        const bool bHost = State == nullptr || IsServerWorld(World);
        const bool bHere = bHost && (Target == ENetMessageTarget::Host || Target == ENetMessageTarget::Everyone
                                     || (Target == ENetMessageTarget::Client && Connection == 0));
        if (bHere)
        {
            NetMessages::Deliver(World->GetEventQueues(), ScriptNetMessages, TypeID, Message, 0);
        }
        if (State == nullptr || State->Transport == nullptr || (bHost && Target == ENetMessageTarget::Host))
        {
            return bHere;
        }
        if (!bHost && Target != ENetMessageTarget::Host)
        {
            LOG_WARN_ONCE("[Net] A client sends net messages only to the host, which can pass them on to other clients.");
            return false;
        }

        TVector<uint8> Msg;
        if (!NetMessages::Write(*State, ScriptNetMessages, TypeID, Message, Msg))
        {
            LOG_WARN_ONCE("[Net] {} cannot be sent, since it neither derives from SNetMessage nor is a C# INetMessage, or it is too large.",
                          *ECS::FComponentTypeRegistry::Get().GetInfo(TypeID).Name.ToString());
            return false;
        }

        TScopeLock Scope(State->MessageLock);
        auto Queue = [&](uint32 To)
        {
            Net::AppendFramedMessage(State->PendingMessages[To], Msg.GetData(), static_cast<SIZE_T>(Msg.Num()));
        };
        if (!bHost)
        {
            if (!State->bClientConnected)
            {
                return false;
            }
            Queue(State->ServerConnection.Value);
            return true;
        }
        if (Target == ENetMessageTarget::Client)
        {
            if (Connection == 0)
            {
                return true;
            }
            if (!State->ReadyClientIds.Contains(Connection))
            {
                return false;
            }
            Queue(Connection);
            return true;
        }
        for (uint32 Client : State->ReadyClientIds)
        {
            Queue(Client);
        }
        return true;
    }

    void FLuminaNetworkRuntime::RegisterScriptNetMessage(ECS::FComponentTypeID TypeID, uint32 SenderOffset, TSpan<const uint32> EntityOffsets)
    {
        ScriptNetMessages.Register(TypeID, SenderOffset, EntityOffsets);
    }

    void FLuminaNetworkRuntime::TearOff(CWorld* World, ECS::FEntity Entity)
    {
        if (World == nullptr || !IsServerWorld(World))
        {
            return;
        }
        FNetWorldState* State = StateOf(World);
        ECS::FRegistry& Registry = RegistryOf(World);
        if (State != nullptr && Registry.IsValid(Entity) && Registry.HasAll<SNetworkComponent>(Entity))
        {
            State->PendingTearOffs.Add(Entity);
        }
    }

    void FLuminaNetworkRuntime::MarkEntityDirty(CWorld* World, ECS::FEntity Entity)
    {
        if (World == nullptr || !IsServerWorld(World))
        {
            return;
        }
        ECS::FRegistry& Registry = RegistryOf(World);
        if (Registry.IsValid(Entity) && Registry.HasAll<SNetworkComponent>(Entity) && !Registry.HasAll<FNetDirty>(Entity))
        {
            Registry.Emplace<FNetDirty>(Entity);
        }
    }

    uint32 FLuminaNetworkRuntime::EntityToNetId(const CWorld* World, ECS::FEntity Entity) const
    {
        const SNetworkComponent* Net = World != nullptr ? NetOf(World, Entity) : nullptr;
        return Net != nullptr ? Net->NetGUID.Value : 0u;
    }

    ECS::FEntity FLuminaNetworkRuntime::NetIdToEntity(const CWorld* World, uint32 NetId) const
    {
        const FNetWorldState* State = StateOf(World);
        return (State != nullptr && NetId != 0) ? State->GuidTable.Find(SNetGUID{ NetId }) : ECS::NullEntity;
    }

    bool FLuminaNetworkRuntime::SendScriptRpc(CEntityScript* Script, uint32 RpcId, ERpcTarget Target, uint8 Flags,
        const uint8* Payload, uint32 PayloadSize)
    {
        CWorld* World = Script->GetWorld();
        FNetWorldState* State = StateOf(World);
        if (State == nullptr || State->Transport == nullptr || !FEntityScriptAccess::IsAttached(*Script) || PayloadSize > Net::MaxFramedMessageSize / 2)
        {
            return false;
        }

        ECS::FRegistry& Registry = RegistryOf(World);
        const ECS::FEntity Entity = Script->GetOwningEntity();
        const SNetworkComponent* Net = NetOf(World, Entity);
        const int32 ScriptIndex = Net::FindScriptIndex(Registry, Entity, Script);
        if (Net == nullptr || Net->NetGUID.Value == 0 || ScriptIndex == Constants::kIndexNone)
        {
            return false;
        }

        const bool bReliable = (Flags & static_cast<uint8>(ENetFlags::Unreliable)) == 0;
        auto Queue = [&](uint32 Connection)
        {
            TVector<uint8>& Batch = bReliable ? State->PendingRpcReliable[Connection] : State->PendingRpcUnreliable[Connection];
            Net::AppendScriptRpc(Batch, Net->NetGUID.Value, (uint32)ScriptIndex, RpcId, Target, Flags, State->LocalPeerId, Payload, PayloadSize);
        };

        if (!IsServerWorld(World))
        {
            if (!State->bClientConnected)
            {
                return false;
            }
            Queue(State->ServerConnection.Value);
            return true;
        }

        switch (Target)
        {
        case ERpcTarget::Broadcast:
            for (uint32 Connection : State->ReadyClientIds)
            {
                if (State->HoldsEntity(Connection, Net->NetGUID.Value))
                {
                    Queue(Connection);
                }
            }
            return true;
        case ERpcTarget::Owner:
            if (Net->OwningConnectionId == 0)
            {
                return false;
            }
            Queue(Net->OwningConnectionId);
            return true;
        case ERpcTarget::Host:
            return false;
        }
        return false;
    }
}
