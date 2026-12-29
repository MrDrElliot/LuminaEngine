#include "RuntimePCH.h"
#include "Net/NetLanSessions.h"

#include <enet/enet.h>
#include "Config/NetworkSettings.h"
#include "Core/Engine/Engine.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Platform/Time/PlatformTime.h"

namespace Lumina
{
    namespace NetLanInternal
    {
        // Spells LMNS, so stray traffic on the discovery port is dropped at the first field.
        constexpr uint32 Magic = 0x4C4D4E53;
        constexpr uint8  KindQuery  = 1;
        constexpr uint8  KindAnswer = 2;

        constexpr double SearchSeconds = 1.0;
        // The second query, halfway through, covers a first one the network dropped.
        constexpr int32  QueriesPerSearch = 2;
        constexpr int32  MaxTextBytes = 512;
        constexpr int32  MaxDatagramBytes = 2048;
        // A flood on the discovery port costs a frame at most this many reads.
        constexpr int32  MaxDatagramsPerTick = 64;

        // Only the same game on the same build answers, so two projects on one network never list each other.
        uint32 MakeGameKey()
        {
            const FStringView Project = Global::GEngine->GetProjectName();
            return Hash::GetHash32(Project.GetData(), static_cast<size_t>(Project.Len()), FNetSchema::Build(Net::WireFormat).GetHash());
        }

        uint16 DiscoveryPort()
        {
            return static_cast<uint16>(GetDefault<CNetworkSettings>()->DiscoveryPort);
        }

        // Answers stay on the local network, so a forged sender cannot turn a server's listing on a stranger.
        bool IsLocal(const ENetAddress& Address)
        {
            const uint32 Host = ENET_NET_TO_HOST_32(Address.host);
            return (Host >> 24) == 10 || (Host >> 24) == 127 || (Host >> 20) == 0xAC1 || (Host >> 16) == 0xC0A8 || (Host >> 16) == 0xA9FE;
        }

        void WriteText(FNetArchive& Ar, const FString& Text)
        {
            uint16 Length = static_cast<uint16>(Math::Min<int32>(Text.Len(), MaxTextBytes));
            Ar << Length;
            if (Length > 0)
            {
                Ar.Serialize(const_cast<char*>(Text.GetData()), Length);
            }
        }

        FString ReadText(FNetArchive& Ar)
        {
            uint16 Length = 0;
            Ar << Length;
            FString Text;
            if (Ar.HasError() || Length > MaxTextBytes)
            {
                Ar.SetHasError(true);
                return Text;
            }
            if (Length > 0)
            {
                Text.SetLen(Length);
                Ar.Serialize(Text.GetData(), Length);
            }
            return Text;
        }

        void Send(uint64 Socket, const ENetAddress& To, const TVector<uint8>& Bytes)
        {
            ENetBuffer Buffer;
            Buffer.data       = const_cast<uint8*>(Bytes.GetData());
            Buffer.dataLength = static_cast<size_t>(Bytes.Num());
            enet_socket_send(static_cast<ENetSocket>(Socket), &To, &Buffer, 1);
        }

        int32 Receive(uint64 Socket, ENetAddress& From, uint8* Datagram)
        {
            ENetBuffer Buffer;
            Buffer.data       = Datagram;
            Buffer.dataLength = MaxDatagramBytes;
            return enet_socket_receive(static_cast<ENetSocket>(Socket), &From, &Buffer, 1);
        }
    }

    FNetLanSessions::~FNetLanSessions()
    {
        CloseSocket(ListenSocket);
        CloseSocket(SearchSocket);
    }

    FNetLanSessions::FSocket FNetLanSessions::OpenSocket(uint16 Port, bool bBroadcast)
    {
        const ENetSocket Socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
        if (Socket == ENET_SOCKET_NULL)
        {
            return NoSocket;
        }
        enet_socket_set_option(Socket, ENET_SOCKOPT_NONBLOCK, 1);
        // Several hosts on one machine share the discovery port, and each hears a broadcast query.
        enet_socket_set_option(Socket, ENET_SOCKOPT_REUSEADDR, 1);
        enet_socket_set_option(Socket, ENET_SOCKOPT_BROADCAST, bBroadcast ? 1 : 0);

        ENetAddress Address;
        Address.host = ENET_HOST_ANY;
        Address.port = Port;
        if (enet_socket_bind(Socket, &Address) != 0)
        {
            enet_socket_destroy(Socket);
            return NoSocket;
        }
        return static_cast<FSocket>(Socket);
    }

