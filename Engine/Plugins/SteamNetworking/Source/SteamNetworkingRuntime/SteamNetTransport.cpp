#include "RuntimePCH.h"
#include "SteamNetTransport.h"

#include "Containers/StringFormat.h"
#include "Log/Log.h"
#include "Memory/Memcpy.h"
#include "SteamPlatform.h"

#include "SteamSDK.h"
#include <steam/isteamnetworkingsockets.h>
#include <steam/isteamnetworkingutils.h>

namespace Lumina
{
    namespace SteamNetTransportInternal
    {
        // A sequenced send carries its number in front, so the receiver can drop one that arrives after a newer one.
        constexpr SIZE_T kSequenceBytes = 2;
        constexpr int32 kMessagesPerReceive = 256;

        bool IsNewer(uint16 Sequence, uint16 Last)
        {
            return static_cast<int16>(Sequence - Last) > 0;
        }

        // Only the application range carries a code this netcode wrote, the rest are Steam's own.
        uint32 FromEndReason(int32 EndReason)
        {
            const bool bOurs = EndReason > k_ESteamNetConnectionEnd_App_Min && EndReason <= k_ESteamNetConnectionEnd_App_Max;
            return bOurs ? static_cast<uint32>(EndReason - k_ESteamNetConnectionEnd_App_Min) : 0u;
        }

        int32 ToEndReason(uint32 Reason)
        {
            return k_ESteamNetConnectionEnd_App_Min + static_cast<int32>(Reason < 999 ? Reason : 999);
        }
    }

    FSteamNetTransport::FSteamNetTransport(FSteamPlatform& InPlatform, ISteamNetworkingSockets* InSockets, int32 InVirtualPort, uint16 InGamePort)
        : Platform(&InPlatform)
        , Sockets(InSockets)
        , VirtualPort(InVirtualPort)
        , GamePort(InGamePort)
    {
        PollGroup = Sockets->CreatePollGroup();
        Platform->AddTransport(this);
    }

    FSteamNetTransport::~FSteamNetTransport()
    {
        Detach();
    }

    void FSteamNetTransport::Detach()
    {
        if (Platform != nullptr)
        {
            Platform->RemoveTransport(this);
            Platform = nullptr;
        }
        if (Sockets == nullptr)
        {
            return;
        }
        // Lingering lets what is already queued, a goodbye included, still reach each peer.
        for (const auto& [Handle, Peer] : Peers)
        {
            Sockets->CloseConnection(Peer.Socket, k_ESteamNetConnectionEnd_App_Generic, "Shutting down", true);
        }
        Peers.Reset();
        HandleBySocket.Reset();
        if (ListenSocket != k_HSteamListenSocket_Invalid)
        {
            Sockets->CloseListenSocket(ListenSocket);
            ListenSocket = k_HSteamListenSocket_Invalid;
        }
        Sockets->DestroyPollGroup(PollGroup);
        Sockets = nullptr;
    }

    bool FSteamNetTransport::StartServer(const FListenParams& Params)
    {
        if (Sockets == nullptr || ListenSocket != k_HSteamListenSocket_Invalid)
        {
            return false;
        }
        ChannelCount   = static_cast<uint8>(Math::Clamp<int32>(Params.ChannelCount, 1, kMaxChannels));
        MaxConnections = Params.MaxConnections;

        if (GamePort != 0)
        {
            SteamNetworkingIPAddr Address;
            Address.Clear();
            Address.m_port = GamePort;
            ListenSocket = Sockets->CreateListenSocketIP(Address, 0, nullptr);
        }
        else
        {
            ListenSocket = Sockets->CreateListenSocketP2P(VirtualPort, 0, nullptr);
        }

        if (ListenSocket == k_HSteamListenSocket_Invalid)
        {
            LOG_ERROR("[Steam] Could not listen on {} {}.", GamePort != 0 ? "UDP port" : "virtual port", GamePort != 0 ? GamePort : VirtualPort);
            return false;
        }
        bIsServer = true;
        if (GamePort != 0)
        {
            LOG_DISPLAY("[Steam] Game server listening on UDP port {}.", GamePort);
        }
        else
        {
            LOG_DISPLAY("[Steam] Players can join by SteamID on virtual port {}.", VirtualPort);
            Platform->RefreshPresence();
        }
        return true;
    }

