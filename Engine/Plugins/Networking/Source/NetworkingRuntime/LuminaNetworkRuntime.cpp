#include "LuminaNetworkRuntime.h"
#include "Core/Engine/EngineURL.h"
#include "Net/NetMultiTransport.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/NetworkSystemInternal.h"
#include "Net/NetTransportProvider.h"
#include "Networking/NetMessages.h"
#include "Networking/NetworkEvents.h"
#include "Net/NetSimulation.h"
#include "Scripting/ScriptNet.h"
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
#include "Net/INetworkTransport.h"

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
        if (World == nullptr || !World->IsNetServer())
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
        if (OldWorld->IsNetServer() && IsServerMode(NewMode))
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
        Carry.MapSerial         = State->MapSerial;
        TravelCarries.Add(NewWorld, Move(Carry));
    }

    bool FLuminaNetworkRuntime::TakeTravelCarry(const CWorld* World, FNetTravelCarry& OutCarry)
    {
        return TravelCarries.RemoveAndCopyValue(World, OutCarry);
    }

    bool FLuminaNetworkRuntime::IsJoined(const CWorld* World) const
    {
        const FNetWorldState* State = StateOf(World);
        return State != nullptr && !World->IsNetServer() && State->bJoinDispatched && State->bClientConnected;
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
        if (State == nullptr || World->IsNetServer() || !RegistryOf(World).IsValid(StandIn))
        {
            return 0;
        }
        const double Expire = PlatformTime::Seconds() + GetDefault<CNetworkSettings>()->PredictedSpawnTimeout;
        return NetworkSystemInternal::BeginPredictedSpawn(*State, StandIn, bKeepStandIn, Expire);
    }

    void FLuminaNetworkRuntime::ConfirmPredictedSpawn(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId, uint32 Key)
    {
        ECS::FRegistry& Registry = RegistryOf(World);
        if (StateOf(World) == nullptr || !World->IsNetServer() || Key == 0 || !Registry.IsValid(Entity))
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
        return (State != nullptr && !World->IsNetServer()) ? State->LocalPeerId : 0u;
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
        const FConnectionHandle Connection = ConnectionId == 0 && !World->IsNetServer() ? State->ServerConnection : FConnectionHandle{ ConnectionId };
        return State->Transport->GetRemoteAddress(Connection);
    }

    uint32 FLuminaNetworkRuntime::GetConnectionPing(const CWorld* World, uint32 ConnectionId) const
    {
        const FNetWorldState* State = StateOf(World);
        if (State == nullptr || State->Transport == nullptr)
        {
            return 0;
        }
        const FConnectionHandle Connection = ConnectionId == 0 && !World->IsNetServer() ? State->ServerConnection : FConnectionHandle{ ConnectionId };
        FConnectionStats Stats;
        return State->Transport->GetConnectionStats(Connection, Stats) ? Stats.RoundTripTimeMs : 0;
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
        if (State == nullptr || !World->IsNetServer() || State->Transport == nullptr || !State->ClientViews.Contains(ConnectionId))
        {
            return false;
        }
        if (bBan)
        {
            const FString Host = NetworkSystemInternal::BanKey(*State->Transport, FConnectionHandle{ ConnectionId });
            if (!Host.IsEmpty() && !IsBanned(Host))
            {
                BannedHosts.Add(Host);
            }
        }
        LOG_DISPLAY("[Net][Server] {} client {}", bBan ? "Banning" : "Kicking", ConnectionId);
        NetworkSystemInternal::RefuseClient(*State, ConnectionId, bBan ? ENetLeaveReason::Banned : ENetLeaveReason::Kicked);
        return true;
    }

    bool FLuminaNetworkRuntime::TransferConnection(CWorld* World, uint32 ConnectionId, FStringView Address)
    {
        FNetWorldState* State = StateOf(World);
        if (State == nullptr || State->Transport == nullptr || !World->IsNetServer() || !State->ReadyClientIds.Contains(ConnectionId))
        {
            return false;
        }
        LOG_DISPLAY("[Net][Server] Sending client {} on to another host", ConnectionId);
        NetworkSystemInternal::SendTransfer(*State, ConnectionId, Address);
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
        const SNetworkComponent* Net = World != nullptr && World->GetNetMode() != ENetMode::Standalone ? NetOf(World, Entity) : nullptr;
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
        if (State == nullptr || !World->IsNetServer())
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
        return State != nullptr && World->IsNetServer() && NetSimulation::StartSession(World, *State, InputStruct, Seed);
    }

    bool FLuminaNetworkRuntime::SendNetMessage(CWorld* World, ENetMessageTarget Target, uint32 Connection, ECS::FComponentTypeID TypeID, const void* Message)
    {
        FNetWorldState* State = StateOf(World);
        const bool bHost = State == nullptr || World->IsNetServer();
        const bool bHere = bHost && NetMessages::IsForHost(Target, Connection);
        if (bHere)
        {
            NetMessages::Deliver(World->GetEventQueues(), TypeID, Message, 0);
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
        FNetArchive Writer(Msg);
        Net::BindEntityIds(Writer, *State);
        uint8 Type = static_cast<uint8>(ENetMessage::EventMessage);
        Writer << Type;
        if (!NetMessages::Write(Writer, TypeID, Message))
        {
            return false;
        }
        if (static_cast<SIZE_T>(Msg.Num()) > Net::MaxFramedMessageSize)
        {
            LOG_WARN("[Net] {} takes {} bytes and a net message holds {}, so it was not sent.",
                *ECS::FComponentTypeRegistry::Get().GetInfo(TypeID).Name.ToString(), Msg.Num(), Net::MaxFramedMessageSize);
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

    void FLuminaNetworkRuntime::TearOff(CWorld* World, ECS::FEntity Entity)
    {
        if (World == nullptr || !World->IsNetServer())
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
        if (World == nullptr || !World->IsNetServer())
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

    bool FLuminaNetworkRuntime::SendScriptRpc(CWorld* World, ECS::FEntity Entity, FScriptRpcCall& Call)
    {
        FNetWorldState* State = StateOf(World);
        const SNetworkComponent* Net = NetOf(World, Entity);
        if (State == nullptr || State->Transport == nullptr || !IsEntityNetworked(World, Entity)
            || static_cast<SIZE_T>(Call.Payload.Num()) > Net::MaxFramedMessageSize / 2)
        {
            return false;
        }

        const uint32 Guid = Net->NetGUID.Value;
        Call.Caller = State->LocalPeerId;
        if (!World->IsNetServer())
        {
            if (!State->bClientConnected || Guid == 0)
            {
                return false;
            }
            TScopeLock Scope(State->MessageLock);
            Net::AppendScriptRpc((Call.IsReliable() ? State->PendingMessages : State->PendingUnreliable)[State->ServerConnection.Value], Guid, Call);
            return true;
        }

        const uint32 Owner = Net->OwningConnectionId;
        if (Call.Target == ERpcTarget::Host || (Call.Target == ERpcTarget::Owner && Owner == 0))
        {
            return false;
        }
        if (Guid != 0)
        {
            NetworkSystemInternal::SendToClients(*State, Guid, Owner, Call);
        }
        else if (!State->ReadyClientIds.IsEmpty())
        {
            State->EarlyCalls.Add(FNetEarlyCall{ Entity, Call });
        }
        return true;
    }
}
