#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Config/NetworkSettings.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Core/Engine/EngineURL.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/NetArchive.h"
#include "Log/Log.h"
#include "LuminaNetworkRuntime.h"
#include "Net/NetCountingTransport.h"
#include "Net/NetReplication.h"
#include "Net/NetSimulation.h"
#include "Net/ScriptRepState.h"
#include "Networking/INetworkRuntime.h"
#include "Platform/Time/PlatformTime.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/WorldManager.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        constexpr uint16 NetDefaultPort = 7777;

        // Spare transport slots, so a player past the limit is told the server is full instead of timing out.
        constexpr uint32 RefusalSlots = 4;

        constexpr uint16 MaxJoinOptionsBytes = 1024;
        constexpr uint16 MaxMapPathBytes     = 4096;

        FWorldContext* ContextOf(CWorld* World)
        {
            return Global::GWorldManager != nullptr ? Global::GWorldManager->FindContext(World) : nullptr;
        }

        // A map is named with or without its file extension, and both mean the same world.
        FStringView MapKey(const FString& Path)
        {
            constexpr FStringView Extension = ".lasset";
            const FStringView View(*Path, Path.Len());
            return View.EndsWith(Extension) ? View.LeftChop(Extension.Len()) : View;
        }

        ENetLeaveReason LeaveReasonFromWire(uint32 Code)
        {
            const bool bKnown = Code > static_cast<uint32>(ENetLeaveReason::None) && Code <= static_cast<uint32>(ENetLeaveReason::HostTraveling);
            return bKnown ? static_cast<ENetLeaveReason>(Code) : ENetLeaveReason::None;
        }

        FString BanKey(const INetworkTransport& Transport, FConnectionHandle Connection)
        {
            return FURL::Parse(Transport.GetRemoteAddress(Connection)).Host;
        }

        void SendSessionEvent(CWorld* World, ENetSessionEventKind Kind, uint32 ConnectionId, ENetLeaveReason Reason)
        {
            SNetSessionEvent Event;
            Event.Kind         = Kind;
            Event.ConnectionId = ConnectionId;
            Event.Reason       = Reason;
            ECS::SendEvent(World->GetEvents(), Event);
        }

        bool HasJoined(const FNetWorldState& State, uint32 Connection)
        {
            const FNetClientView* View = State.ClientViews.Find(Connection);
            return View != nullptr && View->bJoined;
        }

        void RefuseClient(FNetWorldState& State, uint32 Connection, ENetLeaveReason Reason)
        {
            if (FNetClientView* View = State.ClientViews.Find(Connection))
            {
                View->bJoined = false;
            }
            State.PendingJoins.Remove(Connection);

            // What the client was already owed goes first, such as a message about why.
            FlushMessages(State, Connection);
            State.Transport->Disconnect(FConnectionHandle{ Connection }, static_cast<uint32>(Reason), false);
        }

        // Runs the tick after the leave event, so its readers and the scripts it fans out to still see what the player held.
        void ReleaseDepartedConnections(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State)
        {
            for (const uint32 Connection : State.DepartedConnections)
            {
                // A player's own entities leave with them instead of lingering as host-owned leftovers.
                TVector<ECS::FEntity> Leaving;
                Registry.View<ECS::Read<SNetworkComponent>>().ForEach([&](ECS::FEntity Entity, const SNetworkComponent& Net)
                {
                    if (Net.OwningConnectionId == Connection && Net.bDestroyWithOwner)
                    {
                        Leaving.Add(Entity);
                    }
                });
                for (ECS::FEntity Entity : Leaving)
                {
                    if (Registry.IsValid(Entity))
                    {
                        World->DestroyEntity(Entity);
                    }
                }

                // Release anything this connection owned so it doesn't stay stuck as an orphan proxy.
                Registry.View<ECS::Write<SNetworkComponent>>().ForEach([&](ECS::FEntity Entity, ECS::TMut<SNetworkComponent> NetMut)
                {
                    if (NetMut.Get().OwningConnectionId == Connection)
                    {
                        NetMut->OwningConnectionId = 0;
                        State.OwnershipChanged.Add(Entity);

                        SNetOwnershipChangedEvent Changed;
                        Changed.Entity        = Entity;
                        Changed.PreviousOwner = Connection;
                        ECS::SendEventIfRead(State.Events, Changed);
                    }
                });
            }
            State.DepartedConnections.Reset();
        }

        void LeaveHost(CWorld* World, FNetWorldState& State, ENetLeaveReason Reason)
        {
            if (State.bLeaveDispatched)
            {
                return;
            }
            State.bLeaveDispatched = true;
            LOG_DISPLAY("[Net][Client] Left the host ({})", static_cast<uint32>(Reason));
            SendSessionEvent(World, ENetSessionEventKind::LeftHost, 0, Reason);

            // A load-test bot shares the process with nothing a player joined.
            if (const FWorldContext* Context = ContextOf(World); Context == nullptr || !Context->bBot)
            {
                FLuminaNetworkRuntime::Get().OnLeftHost();
            }
        }

        // Tells a connection its peer id and which map to load, with the build both ends must share. bReload makes it load a map it is already on.
        void SendWelcome(CWorld* World, FNetWorldState& State, FConnectionHandle Connection, bool bReload)
        {
            TVector<uint8> Buffer;
            FNetArchive Writer(Buffer);
            uint8  Type   = static_cast<uint8>(ENetMessage::AssignPeerId);
            uint32 PeerId = Connection.Value;
            Writer << Type;
            Writer << PeerId;
            Net::SendFramed(*State.Transport, Connection, Buffer.GetData(), static_cast<SIZE_T>(Buffer.Num()), 0, ESendMode::Reliable);

            // A host with no map of its own still welcomes, and the client stays on the map it has.
            const FWorldContext* Context = ContextOf(World);
            const FString MapPath = Context != nullptr ? Context->MapPath : FString();
            Buffer.Reset();
            FNetArchive Welcome(Buffer);
            Type = static_cast<uint8>(ENetMessage::Welcome);
            uint8  Reload   = bReload ? 1 : 0;
            uint16 Length   = static_cast<uint16>(Math::Min<int32>(MapPath.Len(), MaxMapPathBytes - 1));
            Welcome << Type;
            State.Schema.Serialize(Welcome);
            Welcome << Reload;
            Welcome << State.MapSerial;
            Welcome << Length;
            if (Length > 0)
            {
                Welcome.Serialize(const_cast<char*>(MapPath.GetData()), Length);
            }
            Net::SendFramed(*State.Transport, Connection, Buffer.GetData(), static_cast<SIZE_T>(Buffer.Num()), 0, ESendMode::Reliable);
        }

        void StartHost(CWorld* World, FNetWorldState& State, const FWorldContext* Context)
        {
            const uint16 Port = Context != nullptr ? Context->NetPort : NetDefaultPort;

            // A host that changed map keeps listening on the transport it had, with every client still connected.
            FNetTravelCarry Carry;
            const bool bCarried = FLuminaNetworkRuntime::Get().TakeTravelCarry(World, Carry) && Carry.bServer && Carry.Port == Port;
            if (bCarried)
            {
                State.Transport         = Move(Carry.Transport);
                State.CountingTransport = Carry.CountingTransport;
                State.MapSerial         = Carry.MapSerial + 1;
            }
            else
            {
                State.Transport = FLuminaNetworkRuntime::Get().CreateServerTransport(Context);
                if (Global::GCommandLine->GetInt("netstats").Get(0) > 0)
                {
                    TUniquePtr<FNetCountingTransport> Counting = MakeUnique<FNetCountingTransport>(Move(State.Transport));
                    State.CountingTransport = Counting.get();
                    State.Transport = Move(Counting);
                }
            }

            // The command line outranks the host's URL, which outranks the project setting.
            int32 MaxClients = GetDefault<CNetworkSettings>()->MaxClients;
            if (Context != nullptr)
            {
                State.SessionPassword = FURL::FindOption(Context->NetOptions, "password");
                const FString Limit = FURL::FindOption(Context->NetOptions, "maxclients");
                MaxClients = Limit.IsEmpty() ? MaxClients : atoi(*Limit);
            }
            MaxClients = Global::GCommandLine->GetInt("maxclients").Get(MaxClients);
            State.MaxClients = static_cast<uint32>(Math::Clamp(MaxClients, 1, 4091));

            if (bCarried)
            {
                // Each client is told to load the new map and joins again from there, as a fresh connection would.
                for (const uint32 Connection : Carry.Clients)
                {
                    ++State.ConnectedClients;
                    State.ClientViews[Connection] = FNetClientView{};
                    State.PendingJoins.Add(Connection, PlatformTime::Seconds());
                    SendWelcome(World, State, FConnectionHandle{ Connection }, true);
                }
                LOG_DISPLAY("[Net] Hosting carried over from the last map on port {} with {} clients following", Port, Carry.Clients.Num());
                return;
            }

            FListenParams Params;
            Params.Port           = Port;
            Params.MaxConnections = State.MaxClients + RefusalSlots;
            Params.ChannelCount   = NetChannelCount;
            Params.MaxPerAddress  = static_cast<uint32>(Math::Max(Global::GCommandLine->GetInt("maxperaddress").Get(GetDefault<CNetworkSettings>()->MaxClientsPerAddress), 0));
            if (State.Transport->StartServer(Params))
            {
                LOG_DISPLAY("[Net] Hosting on port {} for up to {} clients", Port, State.MaxClients);
            }
            else
            {
                LOG_ERROR("[Net] Could not host on port {}", Port);
            }
        }

        void StartClient(CWorld* World, FNetWorldState& State, const FWorldContext* Context)
        {
            // A map change the host asked for hands over the transport the previous world was already connected with.
            FNetTravelCarry Carry;
            if (FLuminaNetworkRuntime::Get().TakeTravelCarry(World, Carry) && !Carry.bServer)
            {
                State.Transport         = Move(Carry.Transport);
                State.CountingTransport = Carry.CountingTransport;
                State.ServerConnection  = Carry.ServerConnection;
                State.LocalPeerId       = Carry.LocalPeerId;
                State.MapSerial         = Carry.MapSerial;
                State.bClientConnected  = true;
                State.bWelcomed         = true;
                LOG_DISPLAY("[Net] Client kept its connection across the map change (peer id {})", State.LocalPeerId);
                return;
            }

            FConnectParams Params;
            Params.Address.Host = Context != nullptr ? Context->NetHost : FString("127.0.0.1");
            Params.Address.Port = Context != nullptr ? Context->NetPort : NetDefaultPort;
            Params.ChannelCount = NetChannelCount;

            State.Transport        = FLuminaNetworkRuntime::Get().CreateClientTransport(Params.Address.Host);
            State.ServerConnection = State.Transport != nullptr ? State.Transport->ConnectToServer(Params) : FConnectionHandle::Invalid();
            State.ConnectStartTime = PlatformTime::Seconds();
            LOG_DISPLAY("[Net] Client connecting to {}:{}...", *Params.Address.Host, Params.Address.Port);
            if (State.ServerConnection == FConnectionHandle::Invalid())
            {
                LeaveHost(World, State, ENetLeaveReason::ConnectFailed);
            }
        }

        void StartSession(CWorld* World, FNetWorldState& State, bool bServer)
        {
            const FWorldContext* Context = ContextOf(World);
            State.Schema = FNetSchema::Build(Net::WireFormat);
            if (bServer)
            {
                StartHost(World, State, Context);
            }
            else
            {
                StartClient(World, State, Context);
            }
        }

        void OnClientConnected(CWorld* World, FNetWorldState& State, FConnectionHandle Connection)
        {
            ++State.ConnectedClients;
            State.ClientViews[Connection.Value] = FNetClientView{};
            State.PendingJoins.Add(Connection.Value, PlatformTime::Seconds());

            if (FLuminaNetworkRuntime::Get().IsBanned(BanKey(*State.Transport, Connection)))
            {
                LOG_DISPLAY("[Net][Server] Refusing client {}, who is banned", Connection.Value);
                RefuseClient(State, Connection.Value, ENetLeaveReason::Banned);
                return;
            }
            if (static_cast<uint32>(State.ConnectedClients) > State.MaxClients)
            {
                LOG_DISPLAY("[Net][Server] Refusing client {}, every one of the {} slots is taken", Connection.Value, State.MaxClients);
                RefuseClient(State, Connection.Value, ENetLeaveReason::ServerFull);
                return;
            }

            SendWelcome(World, State, Connection, false);
            LOG_DISPLAY("[Net][Server] Client {} connected ({} total)", Connection.Value, State.ConnectedClients);
        }

        void OnClientDisconnected(CWorld* World, FNetWorldState& State, FConnectionHandle Connection)
        {
            const uint32 Id = Connection.Value;
            State.ConnectedClients = Math::Max(State.ConnectedClients - 1, 0);
            State.OwnershipJoiners.Remove(Id);
            State.PendingUnreliable.Remove(Id);
            {
                TScopeLock Scope(State.MessageLock);
                State.PendingMessages.Remove(Id);
            }
            State.PendingJoins.Remove(Id);

            // Only a client that finished joining was ever told to gameplay, so only that one is told leaving.
            if (State.ReadyClientIds.Contains(Id))
            {
                State.ReadyClientIds.Remove(Id);
                SendSessionEvent(World, ENetSessionEventKind::ClientLeft, Id, ENetLeaveReason::None);
            }
            State.ClientViews.Remove(Id);
            State.ClientOptions.Remove(Id);
            ForgetSubLevelClient(State, Id);
            NetSimulation::OnConnectionLeft(State, Id);
            State.DepartedConnections.Add(Id);
            LOG_DISPLAY("[Net][Server] Client {} disconnected ({} total)", Id, State.ConnectedClients);
        }

        void OnHostDisconnected(CWorld* World, FNetWorldState& State, uint32 Code)
        {
            const bool bWasConnected = State.bClientConnected;
            State.bClientConnected = false;
            LOG_DISPLAY("[Net][Client] Disconnected from server");

            ENetLeaveReason Reason = State.PendingLeaveReason;
            if (Reason == ENetLeaveReason::None)
            {
                Reason = LeaveReasonFromWire(Code);
            }
            if (Reason == ENetLeaveReason::None)
            {
                Reason = bWasConnected ? ENetLeaveReason::HostClosed : ENetLeaveReason::ConnectFailed;
            }
            LeaveHost(World, State, Reason);
        }

        void HandleConnected(CWorld* World, FNetWorldState& State, bool bServer, FConnectionHandle Connection)
        {
            if (bServer)
            {
                OnClientConnected(World, State, Connection);
            }
            else
            {
                State.bClientConnected = true;
                LOG_DISPLAY("[Net][Client] Connected to server (handle {})", Connection.Value);
            }
        }

        void HandleDisconnected(CWorld* World, FNetWorldState& State, bool bServer, FConnectionHandle Connection, uint32 Code)
        {
            if (bServer)
            {
                OnClientDisconnected(World, State, Connection);
            }
            else
            {
                OnHostDisconnected(World, State, Code);
            }
        }

        void ApplyAssignPeerId(FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8  Type   = 0;
            uint32 PeerId = 0;
            Reader << Type;
            Reader << PeerId;
            if (!Reader.HasError())
            {
                State.LocalPeerId  = PeerId;
                State.PropertyAcks = FNetPropertyAcks{};
                LOG_DISPLAY("[Net][Client] Assigned Peer ID: {}", PeerId);
            }
        }

        void ApplyWelcome(CWorld* World, FNetWorldState& State, FConnectionHandle Connection, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8      Type   = 0;
            uint16     Length = 0;
            FNetSchema Host;
            Reader << Type;
            Host.Serialize(Reader);

            // The type table, RPC ids and field order all assume both peers run the same build.
            if (Reader.HasError() || Host != State.Schema)
            {
                LOG_ERROR("[Net][Client] The host runs a different build, whose {} differ, so the session is refused.", *State.Schema.Difference(Host));
                State.PendingLeaveReason = ENetLeaveReason::ProtocolMismatch;
                State.Transport->Disconnect(Connection, static_cast<uint32>(ENetLeaveReason::ProtocolMismatch), false);
                return;
            }

            uint8 Reload = 0;
            Reader << Reload;
            Reader << State.MapSerial;
            Reader << Length;
            FString MapPath;
            if (!Reader.HasError() && Length > 0 && Length < MaxMapPathBytes)
            {
                MapPath.SetLen(Length);
                Reader.Serialize(MapPath.GetData(), Length);
            }

            // A client already on the host's map has nowhere to go, unless the host restarted that map under it.
            const FWorldContext* Context = ContextOf(World);
            const bool bSameMap = Context != nullptr && MapKey(Context->MapPath) == MapKey(MapPath);
            if (MapPath.IsEmpty() || (bSameMap && Reload == 0) || Global::GEngine == nullptr)
            {
                State.bWelcomed = true;
                return;
            }
            // Not ready until the world that replaces this one says so, even if this one was about to.
            State.bWelcomed = false;
            LOG_DISPLAY("[Net][Client] Loading the host's map '{}'", *MapPath);
            Global::GEngine->Travel(FStringView(*MapPath, MapPath.Len()), World);
        }

        void SendClientReady(CWorld* World, FNetWorldState& State)
        {
            const FWorldContext* Context = ContextOf(World);
            const FString Options = Context != nullptr ? Context->NetOptions : FString();

            TVector<uint8> Buffer;
            FNetArchive Writer(Buffer);
            uint8  Type   = static_cast<uint8>(ENetMessage::ClientReady);
            uint16 Length = static_cast<uint16>(Math::Min<int32>(Options.Len(), MaxJoinOptionsBytes));
            Writer << Type;
            State.Schema.Serialize(Writer);
            Writer << State.MapSerial;
            Writer << Length;
            if (Length > 0)
            {
                Writer.Serialize(const_cast<char*>(Options.GetData()), Length);
            }
            Net::SendFramed(*State.Transport, State.ServerConnection, Buffer.GetData(), static_cast<SIZE_T>(Buffer.Num()), 0, ESendMode::Reliable);
        }

        // Everything a joiner needs that relevancy will not bring it, sent reliably and in the order it must apply.
        void SendJoinBaseline(ECS::FRegistry& Registry, FNetWorldState& State, FConnectionHandle Connection)
        {
            // Every changed map entity's state, built before the index tables so any reference it mints goes out with them.
            TVector<uint8> StableBaselines;
            TVector<uint8> Message;
            for (ECS::FEntity Entity : Registry.View<ECS::Read<SNetworkComponent>, ECS::Read<FComponentRepState>>())
            {
                const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
                // A streamed level's entities catch up once the joiner reports that level loaded.
                if (!Net.bReplicates || Net.NetGUID.Value == 0 || Net.NetGUID.Value >= State.SubLevelStart)
                {
                    continue;
                }
                Message.Reset();
                CollectBaseline(Registry, State, Entity, Net.NetGUID.Value, nullptr, &Message);
                Net::AppendFramedMessage(StableBaselines, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
            }

            auto AllIndices = [](const auto& Table)
            {
                TVector<uint32> Indices;
                Indices.Reserve(Table.Num());
                for (const auto& [Index, Value] : Table)
                {
                    Indices.Add(Index);
                }
                return Indices;
            };
            TVector<uint8> Exports;
            Net::BuildObjectExport(State.OutObjects, AllIndices(State.OutObjects.IndexToGuid), Exports);
            Net::BuildAssetExport(State.OutAssets, AllIndices(State.OutAssets.IndexToRef), Exports);
            Net::BuildNameExport(State.OutNames, AllIndices(State.OutNames.IndexToName), Exports);
            if (!Exports.IsEmpty())
            {
                State.Transport->Send(Connection, Exports.GetData(), static_cast<SIZE_T>(Exports.Num()), 0, ESendMode::Reliable);
            }

            // The joiner loaded the map fresh, so it still has the map entities this host destroyed or tore off since.
            if (!State.MapRemovals.IsEmpty())
            {
                State.Transport->Send(Connection, State.MapRemovals.GetData(), static_cast<SIZE_T>(State.MapRemovals.Num()), 0, ESendMode::Reliable);
            }

            // A joiner far from a map entity would otherwise only catch up once it comes into view.
            if (!StableBaselines.IsEmpty())
            {
                State.Transport->Send(Connection, StableBaselines.GetData(), static_cast<SIZE_T>(StableBaselines.Num()), 0, ESendMode::Reliable);
            }
            SendSubLevelsToJoiner(State, Connection);
        }

        void ApplyClientReady(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, FConnectionHandle Connection, const uint8* Data, SIZE_T Size)
        {
            FNetClientView* View = State.ClientViews.Find(Connection.Value);
            if (View == nullptr || View->bJoined || !State.PendingJoins.Contains(Connection.Value))
            {
                return;
            }

            FNetArchive Reader(Data, Size);
            uint8      Type = 0;
            FNetSchema Client;
            Reader << Type;
            Client.Serialize(Reader);

            // A mismatched client would corrupt the host's view of the world, so it goes before anything of its is accepted.
            if (Reader.HasError() || Client != State.Schema)
            {
                LOG_WARN("[Net][Server] Refusing client {}, which runs a different build, whose {} differ", Connection.Value, *State.Schema.Difference(Client));
                RefuseClient(State, Connection.Value, ENetLeaveReason::ProtocolMismatch);
                return;
            }

            // Ready for a map this host has left since, so it is on its way here and will say so again.
            uint32 Serial = 0;
            Reader << Serial;
            if (Serial != State.MapSerial)
            {
                return;
            }

            uint16 Length = 0;
            Reader << Length;
            FString Options;
            if (!Reader.HasError() && Length > 0 && Length <= MaxJoinOptionsBytes)
            {
                Options.SetLen(Length);
                Reader.Serialize(Options.GetData(), Length);
            }
            if (!State.SessionPassword.IsEmpty() && FURL::FindOption(Options, "password") != State.SessionPassword)
            {
                LOG_DISPLAY("[Net][Server] Refusing client {}, wrong password", Connection.Value);
                RefuseClient(State, Connection.Value, ENetLeaveReason::WrongPassword);
                return;
            }

            // Replication starts from nothing here, since whatever reached this client earlier went to a world it has since left.
            State.PendingJoins.Remove(Connection.Value);
            State.ClientOptions.Add(Connection.Value, Move(Options));
            *View = FNetClientView{};
            View->bJoined = true;
            State.OwnershipJoiners.Add(Connection.Value);
            SendJoinBaseline(Registry, State, Connection);

            LOG_DISPLAY("[Net][Server] Client {} joined", Connection.Value);
            State.ReadyClientIds.Add(Connection.Value);
            SendSessionEvent(World, ENetSessionEventKind::ClientJoined, Connection.Value, ENetLeaveReason::None);
        }

        void SendTransfer(FNetWorldState& State, uint32 Connection, FStringView Address)
        {
            TVector<uint8> Buffer;
            FNetArchive Writer(Buffer);
            uint8 Type = static_cast<uint8>(ENetMessage::Transfer);
            FString Text(Address.GetData(), Address.Len());
            Writer << Type;
            Writer << Text;

            // Queued with the rest, since the client leaves as soon as it reads this.
            TScopeLock Scope(State.MessageLock);
            Net::AppendFramedMessage(State.PendingMessages[Connection], Buffer.GetData(), static_cast<SIZE_T>(Buffer.Num()));
        }

        void ApplyTransfer(CWorld* World, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8 Type = 0;
            FString Address;
            Reader << Type;
            Reader << Address;
            if (!Reader.HasError())
            {
                FollowTransfer(World, Address);
            }
        }

        bool HandleSessionMessage(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, bool bServer, FConnectionHandle Connection,
            ENetMessage Type, const uint8* Data, SIZE_T Size)
        {
            switch (Type)
            {
            case ENetMessage::AssignPeerId:
                if (!bServer)
                {
                    ApplyAssignPeerId(State, Data, Size);
                }
                return true;
            case ENetMessage::Welcome:
                if (!bServer)
                {
                    ApplyWelcome(World, State, Connection, Data, Size);
                }
                return true;
            case ENetMessage::ClientReady:
                if (bServer)
                {
                    ApplyClientReady(World, Registry, State, Connection, Data, Size);
                }
                return true;
            case ENetMessage::Transfer:
                if (!bServer)
                {
                    ApplyTransfer(World, Data, Size);
                }
                return true;
            case ENetMessage::LoadSubLevel:
                if (!bServer)
                {
                    ApplyLoadSubLevel(World, Registry, State, Data, Size);
                }
                return true;
            case ENetMessage::UnloadSubLevel:
                if (!bServer)
                {
                    ApplyUnloadSubLevel(World, Registry, State, Data, Size);
                }
                return true;
            case ENetMessage::SubLevelReady:
                if (bServer)
                {
                    ApplySubLevelReady(Registry, State, Connection.Value, Data, Size);
                }
                return true;
            default:
                return false;
            }
        }

        void TickHostSession(FNetWorldState& State)
        {
            if (State.PendingJoins.IsEmpty())
            {
                return;
            }
            const double Deadline = PlatformTime::Seconds() - GetDefault<CNetworkSettings>()->JoinTimeout;
            TVector<uint32> Late;
            for (const auto& [Connection, Since] : State.PendingJoins)
            {
                if (Since < Deadline)
                {
                    Late.Add(Connection);
                }
            }
            for (const uint32 Connection : Late)
            {
                LOG_DISPLAY("[Net][Server] Dropping client {}, which connected and never finished joining", Connection);
                RefuseClient(State, Connection, ENetLeaveReason::TimedOut);
            }
        }

        void TickClientSession(CWorld* World, FNetWorldState& State)
        {
            const double Timeout = GetDefault<CNetworkSettings>()->ConnectTimeout;
            if (!State.bClientConnected && State.ConnectStartTime >= 0.0 && PlatformTime::Seconds() - State.ConnectStartTime > Timeout)
            {
                State.ConnectStartTime = -1.0;
                State.Transport->Disconnect(State.ServerConnection, 0, true);
                LeaveHost(World, State, ENetLeaveReason::TimedOut);
            }

            if (State.bClientConnected && State.bWelcomed && !State.bJoinDispatched)
            {
                State.bJoinDispatched = true;
                SendSessionEvent(World, ENetSessionEventKind::JoinedHost, 0, ENetLeaveReason::None);
            }

            if (State.bClientConnected && State.bWelcomed && !State.bClientReadySent)
            {
                State.bClientReadySent = true;
                SendClientReady(World, State);
            }
        }
    }
}