    FConnectionHandle FSteamNetTransport::ConnectToServer(const FConnectParams& Params)
    {
        if (Sockets == nullptr || ListenSocket != k_HSteamListenSocket_Invalid || !Peers.IsEmpty())
        {
            LOG_ERROR("[Steam] A transport dials one host, and only before it listens.");
            return FConnectionHandle::Invalid();
        }
        ChannelCount = static_cast<uint8>(Math::Clamp<int32>(Params.ChannelCount, 1, kMaxChannels));

        const FStringView Target = Steam::StripScheme(Params.Address.Host);
        DialTarget = FString(Target.GetData(), Target.Len());
        DialPort   = Params.Address.Port;
        if (const uint64 SteamId = Steam::ParseSteamId(Target))
        {
            DialedAddress = Steam::MakeAddress(SteamId);
        }
        else
        {
            SteamNetworkingIPAddr Address;
            if (!Address.ParseString(*DialTarget))
            {
                LOG_ERROR("[Steam] '{}' is neither a SteamID nor an IP address.", Params.Address.Host);
                return FConnectionHandle::Invalid();
            }
            if (Address.m_port == 0)
            {
                Address.m_port = DialPort;
            }
            char Text[SteamNetworkingIPAddr::k_cchMaxString] = {};
            Address.ToString(Text, sizeof(Text), true);
            DialedAddress = Format("steam:{}", static_cast<const char*>(Text));
        }

        bIsServer  = false;
        DialHandle = AddPeer(k_HSteamNetConnection_Invalid);
        const FConnectionHandle Handle{ DialHandle };
        TryDial();
        return Handle;
    }

    void FSteamNetTransport::TryDial()
    {
        FPeer* Peer = DialHandle != 0 ? Peers.Find(DialHandle) : nullptr;
        if (Peer == nullptr)
        {
            DialHandle = 0;
            return;
        }
        const ESteamNetworkingAvailability Auth = Sockets->GetAuthenticationStatus(nullptr);
        // A dial made before Steam holds its certificate authorities fails the handshake, so it waits for them.
        const bool bAuthFailed = Auth == k_ESteamNetworkingAvailability_Failed || Auth == k_ESteamNetworkingAvailability_CannotTry;
        if (Auth != k_ESteamNetworkingAvailability_Current && !bAuthFailed)
        {
            return;
        }

        HSteamNetConnection Socket = k_HSteamNetConnection_Invalid;
        if (!bAuthFailed)
        {
            if (const uint64 SteamId = Steam::ParseSteamId(DialTarget))
            {
                SteamNetworkingIdentity Identity;
                Identity.SetSteamID64(SteamId);
                Socket = Sockets->ConnectP2P(Identity, VirtualPort, 0, nullptr);
            }
            else
            {
                SteamNetworkingIPAddr Address;
                Address.ParseString(*DialTarget);
                if (Address.m_port == 0)
                {
                    Address.m_port = DialPort;
                }
                Socket = Sockets->ConnectByIPAddress(Address, 0, nullptr);
            }
        }

        const uint32 Handle = DialHandle;
        DialHandle = 0;
        if (Socket == k_HSteamNetConnection_Invalid)
        {
            LOG_ERROR("[Steam] Could not dial {}{}.", DialedAddress, bAuthFailed ? ", Steam could not authenticate this player" : "");
            FNetworkEvent& Event = PendingEvents.EmplaceGetRef();
            Event.Type       = ENetworkEventType::Disconnected;
            Event.Connection = FConnectionHandle{ Handle };
            Peers.Remove(Handle);
            return;
        }
        Peer->Socket = Socket;
        HandleBySocket.Emplace(Socket, Handle);
        ConfigureSocket(Socket);
    }

    void FSteamNetTransport::ConfigureSocket(uint32 Socket)
    {
        Sockets->SetConnectionPollGroup(Socket, PollGroup);
        // The upper half of the lanes carries the sequenced sends, so the receiver knows which messages lead with a number.
        Sockets->ConfigureConnectionLanes(Socket, ChannelCount * 2, nullptr, nullptr);
    }

