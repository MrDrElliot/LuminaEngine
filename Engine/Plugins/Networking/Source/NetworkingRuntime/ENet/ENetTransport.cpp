
// enet pulls <winsock2.h>; include it before anything that could drag in <windows.h>/<winsock.h>.
#include <enet/enet.h>
#include "ENetTransport.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Containers/StringFormat.h"
#include "Core/Console/ConsoleVariable.h"
#include "Log/Log.h"
#include "Containers/Algorithm.h"
#include "Core/CommandLine/CommandLine.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    // Global, so one setting degrades the whole local session, driven from the Play settings popup.
    static TConsoleVar<int32> CVarSimLatencyMs("Net.Sim.LatencyMs", 0,
        "Simulated one-way send latency in milliseconds (0 = off). Applied to outgoing packets.");
    static TConsoleVar<float> CVarSimPacketLossPct("Net.Sim.PacketLossPct", 0.0f,
        "Simulated packet loss, 0..100%, taken from every datagram a peer receives, so reliable traffic pays for its retransmits as on a real link.");

    // Both peers must enable it, which they do, and it is read once at host creation.
    static TConsoleVar<bool> CVarCompression("Net.Compression", false,
        "Compress packets with ENet's range coder. Quantized snapshots barely shrink and it costs real CPU per peer, so it is off. Both peers must match.");

    // ENet drops unreliable packets at random when a slow frame makes an ack late, which the replication's own budget and loss tracking handle better.
    static void DisablePacketThrottle(ENetPeer* Peer)
    {
        enet_peer_throttle_configure(Peer, ENET_PEER_PACKET_THROTTLE_INTERVAL, ENET_PEER_PACKET_THROTTLE_SCALE, 0);
    }

    // The most a server takes in one packet from a client, and holds for it at once, since both are memory a client gets to claim.
    static constexpr size_t MaxClientPacketBytes = 1024 * 1024;

    static void EnablePacketCompression(ENetHost* Host)
    {
        if (Host == nullptr || !CVarCompression.GetValue() || Global::GCommandLine->Has("netnocompress"))
        {
            return;
        }
        if (enet_host_compress_with_range_coder(Host) != 0)
        {
            LOG_WARN("Network: failed to install ENet range-coder compression");
        }
    }

    static enet_uint32 ToPacketFlags(ESendMode Mode)
    {
        switch (Mode)
        {
        case ESendMode::Reliable:            return ENET_PACKET_FLAG_RELIABLE;
        case ESendMode::Unreliable:          return ENET_PACKET_FLAG_UNSEQUENCED;
        case ESendMode::UnreliableSequenced: return ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT; // else one over the MTU goes reliably
        }
        return ENET_PACKET_FLAG_RELIABLE;
    }

    static EConnectionState ToConnectionState(ENetPeerState State)
    {
        switch (State)
        {
        case ENET_PEER_STATE_DISCONNECTED: return EConnectionState::Disconnected;
        case ENET_PEER_STATE_CONNECTED:    return EConnectionState::Connected;
        default:                           return EConnectionState::Connecting;
        }
    }

    bool NetSim::DropsDatagram(const uint8* Data, SIZE_T Size, uint32 Salt, float LossPct)
    {
        if (LossPct <= 0.0f)
        {
            return false;
        }
        uint32 Hash = 2166136261u ^ (Salt * 0x9E3779B9u);
        for (SIZE_T Index = 0; Index < Size && Index < 64; ++Index)
        {
            Hash = (Hash ^ Data[Index]) * 16777619u;
        }
        Hash ^= Hash >> 15;
        Hash *= 0x2C1B3C6Du;
        Hash ^= Hash >> 12;
        return static_cast<float>(Hash % 10000u) < LossPct * 100.0f;
    }

    // Takes datagrams before ENet reads them, acknowledgements and retransmits included.
    static int ENET_CALLBACK InterceptSimulatedLoss(ENetHost* Host, ENetEvent*)
    {
        return NetSim::DropsDatagram(Host->receivedData, Host->receivedDataLength, Host->totalReceivedPackets, CVarSimPacketLossPct.GetValue()) ? 1 : 0;
    }

    bool FNetSimQueue::Submit(uint32 Peer, uint8 Channel, ESendMode Mode, const void* Data, SIZE_T Size, uint32 NowMs, int32 LatencyMs)
    {
        if (LatencyMs <= 0 && Delayed.IsEmpty())
        {
            return false;
        }

        // Never release before a packet queued earlier, even after the latency was lowered.
        uint32 ReleaseTime = NowMs + static_cast<uint32>(Math::Max(LatencyMs, 0));
        if (!Delayed.IsEmpty())
        {
            ReleaseTime = Math::Max(ReleaseTime, Delayed.Last().ReleaseTime);
        }

        FPacket& P = Delayed.EmplaceGetRef();
        P.Peer        = Peer;
        P.Channel     = Channel;
        P.Mode        = Mode;
        P.ReleaseTime = ReleaseTime;
        P.Data.Append(static_cast<const uint8*>(Data), static_cast<const uint8*>(Data) + Size);
        return true;
    }

    // Submit keeps ReleaseTime non-decreasing, so a due prefix is safe to flush and erase.
    void FNetSimQueue::Flush(uint32 NowMs, TFunctionRef<void(const FPacket&)> Send)
    {
        int32 Count = 0;
        while (Count < Delayed.Num() && Delayed[Count].ReleaseTime <= NowMs)
        {
            Send(Delayed[Count]);
            ++Count;
        }
        if (Count > 0)
        {
            Delayed.RemoveAt(0, Count);
        }
    }

    namespace
    {
        // The most connections ENet keeps on one socket.
        constexpr uint32 kMaxPerSocket = ENET_PROTOCOL_MAXIMUM_PEER_ID;

        // Sockets fill unevenly, and the first also holds those it is about to send on.
        constexpr uint32 kSpareConnections = 64;

        // Whoever has not come by then is not coming.
        constexpr uint32 kArrivesWithinMs = 5000;

        // The first thing a server says to whoever it keeps, since a client it sends on to another port was connected for a moment too.
        constexpr uint8 kWelcome = 0xC5;

        // The reason a client is closed with when it is to come to another port, which is how far up from the first in the low byte.
        constexpr uint32 kMoved     = 0x4D4F5600;
        constexpr uint32 kMovedMask = 0xFFFFFF00;
        constexpr uint32 kMaxSockets = 64;
    }

    struct FENetTransport::FImpl
    {
        // One socket, which only one thread touches at a time.
        struct FSocket
        {
            ENetHost*          Host = nullptr;
            TVector<ENetEvent> Events;
            uint32             Held   = 0; // server, connections it keeps
            uint32             Coming = 0; // and those sent here that have not arrived
        };

        TVector<FSocket>               Sockets;   // a client has one
        uint32                         LastSentOn = 0; // server, when somebody was last sent to another socket
        uint32                         MaxPerAddress = 0; // server, connections one address may hold, 0 is unlimited
        bool                           bIsServer  = false;
        bool                           bWelcomed  = false; // client, the server said it keeps it
        uint32                         NextHandle = 1;
        THashMap<uint32, ENetPeer*>    Peers;
        FNetSimQueue                   Sim;

        uint32 AllocHandle()
        {
            uint32 Id = NextHandle++;
            if (NextHandle == 0) // wrapped; 0 is reserved for invalid
            {
                NextHandle = 1;
            }
            return Id;
        }

        ENetPeer* FindPeer(FConnectionHandle Handle) const
        {
            auto It = Peers.Find(Handle.Value);
            return It != nullptr ? (*It) : nullptr;
        }

        static void SendTo(ENetPeer* Peer, uint8 Channel, ESendMode Mode, const void* Data, SIZE_T Size)
        {
            ENetPacket* Packet = enet_packet_create(Data, Size, ToPacketFlags(Mode));
            if (Packet != nullptr && enet_peer_send(Peer, Channel, Packet) < 0)
            {
                enet_packet_destroy(Packet); // the send failed, so ENet did not take ownership
            }
        }

        void SendImmediate(uint32 PeerHandle, uint8 Channel, ESendMode Mode, const void* Data, SIZE_T Size)
        {
            if (ENetPeer* Peer = FindPeer(FConnectionHandle{ PeerHandle })) { SendTo(Peer, Channel, Mode, Data, Size); }
        }

        // A peer that went away meanwhile is skipped.
        void FlushDelayed()
        {
            Sim.Flush(enet_time_get(), [this](const FNetSimQueue::FPacket& P)
            {
                SendImmediate(P.Peer, P.Channel, P.Mode, P.Data.GetData(), static_cast<SIZE_T>(P.Data.Num()));
            });
        }

        bool IsOpen() const { return !Sockets.IsEmpty(); }

        void Close()
        {
            for (const FSocket& Socket : Sockets)
            {
                enet_host_flush(Socket.Host);
                enet_host_destroy(Socket.Host);
            }
            Sockets.Reset();
        }

        // Each on a worker of its own when there are several, since most of what a send costs is spent in the operating system.
        template<typename TFunc>
        void ForEachSocket(TFunc&& Func)
        {
            if (Sockets.Num() == 1)
            {
                Func(Sockets[0]);
                return;
            }
            Jobs::ParallelFor(static_cast<uint32>(Sockets.Num()), [&](uint32 Index, uint32) { Func(Sockets[static_cast<int32>(Index)]); });
        }

        static uint32 HandleOf(const ENetPeer* Peer) { return static_cast<uint32>(reinterpret_cast<uintptr_t>(Peer->data)); }

        void SetHandle(ENetPeer* Peer, uint32 Handle)
        {
            Peer->data    = reinterpret_cast<void*>(static_cast<uintptr_t>(Handle));
            Peers[Handle] = Peer;
        }

        // The emptiest, counting those already sent there.
        uint32 PickSocket()
        {
            const uint32 Now = enet_time_get();
            if (Now - LastSentOn > kArrivesWithinMs)
            {
                for (FSocket& Socket : Sockets) { Socket.Coming = 0; }
            }
            const auto Count = [](const FSocket& Socket) { return Socket.Held + Socket.Coming; };
            FSocket* const Picked = &*Algo::MinElement(Sockets, [&](const FSocket& A, const FSocket& B) { return Count(A) < Count(B); });
            if (Picked != &Sockets[0])
            {
                ++Picked->Coming;
                LastSentOn = Now;
            }
            return static_cast<uint32>(Picked - &Sockets[0]);
        }

        void Forget(uint32 Handle, ENetPeer* Peer)
        {
            Peer->data = nullptr;
            Peers.Remove(Handle);
            for (FSocket& Socket : Sockets) { Socket.Held -= bIsServer && Socket.Host == Peer->host ? 1u : 0u; }
        }

        // ENet counts an address on one socket only.
        bool HasTooMany(const ENetAddress& Address) const
        {
            return static_cast<uint32>(Algo::CountIf(Peers, [&](const auto& Held) { return Held.Value->address.host == Address.host; })) >= MaxPerAddress;
        }

        // Server, keeps whoever connected or sends it on to the socket it is to use. Returns the handle it goes by, 0 when it is not kept here.
        uint32 Accept(uint32 Socket, ENetPeer* Peer)
        {
            Peer->data = nullptr;
            if (Sockets.Num() > 1 && MaxPerAddress > 0 && HasTooMany(Peer->address))
            {
                enet_peer_disconnect(Peer, 0);
                return 0;
            }
            const uint32 Target = Socket == 0 ? PickSocket() : Socket;
            if (Target != Socket)
            {
                enet_peer_disconnect(Peer, kMoved | Target);
                return 0;
            }
            const uint32 Handle = AllocHandle();
            SetHandle(Peer, Handle);
            FSocket& Kept = Sockets[static_cast<int32>(Socket)];
            ++Kept.Held;
            Kept.Coming -= Kept.Coming > 0 ? 1u : 0u;
            SendImmediate(Handle, 0, ESendMode::Reliable, &kWelcome, sizeof(kWelcome));
            return Handle;
        }

        // Client, follows the server to another of its ports. Returns false when there is no getting there.
        bool Follow(const ENetPeer* Left, uint32 Steps)
        {
            const uint32 Handle = HandleOf(Left);
            ENetAddress Address = Left->address;
            Address.port        = static_cast<enet_uint16>(Address.port + Steps);
            ENetPeer* Peer      = enet_host_connect(Sockets[0].Host, &Address, Left->channelCount != 0 ? Left->channelCount : Sockets[0].Host->channelLimit, 0);
            if (Peer != nullptr) { SetHandle(Peer, Handle); }
            return Peer != nullptr;
        }

        bool ApplySim(uint32 PeerHandle, uint8 Channel, ESendMode Mode, const void* Data, SIZE_T Size)
        {
            return Sim.Submit(PeerHandle, Channel, Mode, Data, Size, enet_time_get(), CVarSimLatencyMs.GetValue());
        }
    };

    FENetTransport::FENetTransport()
        : Impl(MakeUnique<FImpl>())
    {
    }

    FENetTransport::~FENetTransport()
    {
        // disconnect_now queues the packet and closing pushes it, so the peer gets a clean disconnect.
        for (const auto& [Id, Peer] : Impl->Peers)
        {
            if (Peer != nullptr)
            {
                enet_peer_disconnect_now(Peer, 0);
            }
        }
        Impl->Close();
    }

    bool FENetTransport::StartServer(const FListenParams& Params)
    {
        if (Impl->IsOpen())
        {
            LOG_ERROR("FENetTransport::StartServer: transport already has an active host");
            return false;
        }

        const uint32 Count    = Math::Clamp(Math::Max(Params.Sockets, (Params.MaxConnections + kMaxPerSocket - 1) / kMaxPerSocket), 1u, kMaxSockets);
        const uint32 Capacity = Count == 1 ? Params.MaxConnections : Math::Min((Params.MaxConnections + Count - 1) / Count + kSpareConnections, kMaxPerSocket);
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            ENetAddress Address{};
            Address.host = ENET_HOST_ANY;
            Address.port = static_cast<enet_uint16>(Params.Port + Index);

            ENetHost* Host = enet_host_create(&Address, Capacity, Params.ChannelCount, Params.IncomingBandwidth / Count, Params.OutgoingBandwidth / Count);
            if (Host == nullptr)
            {
                LOG_ERROR("FENetTransport::StartServer: failed to create host on port {}", Address.port);
                Impl->Close();
                return false;
            }
            Impl->Sockets.EmplaceGetRef().Host = Host;

            EnablePacketCompression(Host);
            Host->intercept = &InterceptSimulatedLoss;
            Host->maximumWaitingData = MaxClientPacketBytes;
            if (Params.MaxPerAddress > 0)
            {
                Host->duplicatePeers = Params.MaxPerAddress;
            }
        }

        Impl->bIsServer     = true;
        Impl->MaxPerAddress = Params.MaxPerAddress;
        LOG_DISPLAY("Network: ENet server listening on {} (max {} connections)",
            Count == 1 ? Format("port {}", Params.Port) : Format("ports {} to {}", Params.Port, Params.Port + Count - 1), Params.MaxConnections);
        return true;
    }

    FConnectionHandle FENetTransport::ConnectToServer(const FConnectParams& Params)
    {
        if (Impl->IsOpen())
        {
            LOG_ERROR("FENetTransport::ConnectToServer: transport already has an active host");
            return FConnectionHandle::Invalid();
        }

        ENetHost* Host = enet_host_create(nullptr, 1, Params.ChannelCount, 0, 0);
        if (Host == nullptr)
        {
            LOG_ERROR("FENetTransport::ConnectToServer: failed to create client host");
            return FConnectionHandle::Invalid();
        }
        Impl->Sockets.EmplaceGetRef().Host = Host;
        EnablePacketCompression(Host);
        Host->intercept = &InterceptSimulatedLoss;
        Impl->bIsServer = false;
        Impl->bWelcomed = false;

        ENetAddress Address{};
        if (enet_address_set_host(&Address, *Params.Address.Host) != 0)
        {
            LOG_ERROR("FENetTransport::ConnectToServer: could not resolve host '{}'", *Params.Address.Host);
            Impl->Close();
            return FConnectionHandle::Invalid();
        }
        Address.port = Params.Address.Port;

        ENetPeer* Peer = enet_host_connect(Host, &Address, Params.ChannelCount, 0);
        if (Peer == nullptr)
        {
            LOG_ERROR("FENetTransport::ConnectToServer: no available peers for connection");
            Impl->Close();
            return FConnectionHandle::Invalid();
        }

        const FConnectionHandle Handle{ Impl->AllocHandle() };
        Impl->SetHandle(Peer, Handle.Value);
        return Handle;
    }

    bool FENetTransport::IsServer() const
    {
        return Impl->bIsServer;
    }

    void FENetTransport::Disconnect(FConnectionHandle Connection, uint32 Reason, bool bForce)
    {
        ENetPeer* Peer = Impl->FindPeer(Connection);
        if (Peer == nullptr)
        {
            return;
        }

        if (bForce)
        {
            enet_peer_disconnect_now(Peer, Reason);
            // disconnect_now emits no event; drop the mapping here.
            Impl->Forget(Connection.Value, Peer);
        }
        else
        {
            enet_peer_disconnect_later(Peer, Reason); // a DISCONNECT event will finalize the mapping
        }
    }

    bool FENetTransport::Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode)
    {
        if (Impl->FindPeer(Connection) == nullptr)
        {
            return false;
        }

        if (Impl->ApplySim(Connection.Value, Channel, Mode, Data, Size))
        {
            return true; // dropped or queued by the network simulator
        }

        Impl->SendImmediate(Connection.Value, Channel, Mode, Data, Size);
        return true;
    }

    void FENetTransport::SendAll(TSpan<const FNetPacket> Packets)
    {
        if (Impl->Sockets.Num() <= 1 || CVarSimLatencyMs.GetValue() > 0 || !Impl->Sim.IsEmpty())
        {
            INetworkTransport::SendAll(Packets);
            return;
        }
        Impl->ForEachSocket([&](const FImpl::FSocket& Socket)
        {
            for (const FNetPacket& Packet : Packets)
            {
                ENetPeer* const Peer = Impl->FindPeer(Packet.Connection);
                if (Peer != nullptr && Peer->host == Socket.Host) { FImpl::SendTo(Peer, Packet.Channel, Packet.Mode, Packet.Data, Packet.Size); }
            }
        });
    }

    void FENetTransport::Flush()
    {
        if (Impl->IsOpen())
        {
            Impl->FlushDelayed();
            Impl->ForEachSocket([](const FImpl::FSocket& Socket) { enet_host_flush(Socket.Host); });
        }
    }

    void FENetTransport::Service(TVector<FNetworkEvent>& OutEvents)
    {
        if (!Impl->IsOpen())
        {
            return;
        }

        Impl->FlushDelayed(); // release any latency-delayed packets that are now due

        const bool bServer = Impl->bIsServer;
        Impl->ForEachSocket([bServer](FImpl::FSocket& Socket)
        {
            // ENet has one limit for both directions, and only what a client sends has to be small.
            const size_t SendLimit = Socket.Host->maximumPacketSize;
            Socket.Host->maximumPacketSize = bServer ? MaxClientPacketBytes : SendLimit;
            ENetEvent Event;
            while (enet_host_service(Socket.Host, &Event, 0) > 0) { Socket.Events.Add(Event); }
            Socket.Host->maximumPacketSize = SendLimit;
        });

        const auto Report = [&OutEvents](ENetworkEventType Type, uint32 Handle) -> FNetworkEvent&
        {
            FNetworkEvent& Out = OutEvents.EmplaceGetRef();
            Out.Type       = Type;
            Out.Connection = FConnectionHandle{ Handle };
            return Out;
        };
        for (int32 Index = 0; Index < Impl->Sockets.Num(); ++Index)
        {
            FImpl::FSocket& Socket = Impl->Sockets[Index];
            for (const ENetEvent& Event : Socket.Events)
            {
                const uint32 Handle = FImpl::HandleOf(Event.peer);
                switch (Event.type)
                {
                case ENET_EVENT_TYPE_CONNECT:
                    DisablePacketThrottle(Event.peer);
                    if (bServer)
                    {
                        if (const uint32 Accepted = Impl->Accept(static_cast<uint32>(Index), Event.peer); Accepted != 0) { Report(ENetworkEventType::Connected, Accepted); }
                    }
                    break;

                case ENET_EVENT_TYPE_RECEIVE:
                    if (Handle != 0 && !bServer && !Impl->bWelcomed)
                    {
                        // What is not reliable can overtake the welcome.
                        if (Event.channelID == 0)
                        {
                            Impl->bWelcomed = true;
                            Report(ENetworkEventType::Connected, Handle);
                        }
                    }
                    else if (Handle != 0)
                    {
                        FNetworkEvent& Out = Report(ENetworkEventType::Data, Handle);
                        Out.Channel = Event.channelID;
                        Out.Data.Append(Event.packet->data, Event.packet->data + Event.packet->dataLength);
                    }
                    enet_packet_destroy(Event.packet);
                    break;

                case ENET_EVENT_TYPE_DISCONNECT:
                    if (Handle != 0 && (bServer || (Event.data & kMovedMask) != kMoved || !Impl->Follow(Event.peer, Event.data & ~kMovedMask)))
                    {
                        Report(ENetworkEventType::Disconnected, Handle).Reason = Event.data;
                        Impl->Forget(Handle, Event.peer);
                    }
                    break;

                default:
                    break;
                }
            }
            Socket.Events.Reset();
        }
    }

    EConnectionState FENetTransport::GetConnectionState(FConnectionHandle Connection) const
    {
        ENetPeer* Peer = Impl->FindPeer(Connection);
        if (Peer == nullptr)
        {
            return EConnectionState::Disconnected;
        }
        return ToConnectionState(Peer->state);
    }

    uint32 FENetTransport::GetReliableBacklogBytes(FConnectionHandle Connection) const
    {
        ENetPeer* Peer = Impl->FindPeer(Connection);
        return Peer != nullptr ? static_cast<uint32>(Peer->reliableDataInTransit) : 0;
    }

    FString FENetTransport::GetRemoteAddress(FConnectionHandle Connection) const
    {
        ENetPeer* Peer = Impl->FindPeer(Connection);
        char Ip[64] = {};
        if (Peer == nullptr || enet_address_get_host_ip(&Peer->address, Ip, sizeof(Ip)) != 0)
        {
            return {};
        }
        return Format("{}:{}", static_cast<const char*>(Ip), Peer->address.port);
    }

    FNetworkStats FENetTransport::GetStats() const
    {
        FNetworkStats Stats;
        for (const FImpl::FSocket& Socket : Impl->Sockets)
        {
            Stats.TotalSentBytes       += Socket.Host->totalSentData;
            Stats.TotalReceivedBytes   += Socket.Host->totalReceivedData;
            Stats.TotalSentPackets     += Socket.Host->totalSentPackets;
            Stats.TotalReceivedPackets += Socket.Host->totalReceivedPackets;
            Stats.IncomingBandwidth    += Socket.Host->incomingBandwidth;
            Stats.OutgoingBandwidth    += Socket.Host->outgoingBandwidth;
        }
        return Stats;
    }

    bool FENetTransport::GetConnectionStats(FConnectionHandle Connection, FConnectionStats& OutStats) const
    {
        const ENetPeer* Peer = Impl->FindPeer(Connection);
        if (Peer == nullptr)
        {
            return false;
        }
        OutStats.ConnectionId    = Connection.Value;
        OutStats.State           = ToConnectionState(Peer->state);
        OutStats.RoundTripTimeMs = Peer->roundTripTime;
        OutStats.PacketLoss      = static_cast<float>(Peer->packetLoss) / static_cast<float>(ENET_PEER_PACKET_LOSS_SCALE);
        OutStats.SentBytes       = Peer->outgoingDataTotal;
        OutStats.ReceivedBytes   = Peer->incomingDataTotal;
        OutStats.PacketsSent     = Peer->packetsSent;
        OutStats.PacketsLost     = Peer->packetsLost;
        return true;
    }
}
