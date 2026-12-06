#pragma once

#include "Platform/GenericPlatform.h"
#include "Core/LuminaMacros.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "NetworkTypes.generated.h"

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

    // Who a script RPC runs on.
    enum class ERpcTarget : uint8
    {
        Broadcast = 0, // the host and every client
        Host      = 1, // the host only
        Owner     = 2, // the entity's owning connection only
    };

    // Why a client's session with its host ended.
    REFLECT()
    enum class ENetLeaveReason : uint8
    {
        None             = 0,
        ConnectFailed    = 1, // the host could not be reached
        TimedOut         = 2, // the host never answered within the connect timeout
        HostClosed       = 3, // the session was up and the host went away
        ProtocolMismatch = 4, // the host runs a different build
        Kicked           = 5, // the host removed this player
        Banned           = 6, // the host refuses this player for the rest of its run
        ServerFull       = 7, // every player slot is taken
        WrongPassword    = 8, // the host needs a password this player did not give
        HostTraveling    = 9, // the host changed map and this player could not follow
    };

    // How an RPC travels, spelled the same in FUNCTION(NetFlags = ...).
    REFLECT(BitMask)
    enum class ENetFlags : uint8
    {
        None       = 0,
        Unreliable = 1 << 0, // may be dropped, for frequent cosmetic calls
        AnyCaller  = 1 << 1, // accepted from every connection, where by default only the entity's owner and the host may call it
    };

    ENUM_CLASS_FLAGS(ENetFlags);

    // Where a net message goes. A client sends only to the host, and the host to one client, every client, or every client and itself.
    REFLECT()
    enum class ENetMessageTarget : uint8
    {
        Host     = 0,
        Client   = 1,
        Clients  = 2,
        Everyone = 3,
    };

    // Who may write a Sync field, spelled the same in PROPERTY(Sync = ...).
    REFLECT(BitMask)
    enum class ESyncFlags : uint8
    {
        None      = 0,
        FromOwner = 1 << 0, // the owning client writes it too, and the host may refuse the write through Validate
    };

    ENUM_CLASS_FLAGS(ESyncFlags);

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
}