    uint32 FSteamNetTransport::AddPeer(uint32 Socket)
    {
        const uint32 Handle = NextHandle;
        NextHandle = NextHandle == UINT32_MAX ? 1 : NextHandle + 1;
        FPeer Peer;
        Peer.Socket = Socket;
        Peers.Emplace(Handle, Peer);
        if (Socket != k_HSteamNetConnection_Invalid)
        {
            HandleBySocket.Emplace(Socket, Handle);
        }
        return Handle;
    }

    void FSteamNetTransport::MarkConnected(uint32 Handle, FPeer& Peer)
    {
        if (Peer.bConnected)
        {
            return;
        }
        Peer.bConnected = true;
        FNetworkEvent& Event = PendingEvents.EmplaceGetRef();
        Event.Type       = ENetworkEventType::Connected;
        Event.Connection = FConnectionHandle{ Handle };
    }

    void FSteamNetTransport::ClosePeer(uint32 Handle, bool bLinger, int32 Reason)
    {
        const FPeer* Peer = Peers.Find(Handle);
        if (Peer == nullptr)
        {
            return;
        }
        if (Peer->Socket != k_HSteamNetConnection_Invalid)
        {
            Sockets->CloseConnection(Peer->Socket, Reason, nullptr, bLinger);
            HandleBySocket.Remove(Peer->Socket);
        }
        DialHandle = DialHandle == Handle ? 0 : DialHandle;
        Peers.Remove(Handle);
    }

    bool FSteamNetTransport::OnConnectionStatusChanged(const SteamNetConnectionStatusChangedCallback_t& Change)
    {
        const uint32 Socket = Change.m_hConn;
        const uint32* Known = HandleBySocket.Find(Socket);
        const bool bOnListenSocket = ListenSocket != k_HSteamListenSocket_Invalid && Change.m_info.m_hListenSocket == ListenSocket;
        if (Sockets == nullptr || (Known == nullptr && !bOnListenSocket))
        {
            return false;
        }

        switch (Change.m_info.m_eState)
        {
            case k_ESteamNetworkingConnectionState_Connecting:
            {
                if (Known != nullptr)
                {
                    break;
                }
                if (static_cast<uint32>(Peers.Num()) >= MaxConnections)
                {
                    Sockets->CloseConnection(Socket, k_ESteamNetConnectionEnd_App_Generic, "Server full", false);
                    LOG_WARN("[Steam] Turned away {}, the server is full.", Change.m_info.m_szConnectionDescription);
                    break;
                }
                if (Sockets->AcceptConnection(Socket) != k_EResultOK)
                {
                    Sockets->CloseConnection(Socket, k_ESteamNetConnectionEnd_App_Generic, nullptr, false);
                    break;
                }
                ConfigureSocket(Socket);
                AddPeer(Socket);
                break;
            }
            case k_ESteamNetworkingConnectionState_Connected:
            {
                if (Known != nullptr)
                {
                    const uint32 Handle = *Known;
                    MarkConnected(Handle, *Peers.Find(Handle));
                }
                break;
            }
            case k_ESteamNetworkingConnectionState_ClosedByPeer:
            case k_ESteamNetworkingConnectionState_ProblemDetectedLocally:
            {
                LOG_DISPLAY("[Steam] {} closed, {} ({}).", Change.m_info.m_szConnectionDescription, Change.m_info.m_szEndDebug, Change.m_info.m_eEndReason);
                if (Known == nullptr)
                {
                    Sockets->CloseConnection(Socket, 0, nullptr, false);
                    break;
                }
                const uint32 Handle = *Known;
                // As with ENet, a client hears of a dial that failed while a server only hears of players that made it in.
                if (Peers.Find(Handle)->bConnected || !bIsServer)
                {
                    FNetworkEvent& Event = PendingEvents.EmplaceGetRef();
                    Event.Type       = ENetworkEventType::Disconnected;
                    Event.Connection = FConnectionHandle{ Handle };
                    Event.Reason     = SteamNetTransportInternal::FromEndReason(Change.m_info.m_eEndReason);
                }
                ClosePeer(Handle, false, 0);
                break;
            }
            default:
                break;
        }
        return true;
    }

    void FSteamNetTransport::Disconnect(FConnectionHandle Connection, uint32 Reason, bool bForce)
    {
        if (Sockets == nullptr || Peers.Find(Connection.Value) == nullptr)
        {
            return;
        }
        // Steam closes at once and never reports it, so the event ENet would raise for a graceful close is raised here.
        if (!bForce)
        {
            FNetworkEvent& Event = PendingEvents.EmplaceGetRef();
            Event.Type       = ENetworkEventType::Disconnected;
            Event.Connection = Connection;
        }
        ClosePeer(Connection.Value, !bForce, SteamNetTransportInternal::ToEndReason(Reason));
    }

