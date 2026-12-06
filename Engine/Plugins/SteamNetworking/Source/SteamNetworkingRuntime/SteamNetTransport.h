#pragma once

#include "Containers/HashTable.h"
#include "Containers/StaticArray.h"
#include "Networking/INetworkTransport.h"

class ISteamNetworkingSockets;
struct SteamNetConnectionStatusChangedCallback_t;

namespace Lumina
{
    class FSteamPlatform;

    // Lumina's netcode over Steam's networking sockets, one channel per lane so a stalled channel never holds up another.
    class FSteamNetTransport final : public INetworkTransport
    {
    public:

        static constexpr int32 kMaxChannels = 8;

        // A GamePort listens on that UDP port as a game server would, and none listens on VirtualPort for players dialing a SteamID.
        FSteamNetTransport(FSteamPlatform& InPlatform, ISteamNetworkingSockets* InSockets, int32 InVirtualPort, uint16 InGamePort);
        ~FSteamNetTransport() override;
        FSteamNetTransport(const FSteamNetTransport&) = delete;
        FSteamNetTransport& operator=(const FSteamNetTransport&) = delete;

        bool StartServer(const FListenParams& Params) override;
        FConnectionHandle ConnectToServer(const FConnectParams& Params) override;
        bool IsServer() const override { return bIsServer; }
        bool IsPeerToPeer() const { return GamePort == 0; }

        void Disconnect(FConnectionHandle Connection, uint32 Reason, bool bForce) override;

        bool Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode) override;
        void Broadcast(const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode) override;

        void Service(TVector<FNetworkEvent>& OutEvents) override;
        void Flush() override;

        EConnectionState GetConnectionState(FConnectionHandle Connection) const override;
        uint32 GetReliableBacklogBytes(FConnectionHandle Connection) const override;
        FString GetRemoteAddress(FConnectionHandle Connection) const override;

        FNetworkStats GetStats() const override { return Stats; }
        void GetConnectionStats(TVector<FConnectionStats>& OutStats) const override;

        // True when the change is on one of this transport's sockets, which it then acts on.
        bool OnConnectionStatusChanged(const SteamNetConnectionStatusChangedCallback_t& Change);

        // The platform is going away first, so every socket closes now and later calls do nothing.
        void Detach();

    private:

        struct FPeer
        {
            uint32                          Socket = 0;
            bool                            bConnected = false;
            uint64                          SentBytes = 0;
            uint64                          ReceivedBytes = 0;
            uint32                          PacketsSent = 0;
            TArray<uint16, kMaxChannels>    NextSendSequence{};
            TArray<uint16, kMaxChannels>    LastReceivedSequence{};
            TArray<bool, kMaxChannels>      bReceivedSequence{};
        };

        uint32 AddPeer(uint32 Socket);
        void MarkConnected(uint32 Handle, FPeer& Peer);
        void ClosePeer(uint32 Handle, bool bLinger, int32 Reason);
        bool SendTo(FPeer& Peer, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode);
        void ConfigureSocket(uint32 Socket);
        void TryDial();

        FSteamPlatform*                 Platform = nullptr;
        ISteamNetworkingSockets*        Sockets = nullptr;
        int32                           VirtualPort = 0;
        uint16                          GamePort = 0;
        uint32                          ListenSocket = 0;
        uint32                          PollGroup = 0;
        uint32                          MaxConnections = 0;
        uint8                           ChannelCount = 1;
        bool                            bIsServer = false;
        uint32                          NextHandle = 1;
        FString                         DialedAddress;
        FString                         DialTarget;
        uint16                          DialPort = 0;
        uint32                          DialHandle = 0;
        THashMap<uint32, FPeer>         Peers;
        THashMap<uint32, uint32>        HandleBySocket;
        TVector<FNetworkEvent>          PendingEvents;
        FNetworkStats                   Stats;
    };
}