    void FNetLanSessions::CloseSocket(FSocket& Socket)
    {
        if (Socket != NoSocket)
        {
            enet_socket_destroy(static_cast<ENetSocket>(Socket));
            Socket = NoSocket;
        }
    }

    void FNetLanSessions::Publish(const SNetSessionSettings& Settings, const SNetSessionInfo& Session, uint16 HostPort)
    {
        Listed     = Session;
        ListedPort = HostPort;
        Listing    = ENetSessionListing::Listed;

        // The network has nothing to dial until a game is up, and only a public session answers strangers.
        if (HostPort == 0 || Settings.Visibility != ENetSessionVisibility::Public)
        {
            CloseSocket(ListenSocket);
            return;
        }
        if (ListenSocket != NoSocket)
        {
            return;
        }
        GameKey      = NetLanInternal::MakeGameKey();
        ListenSocket = OpenSocket(NetLanInternal::DiscoveryPort(), false);
        if (ListenSocket == NoSocket)
        {
            Listing = ENetSessionListing::Failed;
            LOG_WARN("[Net] Could not open discovery port {}, so this session is not listed on the local network.", NetLanInternal::DiscoveryPort());
        }
    }

    void FNetLanSessions::Unpublish()
    {
        CloseSocket(ListenSocket);
        Listing = ENetSessionListing::None;
    }

    bool FNetLanSessions::StartSearch()
    {
        if (IsSearching())
        {
            return false;
        }
        SearchSocket = OpenSocket(0, true);
        if (SearchSocket == NoSocket)
        {
            LOG_WARN("[Net] Could not open a socket to search the local network.");
            return false;
        }
        GameKey = NetLanInternal::MakeGameKey();
        Found.Reset();
        SearchStarted = PlatformTime::Seconds();
        // Tells this search's answers from a slow answer to the one before.
        QueryNonce    = QueryNonce * 1664525u + 1013904223u + static_cast<uint32>(SearchStarted * 1000.0);
        QueriesSent   = 0;
        SendQuery();
        return true;
    }

    void FNetLanSessions::AppendFound(TVector<SNetSessionInfo>& OutSessions) const
    {
        for (const SNetSessionInfo& Session : Found)
        {
            OutSessions.Add(Session);
        }
    }

    void FNetLanSessions::Tick()
    {
        if (ListenSocket != NoSocket)
        {
            AnswerQueries();
        }
        if (SearchSocket == NoSocket)
        {
            return;
        }
        CollectAnswers();
        const double Elapsed = PlatformTime::Seconds() - SearchStarted;
        if (QueriesSent < NetLanInternal::QueriesPerSearch && Elapsed >= NetLanInternal::SearchSeconds * 0.5)
        {
            SendQuery();
        }
        if (Elapsed >= NetLanInternal::SearchSeconds)
        {
            CloseSocket(SearchSocket);
            LOG_INFO("[Net] Found {} sessions on the local network.", Found.Num());
        }
    }

    void FNetLanSessions::AnswerQueries()
    {
        using namespace NetLanInternal;
        uint8 Datagram[MaxDatagramBytes];
        for (int32 Read = 0; Read < MaxDatagramsPerTick; ++Read)
        {
            ENetAddress From;
            const int32 Received = Receive(ListenSocket, From, Datagram);
            if (Received <= 0)
            {
                return;
            }
            if (!IsLocal(From))
            {
                continue;
            }
            FNetArchive Reader(Datagram, static_cast<SIZE_T>(Received));
            uint32 InMagic = 0;
            uint8  Kind    = 0;
            uint32 Nonce   = 0;
            uint32 Game    = 0;
            Reader << InMagic;
            Reader << Kind;
            Reader << Nonce;
            Reader << Game;
            if (Reader.HasError() || InMagic != Magic || Kind != KindQuery || Game != GameKey)
            {
                continue;
            }

            Scratch.Reset();
            FNetArchive Writer(Scratch);
            uint32 OutMagic      = Magic;
            uint8  OutKind       = KindAnswer;
            uint16 Port          = ListedPort;
            uint16 Players       = static_cast<uint16>(Listed.Players);
            uint16 MaxPlayers    = static_cast<uint16>(Listed.MaxPlayers);
            uint8  NeedsPassword = Listed.bNeedsPassword ? 1 : 0;
            Writer << OutMagic;
            Writer << OutKind;
            Writer << Nonce;
            Writer << Port;
            Writer << Players;
            Writer << MaxPlayers;
            Writer << NeedsPassword;
            WriteText(Writer, Listed.Id);
            WriteText(Writer, Listed.Name);
            WriteText(Writer, Listed.Map);
            WriteText(Writer, Listed.Data);
            Send(ListenSocket, From, Scratch);
        }
    }