    bool FSteamNetTransport::SendTo(FPeer& Peer, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode)
    {
        using namespace SteamNetTransportInternal;

        const bool bSequenced = Mode == ESendMode::UnreliableSequenced;
        const SIZE_T Total = Size + (bSequenced ? kSequenceBytes : 0);
        if (Channel >= ChannelCount || Total > static_cast<SIZE_T>(k_cbMaxSteamNetworkingSocketsMessageSizeSend))
        {
            LOG_ERROR("[Steam] Refused a {} byte send on channel {}.", Size, Channel);
            return false;
        }

        SteamNetworkingMessage_t* Message = SteamNetworkingUtils()->AllocateMessage(static_cast<int>(Total));
        uint8* Out = static_cast<uint8*>(Message->m_pData);
        if (bSequenced)
        {
            const uint16 Sequence = ++Peer.NextSendSequence[Channel];
            Out[0] = static_cast<uint8>(Sequence);
            Out[1] = static_cast<uint8>(Sequence >> 8);
            Out += kSequenceBytes;
        }
        Memory::Memcpy(Out, Data, Size);
        Message->m_conn    = Peer.Socket;
        Message->m_nFlags  = Mode == ESendMode::Reliable ? k_nSteamNetworkingSend_Reliable : k_nSteamNetworkingSend_Unreliable;
        Message->m_idxLane = static_cast<uint16>(bSequenced ? Channel + ChannelCount : Channel);

        int64 Result = 0;
        Sockets->SendMessages(1, &Message, &Result);
        if (Result < 0)
        {
            return false;
        }
        Stats.TotalSentBytes += Total;
        ++Stats.TotalSentPackets;
        Peer.SentBytes += Total;
        ++Peer.PacketsSent;
        return true;
    }

