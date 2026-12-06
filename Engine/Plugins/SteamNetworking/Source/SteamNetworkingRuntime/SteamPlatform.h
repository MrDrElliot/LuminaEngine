#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Net/NetSessionService.h"
#include "Net/NetTransportProvider.h"

namespace Lumina
{
    class FSteamNetTransport;
    enum class ESteamLobbyType : uint8;

    namespace Steam
    {
        // What follows the steam scheme, or empty when Address is not a Steam address.
        FStringView StripScheme(FStringView Address);

        // A SteamID written as its 64-bit number, or 0 for anything else.
        uint64 ParseSteamId(FStringView Text);

        FString MakeAddress(uint64 SteamId);
    }

    // Steam for this process, signed in lazily on the first frame so the settings it reads are loaded by then. A session lists here as a lobby.
    class FSteamPlatform final : public INetTransportProvider, public INetSessionService
    {
    public:

        ~FSteamPlatform() override;

        // The one the SteamNetworking module registered, or null when the plugin is off.
        static FSteamPlatform* Find();

        FStringView GetName() const override { return "Steam"; }
        void Tick() override;
        bool HandlesAddress(FStringView Host) const override;
        TUniquePtr<INetworkTransport> CreateClientTransport(FStringView Host) override;
        TUniquePtr<INetworkTransport> CreateServerTransport(const FWorldContext& Context) override;

        void Publish(const SNetSessionSettings& Settings, const SNetSessionInfo& Session, uint16 HostPort) override;
        void Unpublish() override;
        ENetSessionListing GetListing() const override { return SessionListing; }
        bool StartSearch() override { return FindLobbies(); }
        bool IsSearching() const override { return IsFindingLobbies(); }
        void AppendFound(TVector<SNetSessionInfo>& OutSessions) const override;
        bool Join(const SNetSessionInfo& Session, FStringView Options, CWorld* World) override;
        void Leave() override;

        // Signed in to a running Steam client, which every call below except the server ones needs.
        bool IsClientReady();
        uint32 GetAppId() const { return AppId; }
        uint64 GetLocalSteamId();

        bool CreateLobby(ESteamLobbyType Type, int32 MaxMembers);
        bool JoinLobby(uint64 InLobbyId);
        void LeaveLobby();
        uint64 GetLobbyId() const { return LobbyId; }

        // Public lobbies of this project, filled in when the search Steam started returns.
        bool FindLobbies();
        bool IsFindingLobbies() const { return PendingLobbySearch != 0; }
        const TVector<uint64>& GetFoundLobbies() const { return FoundLobbies; }

        void AddTransport(FSteamNetTransport* Transport);
        void RemoveTransport(FSteamNetTransport* Transport);

        // Points friends and lobby members at where to join, called whenever hosting or the lobby changes.
        void RefreshPresence();

    private:

        bool LoadSteamLibrary();
        void ApplyAppId();
        void StartSharedServices();
        void InitializeClient();
        bool InitializeGameServer(const FWorldContext& Context);
        void PumpCallbacks(int32 Pipe, bool bGameServer);
        void OnCallback(int32 Id, const void* Data, uint64 Call, bool bFailed, bool bGameServer);
        bool IsLobbyOwner() const;
        bool IsHostingOverSteam() const;
        void OnLobbyEntered(uint64 InLobbyId, uint32 Response);
        void FollowLobbyHost(uint64 InLobbyId);
        void FollowConnectString(FStringView Connect);
        void FollowAddress(FStringView Address);
        void Dial(FStringView Host, uint16 Port);
        void WriteSessionToLobby();
        void ReadFoundSessions();

        void*                       SteamLibrary = nullptr;
        bool                        bClientAttempted = false;
        bool                        bClientReady = false;
        bool                        bServerAttempted = false;
        bool                        bServerReady = false;
        bool                        bSharedServicesStarted = false;
        uint32                      AppId = 0;
        uint64                      LobbyId = 0;
        uint64                      PendingLobbyCreate = 0;
        uint64                      PendingLobbySearch = 0;
        TVector<uint64>             FoundLobbies;

        // The session this player created, written into its lobby once Steam has made one.
        SNetSessionInfo             Session;
        ENetSessionListing          SessionListing = ENetSessionListing::None;
        ESteamLobbyType             SessionLobbyType{};
        uint16                      SessionPort = 0;
        bool                        bLobbyForSession = false;

        TVector<SNetSessionInfo>    FoundSessions;

        // Set while joining a session, whose host this player follows whatever Join Lobby Host says.
        FString                     JoinOptions;
        bool                        bFollowSessionHost = false;
        TVector<uint8>              CallResultScratch;
        TVector<FSteamNetTransport*> Transports;
    };
}