    void FNetLanSessions::SendQuery()
    {
        using namespace NetLanInternal;
        Scratch.Reset();
        FNetArchive Writer(Scratch);
        uint32 OutMagic = Magic;
        uint8  Kind     = KindQuery;
        uint32 Nonce    = QueryNonce + static_cast<uint32>(QueriesSent);
        Writer << OutMagic;
        Writer << Kind;
        Writer << Nonce;
        Writer << GameKey;

        ENetAddress To;
        To.host = ENET_HOST_BROADCAST;
        To.port = DiscoveryPort();
        Send(SearchSocket, To, Scratch);

        // A host on this machine may sit behind an adapter that does not loop a broadcast back.
        enet_address_set_host_ip(&To, "127.0.0.1");
        Send(SearchSocket, To, Scratch);

        QuerySent = PlatformTime::Seconds();
        ++QueriesSent;
    }

    void FNetLanSessions::CollectAnswers()
    {
        using namespace NetLanInternal;
        uint8 Datagram[MaxDatagramBytes];
        for (int32 Read = 0; Read < MaxDatagramsPerTick; ++Read)
        {
            ENetAddress From;
            const int32 Received = Receive(SearchSocket, From, Datagram);
            if (Received <= 0)
            {
                return;
            }
            FNetArchive Reader(Datagram, static_cast<SIZE_T>(Received));
            uint32 InMagic       = 0;
            uint8  Kind          = 0;
            uint32 Nonce         = 0;
            uint16 Port          = 0;
            uint16 Players       = 0;
            uint16 MaxPlayers    = 0;
            uint8  NeedsPassword = 0;
            Reader << InMagic;
            Reader << Kind;
            Reader << Nonce;
            Reader << Port;
            Reader << Players;
            Reader << MaxPlayers;
            Reader << NeedsPassword;

            SNetSessionInfo Session;
            Session.Id   = ReadText(Reader);
            Session.Name = ReadText(Reader);
            Session.Map  = ReadText(Reader);
            Session.Data = ReadText(Reader);

            // Only the query sent last is timed, so an answer to the one before it is not a ping.
            const bool bCurrentQuery = Nonce == QueryNonce + static_cast<uint32>(QueriesSent - 1);
            const bool bThisSearch   = Nonce - QueryNonce < static_cast<uint32>(QueriesSent);
            if (Reader.HasError() || InMagic != Magic || Kind != KindAnswer || !bThisSearch || Session.Id.IsEmpty())
            {
                continue;
            }

            char Ip[64] = {};
            enet_address_get_host_ip(&From, Ip, sizeof(Ip));
            Session.Service        = GetName();
            Session.Address        = Format("{}:{}", Ip, Port);
            Session.Players        = Players;
            Session.MaxPlayers     = MaxPlayers;
            Session.bNeedsPassword = NeedsPassword != 0;
            Session.Ping           = bCurrentQuery ? static_cast<int32>((PlatformTime::Seconds() - QuerySent) * 1000.0) : -1;

            // The loopback query and the broadcast both reach a host on this machine, which then answers twice.
            SNetSessionInfo* Known = nullptr;
            for (SNetSessionInfo& Other : Found)
            {
                if (Other.Id == Session.Id)
                {
                    Known = &Other;
                    break;
                }
            }
            if (Known == nullptr)
            {
                Found.Add(Move(Session));
            }
            else if (Known->Ping < 0)
            {
                Known->Ping = Session.Ping;
            }
        }
    }
}