    bool FSteamNetTransport::Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode)
    {
        FPeer* Peer = Peers.Find(Connection.Value);
        return Sockets != nullptr && Peer != nullptr && SendTo(*Peer, Data, Size, Channel, Mode);
    }

    void FSteamNetTransport::Broadcast(const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode)
    {
        if (Sockets == nullptr)
        {
            return;
        }
        for (auto& [Handle, Peer] : Peers)
        {
            if (Peer.bConnected)
            {
                SendTo(Peer, Data, Size, Channel, Mode);
            }
        }
    }

    void FSteamNetTransport::Flush()
    {
        if (Sockets == nullptr)
        {
            return;
        }
        for (const auto& [Handle, Peer] : Peers)
        {
            Sockets->FlushMessagesOnConnection(Peer.Socket);
        }
    }

    void FSteamNetTransport::Service(TVector<FNetworkEvent>& OutEvents)
    {
        using namespace SteamNetTransportInternal;

        if (Sockets == nullptr)
        {
            return;
        }
        TryDial();
        Flush();

        SteamNetworkingMessage_t* Messages[kMessagesPerReceive];
        int32 Count = kMessagesPerReceive;
        while (Count == kMessagesPerReceive)
        {
            Count = Sockets->ReceiveMessagesOnPollGroup(PollGroup, Messages, kMessagesPerReceive);
            for (int32 Index = 0; Index < Count; ++Index)
            {
                SteamNetworkingMessage_t* Message = Messages[Index];
                const uint32* Handle = HandleBySocket.Find(Message->m_conn);
                FPeer* Peer = Handle != nullptr ? Peers.Find(*Handle) : nullptr;

                const uint8* Data = static_cast<const uint8*>(Message->m_pData);
                SIZE_T Size = static_cast<SIZE_T>(Message->m_cbSize);
                const bool bSequenced = Message->m_idxLane >= ChannelCount;
                const uint8 Channel = static_cast<uint8>(bSequenced ? Message->m_idxLane - ChannelCount : Message->m_idxLane);
                bool bKeep = Peer != nullptr && Channel < ChannelCount && (!bSequenced || Size >= kSequenceBytes);
                if (bKeep && bSequenced)
                {
                    const uint16 Sequence = static_cast<uint16>(Data[0] | (Data[1] << 8));
                    bKeep = !Peer->bReceivedSequence[Channel] || IsNewer(Sequence, Peer->LastReceivedSequence[Channel]);
                    Peer->bReceivedSequence[Channel]    = true;
                    Peer->LastReceivedSequence[Channel] = bKeep ? Sequence : Peer->LastReceivedSequence[Channel];
                    Data += kSequenceBytes;
                    Size -= kSequenceBytes;
                }
                if (bKeep)
                {
                    // Steam can hand over a message before the callback saying the connection is up, and the netcode wants that first.
                    MarkConnected(*Handle, *Peer);
                    FNetworkEvent& Event = PendingEvents.EmplaceGetRef();
                    Event.Type       = ENetworkEventType::Data;
                    Event.Connection = FConnectionHandle{ *Handle };
                    Event.Channel    = Channel;
                    Event.Data.Append(Data, Data + Size);

                    Stats.TotalReceivedBytes += static_cast<uint64>(Message->m_cbSize);
                    ++Stats.TotalReceivedPackets;
                    Peer->ReceivedBytes += static_cast<uint64>(Message->m_cbSize);
                }
                Message->Release();
            }
        }

        for (FNetworkEvent& Event : PendingEvents)
        {
            OutEvents.Add(Move(Event));
        }
        PendingEvents.Reset();
    }

    EConnectionState FSteamNetTransport::GetConnectionState(FConnectionHandle Connection) const
    {
        const FPeer* Peer = Peers.Find(Connection.Value);
        if (Peer == nullptr)
        {
            return EConnectionState::Disconnected;
        }
        return Peer->bConnected ? EConnectionState::Connected : EConnectionState::Connecting;
    }

    uint32 FSteamNetTransport::GetReliableBacklogBytes(FConnectionHandle Connection) const
    {
        const FPeer* Peer = Peers.Find(Connection.Value);
        SteamNetConnectionRealTimeStatus_t Status;
        if (Sockets == nullptr || Peer == nullptr || Sockets->GetConnectionRealTimeStatus(Peer->Socket, &Status, 0, nullptr) != k_EResultOK)
        {
            return 0;
        }
        return static_cast<uint32>(Status.m_cbPendingReliable + Status.m_cbSentUnackedReliable);
    }

    FString FSteamNetTransport::GetRemoteAddress(FConnectionHandle Connection) const
    {
        const FPeer* Peer = Peers.Find(Connection.Value);
        SteamNetConnectionInfo_t Info;
        if (Sockets == nullptr || Peer == nullptr || !Sockets->GetConnectionInfo(Peer->Socket, &Info))
        {
            return {};
        }
        if (!bIsServer)
        {
            return DialedAddress;
        }
        if (const uint64 SteamId = Info.m_identityRemote.GetSteamID64())
        {
            return Steam::MakeAddress(SteamId);
        }
        char Text[SteamNetworkingIPAddr::k_cchMaxString] = {};
        Info.m_addrRemote.ToString(Text, sizeof(Text), true);
        return Format("steam:{}", static_cast<const char*>(Text));
    }

    void FSteamNetTransport::GetConnectionStats(TVector<FConnectionStats>& OutStats) const
    {
        OutStats.Reset();
        if (Sockets == nullptr)
        {
            return;
        }
        for (const auto& [Handle, Peer] : Peers)
        {
            SteamNetConnectionRealTimeStatus_t Status;
            if (Sockets->GetConnectionRealTimeStatus(Peer.Socket, &Status, 0, nullptr) != k_EResultOK)
            {
                continue;
            }
            FConnectionStats& Out = OutStats.EmplaceGetRef();
            Out.ConnectionId    = Handle;
            Out.State           = Peer.bConnected ? EConnectionState::Connected : EConnectionState::Connecting;
            Out.RoundTripTimeMs = static_cast<uint32>(Status.m_nPing > 0 ? Status.m_nPing : 0);
            Out.PacketLoss      = Status.m_flConnectionQualityLocal >= 0.0f ? 1.0f - Status.m_flConnectionQualityLocal : 0.0f;
            Out.SentBytes       = Peer.SentBytes;
            Out.ReceivedBytes   = Peer.ReceivedBytes;
            Out.PacketsSent     = Peer.PacketsSent;
        }
    }
}
