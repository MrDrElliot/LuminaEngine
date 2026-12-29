
// enet pulls <winsock2.h>; include it before anything that could drag in <windows.h>/<winsock.h>.
#include <enet/enet.h>
#include "ENetTransport.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Containers/StringFormat.h"
#include "Core/Console/ConsoleVariable.h"
#include "Log/Log.h"
#include "Core/CommandLine/CommandLine.h"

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

    struct FENetTransport::FImpl
    {
        ENetHost*                      Host       = nullptr;
        bool                           bIsServer  = false;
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

        void SendImmediate(uint32 PeerHandle, uint8 Channel, ESendMode Mode, const void* Data, SIZE_T Size)
        {
            ENetPacket* Packet = enet_packet_create(Data, Size, ToPacketFlags(Mode));
            if (Packet == nullptr)
            {
                return;
            }
            ENetPeer* Peer = FindPeer(FConnectionHandle{ PeerHandle });
            if (Peer == nullptr || enet_peer_send(Peer, Channel, Packet) < 0)
            {
                enet_packet_destroy(Packet); // no peer or the send failed, so ENet did not take ownership
            }
        }

        // A peer that went away meanwhile is skipped.
        void FlushDelayed()
        {
            Sim.Flush(enet_time_get(), [this](const FNetSimQueue::FPacket& P)
            {
                SendImmediate(P.Peer, P.Channel, P.Mode, P.Data.GetData(), static_cast<SIZE_T>(P.Data.Num()));
            });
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
        if (Impl->Host)
        {
            // disconnect_now queues the packet and flush pushes it, so the peer gets a clean disconnect.
            for (const auto& [Id, Peer] : Impl->Peers)
            {
                if (Peer != nullptr)
                {
                    enet_peer_disconnect_now(Peer, 0);
                }
            }
            if (!Impl->Peers.IsEmpty())
            {
                enet_host_flush(Impl->Host);
            }

            enet_host_destroy(Impl->Host);
            Impl->Host = nullptr;
        }
    }

    bool FENetTransport::StartServer(const FListenParams& Params)
    {
        if (Impl->Host)
        {
            LOG_ERROR("FENetTransport::StartServer: transport already has an active host");
            return false;
        }

        ENetAddress Address{};
        Address.host = ENET_HOST_ANY;
        Address.port = Params.Port;

        Impl->Host = enet_host_create(&Address, Params.MaxConnections, Params.ChannelCount,
            Params.IncomingBandwidth, Params.OutgoingBandwidth);

        if (Impl->Host == nullptr)
        {
            LOG_ERROR("FENetTransport::StartServer: failed to create host on port {}", Params.Port);
            return false;
        }

        EnablePacketCompression(Impl->Host);
        Impl->Host->intercept = &InterceptSimulatedLoss;
        Impl->Host->maximumWaitingData = MaxClientPacketBytes;
        if (Params.MaxPerAddress > 0)
        {
            Impl->Host->duplicatePeers = Params.MaxPerAddress;
        }

        Impl->bIsServer = true;
        LOG_DISPLAY("Network: ENet server listening on port {} (max {} connections)", Params.Port, Params.MaxConnections);
        return true;
    }

    FConnectionHandle FENetTransport::ConnectToServer(const FConnectParams& Params)
    {
        if (Impl->Host)
        {
            LOG_ERROR("FENetTransport::ConnectToServer: transport already has an active host");
            return FConnectionHandle::Invalid();
        }

        Impl->Host = enet_host_create(nullptr, 1, Params.ChannelCount, 0, 0);
        if (Impl->Host == nullptr)
        {
            LOG_ERROR("FENetTransport::ConnectToServer: failed to create client host");
            return FConnectionHandle::Invalid();
        }
        EnablePacketCompression(Impl->Host);
        Impl->Host->intercept = &InterceptSimulatedLoss;
        Impl->bIsServer = false;

        ENetAddress Address{};
        if (enet_address_set_host(&Address, *Params.Address.Host) != 0)
        {
            LOG_ERROR("FENetTransport::ConnectToServer: could not resolve host '{}'", *Params.Address.Host);
            enet_host_destroy(Impl->Host);
            Impl->Host = nullptr;
            return FConnectionHandle::Invalid();
        }
        Address.port = Params.Address.Port;

        ENetPeer* Peer = enet_host_connect(Impl->Host, &Address, Params.ChannelCount, 0);
        if (Peer == nullptr)
        {
            LOG_ERROR("FENetTransport::ConnectToServer: no available peers for connection");
            enet_host_destroy(Impl->Host);
            Impl->Host = nullptr;
            return FConnectionHandle::Invalid();
        }

        FConnectionHandle Handle{ Impl->AllocHandle() };
        Peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(Handle.Value));
        Impl->Peers[Handle.Value] = Peer;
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
            Peer->data = nullptr;
            Impl->Peers.Remove(Connection.Value);
        }
        else
        {
            enet_peer_disconnect_later(Peer, Reason); // a DISCONNECT event will finalize the mapping
        }
    }

    bool FENetTransport::Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode)
    {
        if (Impl->Host == nullptr || Impl->FindPeer(Connection) == nullptr)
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

    void FENetTransport::Flush()
    {
        if (Impl->Host != nullptr)
        {
            Impl->FlushDelayed();
            enet_host_flush(Impl->Host);
        }
    }

    void FENetTransport::Service(TVector<FNetworkEvent>& OutEvents)
    {
        if (Impl->Host == nullptr)
        {
            return;
        }

        Impl->FlushDelayed(); // release any latency-delayed packets that are now due

        // ENet has one limit for both directions, and only what a client sends has to be small.
        const size_t SendLimit = Impl->Host->maximumPacketSize;
        Impl->Host->maximumPacketSize = Impl->bIsServer ? MaxClientPacketBytes : SendLimit;

        ENetEvent Event;
        while (enet_host_service(Impl->Host, &Event, 0) > 0)
        {
            switch (Event.type)
            {
            case ENET_EVENT_TYPE_CONNECT:
                {
                    DisablePacketThrottle(Event.peer);
                    uint32 Id;
                    if (Impl->bIsServer)
                    {
                        Id = Impl->AllocHandle();
                        Event.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(Id));
                        Impl->Peers[Id] = Event.peer;
                    }
                    else
                    {
                        // The handle was assigned in ConnectToServer, and CONNECT only confirms it.
                        Id = static_cast<uint32>(reinterpret_cast<uintptr_t>(Event.peer->data));
                    }

                    FNetworkEvent& Out = OutEvents.EmplaceGetRef();
                    Out.Type       = ENetworkEventType::Connected;
                    Out.Connection = FConnectionHandle{ Id };
                }
                break;

            case ENET_EVENT_TYPE_RECEIVE:
                {
                    const uint32 Id = static_cast<uint32>(reinterpret_cast<uintptr_t>(Event.peer->data));

                    FNetworkEvent& Out = OutEvents.EmplaceGetRef();
                    Out.Type       = ENetworkEventType::Data;
                    Out.Connection = FConnectionHandle{ Id };
                    Out.Channel    = Event.channelID;
                    Out.Data.Append(Event.packet->data, Event.packet->data + Event.packet->dataLength);

                    enet_packet_destroy(Event.packet);
                }
                break;

            case ENET_EVENT_TYPE_DISCONNECT:
                {
                    const uint32 Id = static_cast<uint32>(reinterpret_cast<uintptr_t>(Event.peer->data));

                    FNetworkEvent& Out = OutEvents.EmplaceGetRef();
                    Out.Type       = ENetworkEventType::Disconnected;
                    Out.Connection = FConnectionHandle{ Id };
                    Out.Reason     = Event.data;

                    Impl->Peers.Remove(Id);
                    Event.peer->data = nullptr;
                }
                break;

            default:
                break;
            }
        }
        Impl->Host->maximumPacketSize = SendLimit;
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
        if (Impl->Host != nullptr)
        {
            Stats.TotalSentBytes       = Impl->Host->totalSentData;
            Stats.TotalReceivedBytes   = Impl->Host->totalReceivedData;
            Stats.TotalSentPackets     = Impl->Host->totalSentPackets;
            Stats.TotalReceivedPackets = Impl->Host->totalReceivedPackets;
            Stats.IncomingBandwidth    = Impl->Host->incomingBandwidth;
            Stats.OutgoingBandwidth    = Impl->Host->outgoingBandwidth;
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
