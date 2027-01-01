#pragma once

#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "ModuleAPI.h"

namespace Lumina
{
    // Opaque transport-agnostic connection id. 0 == invalid. The backend maps it to its own peer type.
    struct FConnectionHandle
    {
        uint32 Value = 0;

        constexpr bool IsValid() const { return Value != 0; }

        constexpr bool operator==(const FConnectionHandle& Other) const { return Value == Other.Value; }
        constexpr bool operator!=(const FConnectionHandle& Other) const { return Value != Other.Value; }

        static constexpr FConnectionHandle Invalid() { return FConnectionHandle{}; }
    };

    enum class ESendMode : uint8
    {
        Reliable,            // Guaranteed, ordered.
        Unreliable,          // No guarantee, unsequenced.
        UnreliableSequenced, // No guarantee, but late packets are dropped (sequenced).
    };

    enum class EConnectionState : uint8
    {
        Disconnected,
        Connecting,
        Connected,
    };

    enum class ENetworkEventType : uint8
    {
        Connected,
        Disconnected,
        Data,
    };

    struct FNetworkAddress
    {
        FString Host;       // Hostname or dotted IPv4; resolved by the backend.
        uint16  Port = 0;
    };

    struct FListenParams
    {
        uint16 Port              = 0;
        uint32 MaxConnections    = 32;
        uint8  ChannelCount      = 2;
        uint32 IncomingBandwidth = 0; // bytes/sec, 0 == unlimited
        uint32 OutgoingBandwidth = 0; // bytes/sec, 0 == unlimited
        uint32 MaxPerAddress     = 0; // connections one address may hold, 0 == unlimited
        uint32 Sockets           = 1; // ports from Port up to spread the connections over, each served on a thread of its own
    };

    struct FConnectParams
    {
        FNetworkAddress Address;
        uint8           ChannelCount = 2;
        uint32          TimeoutMs    = 5000;
    };

    // One serviced network event. Data is populated only for ENetworkEventType::Data.
    struct FNetworkEvent
    {
        ENetworkEventType Type       = ENetworkEventType::Data;
        FConnectionHandle Connection;
        uint8             Channel    = 0;
        // Disconnected only, the code the other end closed with, 0 when it gave none or the link just dropped.
        uint32            Reason     = 0;
        TVector<uint8>    Data;
    };

    // A packet to one connection. What Data points at only has to last for the call it is passed to.
    struct FNetPacket
    {
        FConnectionHandle Connection;
        const void*       Data    = nullptr;
        SIZE_T            Size    = 0;
        uint8             Channel = 0;
        ESendMode         Mode    = ESendMode::Reliable;
    };

    // Host-level transport counters (cumulative since start), for the network debug tool.
    struct FNetworkStats
    {
        uint64 TotalSentBytes       = 0;
        uint64 TotalReceivedBytes   = 0;
        uint64 TotalSentPackets     = 0;
        uint64 TotalReceivedPackets = 0;
        uint32 IncomingBandwidth    = 0; // bytes/sec, 0 == unlimited
        uint32 OutgoingBandwidth    = 0;
    };

    // Per-connection (peer) stats.
    struct FConnectionStats
    {
        uint32           ConnectionId      = 0;
        EConnectionState State             = EConnectionState::Disconnected;
        uint32           RoundTripTimeMs   = 0;
        float            PacketLoss        = 0.0f; // 0..1
        uint64           SentBytes         = 0;
        uint64           ReceivedBytes     = 0;
        uint32           PacketsSent       = 0;
        uint32           PacketsLost       = 0;
    };

    // Backend-agnostic networking transport.
    class NETWORKINGRUNTIME_API INetworkTransport
    {
    public:

        virtual ~INetworkTransport() = default;

        // Bind + listen. Returns false on failure (port in use, socket error).
        virtual bool StartServer(const FListenParams& Params) = 0;

        // Returns an invalid handle on immediate failure, otherwise a Connected or Disconnected event follows from Service().
        virtual FConnectionHandle ConnectToServer(const FConnectParams& Params) = 0;

        virtual bool IsServer() const = 0;

        // Schedule a disconnect, once everything already sent has arrived. bForce drops the peer immediately without the disconnect handshake.
        virtual void Disconnect(FConnectionHandle Connection, uint32 Reason = 0, bool bForce = false) = 0;

        // Queue a packet to one connection. Returns false if the handle is unknown.
        virtual bool Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode) = 0;

        // Queues a whole tick's packets, in order for each connection, which a backend may spread over several threads.
        virtual void SendAll(TSpan<const FNetPacket> Packets)
        {
            for (const FNetPacket& Packet : Packets) { Send(Packet.Connection, Packet.Data, Packet.Size, Packet.Channel, Packet.Mode); }
        }

        // Pump the backend and append any events produced this call to OutEvents. Non-blocking.
        virtual void Service(TVector<FNetworkEvent>& OutEvents) = 0;

        // Puts everything queued by Send on the wire now instead of at the next Service.
        virtual void Flush() {}

        virtual EConnectionState GetConnectionState(FConnectionHandle Connection) const = 0;

        // Used as a backpressure signal for property replication, and defaults to 0 for backends that do not expose it.
        virtual uint32 GetReliableBacklogBytes(FConnectionHandle Connection) const { return 0; }

        // Who is on the other end, as an address a client could dial, or empty when the backend cannot tell.
        virtual FString GetRemoteAddress(FConnectionHandle Connection) const { return {}; }

        //~ Debug/telemetry (optional; default empty for backends that don't track it).
        virtual FNetworkStats GetStats() const { return {}; }
        virtual bool          GetConnectionStats(FConnectionHandle Connection, FConnectionStats& OutStats) const { return false; }
    };
}
