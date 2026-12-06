#include "RuntimePCH.h"
#include "SteamPlatform.h"

#include "Config/NetworkSettings.h"
#include "Containers/StringFormat.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Core/Engine/EngineURL.h"
#include "Core/Object/ObjectCore.h"
#include "Log/Log.h"
#include "LuminaNetworkRuntime.h"
#include "Platform/Process/PlatformProcess.h"
#include "SteamNetTransport.h"
#include "SteamSettings.h"
#include "World/WorldContext.h"

#include "SteamSDK.h"
#include <steam/steam_api.h>
#include <steam/steam_gameserver.h>

namespace Lumina
{
    namespace SteamPlatformInternal
    {
        // Lobby data naming the project, so a search on the shared test app finds only this game's lobbies.
        constexpr const char* kProjectKey = "lumina_project";

        // The lobby data a session is written as.
        constexpr const char* kSessionId       = "lumina_id";
        constexpr const char* kSessionName     = "lumina_name";
        constexpr const char* kSessionMap      = "lumina_map";
        constexpr const char* kSessionData     = "lumina_data";
        constexpr const char* kSessionAddress  = "lumina_address";
        constexpr const char* kSessionPlayers  = "lumina_players";
        constexpr const char* kSessionPassword = "lumina_password";

        FString ProjectName()
        {
            const FStringView Name = Global::GEngine->GetProjectName();
            return FString(Name.GetData(), Name.Len());
        }

        FString ToString(FStringView View)
        {
            return FString(View.GetData(), View.Len());
        }

        // Steam reports why a dial or listen failed only here, never through the call that failed.
        void LogNetworkingMessage(ESteamNetworkingSocketsDebugOutputType Type, const char* Message)
        {
            if (Type <= k_ESteamNetworkingSocketsDebugOutputType_Error)
            {
                LOG_ERROR("[Steam] {}", Message);
            }
            else
            {
                LOG_WARN("[Steam] {}", Message);
            }
        }
    }

    namespace Steam
    {
        FStringView StripScheme(FStringView Address)
        {
            constexpr FStringView Scheme = "steam:";
            return Address.StartsWith(Scheme) ? Address.RightChop(Scheme.Len()) : FStringView();
        }

        uint64 ParseSteamId(FStringView Text)
        {
            // Every account, lobby and game server ID is at least 17 digits, so anything shorter is a port or a typo.
            if (Text.Len() < 17 || Text.Len() > 20)
            {
                return 0;
            }
            uint64 Value = 0;
            for (int32 Index = 0; Index < Text.Len(); ++Index)
            {
                const char Digit = Text.GetData()[Index];
                if (Digit < '0' || Digit > '9' || Value > (UINT64_MAX - static_cast<uint64>(Digit - '0')) / 10)
                {
                    return 0;
                }
                Value = Value * 10 + static_cast<uint64>(Digit - '0');
            }
            return Value;
        }

        FString MakeAddress(uint64 SteamId)
        {
            return Format("steam:{}", SteamId);
        }
    }

    FSteamPlatform::~FSteamPlatform()
    {
        while (!Transports.IsEmpty())
        {
            Transports.Last()->Detach();
        }
        if (bServerReady)
        {
            SteamGameServer()->SetAdvertiseServerActive(false);
            SteamGameServer()->LogOff();
            SteamGameServer_Shutdown();
        }
        if (bClientReady)
        {
            LeaveLobby();
            SteamFriends()->ClearRichPresence();
            SteamAPI_Shutdown();
        }
    }

    FSteamPlatform* FSteamPlatform::Find()
    {
        return static_cast<FSteamPlatform*>(FLuminaNetworkRuntime::Get().FindTransportProvider("Steam"));
    }

    bool FSteamPlatform::LoadSteamLibrary()
    {
        // The DLL is delay loaded, so without this check a missing one would fault on the first Steam call instead.
        if (SteamLibrary == nullptr)
        {
            SteamLibrary = Platform::GetDLLHandle(TEXT("steam_api64.dll"));
            if (SteamLibrary == nullptr)
            {
                LOG_ERROR("[Steam] steam_api64.dll did not load, so Steam stays off.");
            }
        }
        return SteamLibrary != nullptr;
    }

    void FSteamPlatform::ApplyAppId()
    {
        if (AppId != 0)
        {
            return;
        }
        AppId = static_cast<uint32>(GetDefault<CSteamSettings>()->AppId);
        if (TOptional<int> Override = Global::GCommandLine->GetInt("steamappid"))
        {
            AppId = static_cast<uint32>(Override.GetValue());
        }
        // Steam sets these when it launches the game, and a run started anywhere else gets them here so no steam_appid.txt is needed.
        if (Platform::GetEnvVariable("SteamAppId").IsEmpty())
        {
            Platform::SetEnvVariable("SteamAppId", Format("{}", AppId));
            Platform::SetEnvVariable("SteamGameId", Format("{}", AppId));
        }
    }

    void FSteamPlatform::StartSharedServices()
    {
        if (bSharedServicesStarted)
        {
            return;
        }
        bSharedServicesStarted = true;
        SteamAPI_ManualDispatch_Init();
        SteamNetworkingUtils()->SetDebugOutputFunction(k_ESteamNetworkingSocketsDebugOutputType_Warning, &SteamPlatformInternal::LogNetworkingMessage);
        SteamNetworkingUtils()->InitRelayNetworkAccess();
    }

    void FSteamPlatform::InitializeClient()
    {
        if (bClientAttempted)
        {
            return;
        }
        bClientAttempted = true;
        // A dedicated server has no player to sign in and logs on as a game server instead, while headless bots still dial as one.
        const bool bBots = Global::GCommandLine->Has("bots");
        if ((Global::GIsHeadless && !bBots) || !LoadSteamLibrary())
        {
            return;
        }

#if !USING(WITH_EDITOR)
        const CSteamSettings* Settings = GetDefault<CSteamSettings>();
        if (Settings->bRestartThroughSteam && SteamAPI_RestartAppIfNecessary(static_cast<uint32>(Settings->AppId)))
        {
            LOG_INFO("[Steam] Started outside Steam, so the game relaunches through it.");
            Global::GEngine->RequestExitGame();
            return;
        }
#endif

        ApplyAppId();
        SteamErrMsg Error = {};
        if (SteamAPI_InitEx(&Error) != k_ESteamAPIInitResult_OK)
        {
            LOG_WARN("[Steam] Not signed in ({}), so Steam addresses, lobbies and invites stay off until the game restarts with Steam running.", static_cast<const char*>(Error));
            return;
        }
        StartSharedServices();
        bClientReady = true;
        AppId = SteamUtils()->GetAppID();
        SteamNetworkingSockets()->InitAuthentication();
        LOG_INFO("[Steam] Signed in as {} ({}) for app {}.", SteamFriends()->GetPersonaName(), SteamUser()->GetSteamID().ConvertToUint64(), AppId);

        // A game Steam starts to accept a lobby invite is told which on its command line, and the engine follows a plain connect itself.
        if (TOptional<FFixedString> Lobby = Global::GCommandLine->Get("connect_lobby"); Lobby && !bBots)
        {
            JoinLobby(Steam::ParseSteamId(FStringView(*Lobby.GetValue(), Lobby.GetValue().Len())));
        }
    }

    bool FSteamPlatform::InitializeGameServer(const FWorldContext& Context)
    {
        using namespace SteamPlatformInternal;

        if (bServerAttempted)
        {
            return bServerReady;
        }
        bServerAttempted = true;
        if (!LoadSteamLibrary())
        {
            return false;
        }

        const CSteamSettings* Settings = GetDefault<CSteamSettings>();
        ApplyAppId();
        SteamErrMsg Error = {};
        const EServerMode Mode = Settings->bSecureServer ? eServerModeAuthenticationAndSecure : eServerModeAuthentication;
        if (SteamGameServer_InitEx(0, static_cast<uint16>(Settings->GamePort), static_cast<uint16>(Settings->QueryPort), Mode, *Settings->ServerVersion, &Error) != k_ESteamAPIInitResult_OK)
        {
            LOG_WARN("[Steam] The game server did not start ({}), so it takes players over its usual port only.", static_cast<const char*>(Error));
            return false;
        }
        StartSharedServices();
        bServerReady = true;
        SteamGameServerNetworkingSockets()->InitAuthentication();

        const FString Project = ProjectName();
        ISteamGameServer* Server = SteamGameServer();
        Server->SetProduct(*Format("{}", AppId));
        Server->SetGameDescription(*Project);
        Server->SetModDir(Settings->GameDir.IsEmpty() ? *Project : *Settings->GameDir);
        Server->SetDedicatedServer(true);
        Server->SetMaxPlayerCount(GetDefault<CNetworkSettings>()->MaxClients);
        Server->SetServerName(Settings->ServerName.IsEmpty() ? *Project : *Settings->ServerName);
        Server->SetMapName(*Context.MapPath);
        Server->LogOnAnonymous();
        Server->SetAdvertiseServerActive(Settings->bAdvertiseServer);
        LOG_INFO("[Steam] Game server for app {} logging on, game port {} and query port {}.", AppId, Settings->GamePort, Settings->QueryPort);
        return true;
    }

    bool FSteamPlatform::IsClientReady()
    {
        InitializeClient();
        return bClientReady;
    }

    uint64 FSteamPlatform::GetLocalSteamId()
    {
        return IsClientReady() ? SteamUser()->GetSteamID().ConvertToUint64() : 0;
    }

    void FSteamPlatform::Tick()
    {
        InitializeClient();
        if (bClientReady)
        {
            PumpCallbacks(SteamAPI_GetHSteamPipe(), false);
        }
        if (bServerReady)
        {
            PumpCallbacks(SteamGameServer_GetHSteamPipe(), true);
        }
    }

    void FSteamPlatform::PumpCallbacks(int32 Pipe, bool bGameServer)
    {
        SteamAPI_ManualDispatch_RunFrame(Pipe);
        CallbackMsg_t Message;
        while (SteamAPI_ManualDispatch_GetNextCallback(Pipe, &Message))
        {
            if (Message.m_iCallback != SteamAPICallCompleted_t::k_iCallback)
            {
                OnCallback(Message.m_iCallback, Message.m_pubParam, 0, false, bGameServer);
            }
            else
            {
                // Every async call completes here, and only the ones this platform started are fetched.
                const SteamAPICallCompleted_t& Completed = *reinterpret_cast<const SteamAPICallCompleted_t*>(Message.m_pubParam);
                if (Completed.m_hAsyncCall == PendingLobbyCreate || Completed.m_hAsyncCall == PendingLobbySearch)
                {
                    CallResultScratch.SetNum(static_cast<int32>(Completed.m_cubParam));
                    bool bFailed = false;
                    if (SteamAPI_ManualDispatch_GetAPICallResult(Pipe, Completed.m_hAsyncCall, CallResultScratch.GetData(), static_cast<int>(Completed.m_cubParam), Completed.m_iCallback, &bFailed))
                    {
                        OnCallback(Completed.m_iCallback, CallResultScratch.GetData(), Completed.m_hAsyncCall, bFailed, bGameServer);
                    }
                }
            }
            SteamAPI_ManualDispatch_FreeLastCallback(Pipe);
        }
    }

    void FSteamPlatform::OnCallback(int32 Id, const void* Data, uint64 Call, bool bFailed, bool bGameServer)
    {
        using namespace SteamPlatformInternal;

        // A call result also arrives as a plain callback for some types, so each is taken from one path only.
        const bool bCallResult = Call != 0;
        switch (Id)
        {
            case SteamNetConnectionStatusChangedCallback_t::k_iCallback:
            {
                const auto& Change = *static_cast<const SteamNetConnectionStatusChangedCallback_t*>(Data);
                for (FSteamNetTransport* Transport : Transports)
                {
                    if (Transport->OnConnectionStatusChanged(Change))
                    {
                        break;
                    }
                }
                break;
            }
            case LobbyCreated_t::k_iCallback:
            {
                if (!bCallResult)
                {
                    break;
                }
                PendingLobbyCreate = 0;
                const auto& Created = *static_cast<const LobbyCreated_t*>(Data);
                if (bFailed || Created.m_eResult != k_EResultOK)
                {
                    LOG_WARN("[Steam] Could not create a lobby ({}).", static_cast<int32>(Created.m_eResult));
                    if (bLobbyForSession)
                    {
                        bLobbyForSession = false;
                        SessionListing   = ENetSessionListing::Failed;
                    }
                    break;
                }
                SteamMatchmaking()->SetLobbyData(CSteamID(Created.m_ulSteamIDLobby), kProjectKey, *ProjectName());
                LOG_INFO("[Steam] Created lobby {}.", Created.m_ulSteamIDLobby);
                break;
            }
            case LobbyMatchList_t::k_iCallback:
            {
                if (!bCallResult)
                {
                    break;
                }
                PendingLobbySearch = 0;
                FoundLobbies.Reset();
                const uint32 Count = bFailed ? 0 : static_cast<const LobbyMatchList_t*>(Data)->m_nLobbiesMatching;
                for (uint32 Index = 0; Index < Count; ++Index)
                {
                    FoundLobbies.Add(SteamMatchmaking()->GetLobbyByIndex(static_cast<int>(Index)).ConvertToUint64());
                }
                ReadFoundSessions();
                LOG_INFO("[Steam] Found {} lobbies.", FoundLobbies.Num());
                break;
            }
            case LobbyEnter_t::k_iCallback:
            {
                const auto& Enter = *static_cast<const LobbyEnter_t*>(Data);
                OnLobbyEntered(Enter.m_ulSteamIDLobby, Enter.m_EChatRoomEnterResponse);
                break;
            }
            case LobbyGameCreated_t::k_iCallback:
            {
                const auto& Game = *static_cast<const LobbyGameCreated_t*>(Data);
                if (Game.m_ulSteamIDLobby == LobbyId && !IsLobbyOwner() && (bFollowSessionHost || GetDefault<CSteamSettings>()->bJoinLobbyHost))
                {
                    FollowLobbyHost(LobbyId);
                }
                break;
            }
            case GameLobbyJoinRequested_t::k_iCallback:
            {
                JoinLobby(static_cast<const GameLobbyJoinRequested_t*>(Data)->m_steamIDLobby.ConvertToUint64());
                break;
            }
            case GameRichPresenceJoinRequested_t::k_iCallback:
            {
                FollowConnectString(static_cast<const GameRichPresenceJoinRequested_t*>(Data)->m_rgchConnect);
                break;
            }
            case SteamNetAuthenticationStatus_t::k_iCallback:
            {
                const auto& Status = *static_cast<const SteamNetAuthenticationStatus_t*>(Data);
                if (Status.m_eAvail == k_ESteamNetworkingAvailability_Failed || Status.m_eAvail == k_ESteamNetworkingAvailability_CannotTry)
                {
                    LOG_WARN("[Steam] {} cannot authenticate connections, {}.", bGameServer ? "The game server" : "This player", Status.m_debugMsg);
                }
                break;
            }
            case SteamServersConnected_t::k_iCallback:
            {
                if (bGameServer)
                {
                    LOG_INFO("[Steam] Game server logged on as {}.", SteamGameServer()->GetSteamID().ConvertToUint64());
                }
                break;
            }
            case SteamServerConnectFailure_t::k_iCallback:
            {
                if (bGameServer)
                {
                    LOG_WARN("[Steam] Game server could not log on ({}).", static_cast<int32>(static_cast<const SteamServerConnectFailure_t*>(Data)->m_eResult));
                }
                break;
            }
            default:
                break;
        }
    }

    bool FSteamPlatform::IsLobbyOwner() const
    {
        return LobbyId != 0 && SteamMatchmaking()->GetLobbyOwner(CSteamID(LobbyId)) == SteamUser()->GetSteamID();
    }

    bool FSteamPlatform::IsHostingOverSteam() const
    {
        for (const FSteamNetTransport* Transport : Transports)
        {
            if (Transport->IsServer() && Transport->IsPeerToPeer())
            {
                return true;
            }
        }
        return false;
    }

    void FSteamPlatform::OnLobbyEntered(uint64 InLobbyId, uint32 Response)
    {
        if (Response != k_EChatRoomEnterResponseSuccess)
        {
            LOG_WARN("[Steam] Could not enter lobby {} ({}).", InLobbyId, Response);
            bFollowSessionHost = false;
            return;
        }
        LobbyId = InLobbyId;

        // A session taken down while Steam was still making its lobby has no use for the lobby.
        const bool bSessionLobby = bLobbyForSession;
        bLobbyForSession = false;
        if (bSessionLobby && SessionListing == ENetSessionListing::None)
        {
            LeaveLobby();
            return;
        }

        RefreshPresence();
        if (IsLobbyOwner())
        {
            LOG_INFO("[Steam] Hosting lobby {}.", LobbyId);
            if (bSessionLobby)
            {
                SessionListing = ENetSessionListing::Listed;
                WriteSessionToLobby();
            }
            return;
        }
        const CSteamID Owner = SteamMatchmaking()->GetLobbyOwner(CSteamID(LobbyId));
        LOG_INFO("[Steam] Joined lobby {} hosted by {}.", LobbyId, SteamFriends()->GetFriendPersonaName(Owner));
        if (bFollowSessionHost || GetDefault<CSteamSettings>()->bJoinLobbyHost)
        {
            FollowLobbyHost(LobbyId);
        }
    }

    void FSteamPlatform::Dial(FStringView Host, uint16 Port)
    {
        FURL URL;
        URL.Host = FString(Host.GetData(), Host.Len());
        URL.Port = Port;
        URL.ApplyOptions(JoinOptions);
        Global::GEngine->OpenLevel(URL);
    }

    void FSteamPlatform::FollowLobbyHost(uint64 InLobbyId)
    {
        uint32 Ip = 0;
        uint16 Port = 0;
        CSteamID Server;
        if (!SteamMatchmaking()->GetLobbyGameServer(CSteamID(InLobbyId), &Ip, &Port, &Server))
        {
            LOG_INFO("[Steam] Lobby {} has no game running yet, so this player follows once its host starts one.", InLobbyId);
            return;
        }
        if (Ip != 0)
        {
            Dial(Format("steam:{}.{}.{}.{}", (Ip >> 24) & 0xFF, (Ip >> 16) & 0xFF, (Ip >> 8) & 0xFF, Ip & 0xFF), Port);
        }
        else if (Server.IsValid())
        {
            Dial(Steam::MakeAddress(Server.ConvertToUint64()), 0);
        }
    }

    void FSteamPlatform::FollowConnectString(FStringView Connect)
    {
        // Steam hands over the connect value it was given, which this platform writes as +connect_lobby or +connect.
        constexpr FStringView LobbyToken = "+connect_lobby ";
        constexpr FStringView AddressToken = "+connect ";
        const int32 LobbyAt = Connect.Find(LobbyToken);
        if (LobbyAt != Constants::kIndexNone)
        {
            JoinLobby(Steam::ParseSteamId(Connect.RightChop(LobbyAt + LobbyToken.Len()).TrimStartAndEnd()));
            return;
        }
        const int32 AddressAt = Connect.Find(AddressToken);
        if (AddressAt != Constants::kIndexNone)
        {
            FollowAddress(Connect.RightChop(AddressAt + AddressToken.Len()).TrimStartAndEnd());
        }
    }

    void FSteamPlatform::FollowAddress(FStringView Address)
    {
        const FURL URL = FURL::Parse(Address);
        if (HandlesAddress(URL.Host))
        {
            Dial(URL.Host, URL.Port);
        }
    }

    void FSteamPlatform::RefreshPresence()
    {
        if (!bClientReady)
        {
            return;
        }
        // Friends see Join Game while there is somewhere to go, a lobby first and otherwise this player's own listen server.
        const bool bHosting = IsHostingOverSteam();
        if (LobbyId != 0)
        {
            SteamFriends()->SetRichPresence("connect", *Format("+connect_lobby {}", LobbyId));
            if (bHosting && IsLobbyOwner())
            {
                SteamMatchmaking()->SetLobbyGameServer(CSteamID(LobbyId), 0, 0, SteamUser()->GetSteamID());
            }
        }
        else if (bHosting)
        {
            SteamFriends()->SetRichPresence("connect", *Format("+connect {}", Steam::MakeAddress(SteamUser()->GetSteamID().ConvertToUint64())));
        }
        else
        {
            SteamFriends()->SetRichPresence("connect", nullptr);
        }
    }

    void FSteamPlatform::AddTransport(FSteamNetTransport* Transport)
    {
        Transports.Add(Transport);
    }

    void FSteamPlatform::RemoveTransport(FSteamNetTransport* Transport)
    {
        const bool bWasHosting = Transport->IsServer() && Transport->IsPeerToPeer();
        Transports.Remove(Transport);
        if (bWasHosting)
        {
            RefreshPresence();
        }
    }

    bool FSteamPlatform::CreateLobby(ESteamLobbyType Type, int32 MaxMembers)
    {
        if (!IsClientReady() || PendingLobbyCreate != 0)
        {
            return false;
        }
        LeaveLobby();
        const int32 Members = MaxMembers > 0 ? MaxMembers : GetDefault<CSteamSettings>()->MaxLobbyMembers;
        PendingLobbyCreate = SteamMatchmaking()->CreateLobby(static_cast<ELobbyType>(Type), Members);
        return PendingLobbyCreate != k_uAPICallInvalid;
    }

    bool FSteamPlatform::JoinLobby(uint64 InLobbyId)
    {
        if (!IsClientReady() || InLobbyId == 0)
        {
            return false;
        }
        if (InLobbyId != LobbyId)
        {
            LeaveLobby();
        }
        SteamMatchmaking()->JoinLobby(CSteamID(InLobbyId));
        return true;
    }

    void FSteamPlatform::LeaveLobby()
    {
        if (LobbyId == 0)
        {
            return;
        }
        SteamMatchmaking()->LeaveLobby(CSteamID(LobbyId));
        LOG_INFO("[Steam] Left lobby {}.", LobbyId);
        LobbyId = 0;
        RefreshPresence();
    }

    bool FSteamPlatform::FindLobbies()
    {
        if (!IsClientReady() || PendingLobbySearch != 0)
        {
            return false;
        }
        SteamMatchmaking()->AddRequestLobbyListStringFilter(SteamPlatformInternal::kProjectKey, *SteamPlatformInternal::ProjectName(), k_ELobbyComparisonEqual);
        PendingLobbySearch = SteamMatchmaking()->RequestLobbyList();
        return PendingLobbySearch != k_uAPICallInvalid;
    }

    void FSteamPlatform::Publish(const SNetSessionSettings& Settings, const SNetSessionInfo& InSession, uint16 HostPort)
    {
        Session     = InSession;
        SessionPort = HostPort;
        switch (Settings.Visibility)
        {
            case ENetSessionVisibility::Public:      SessionLobbyType = ESteamLobbyType::Public; break;
            case ENetSessionVisibility::FriendsOnly: SessionLobbyType = ESteamLobbyType::FriendsOnly; break;
            case ENetSessionVisibility::Private:     SessionLobbyType = ESteamLobbyType::Private; break;
        }

        if (!IsClientReady())
        {
            SessionListing = ENetSessionListing::Failed;
            return;
        }
        if (SessionListing == ENetSessionListing::Listed && IsLobbyOwner())
        {
            WriteSessionToLobby();
            return;
        }
        if (PendingLobbyCreate == 0)
        {
            bLobbyForSession = CreateLobby(SessionLobbyType, Session.MaxPlayers);
            SessionListing   = bLobbyForSession ? ENetSessionListing::Pending : ENetSessionListing::Failed;
        }
    }

    void FSteamPlatform::Unpublish()
    {
        if (SessionListing == ENetSessionListing::Listed)
        {
            LeaveLobby();
        }
        SessionListing = ENetSessionListing::None;
    }

    void FSteamPlatform::WriteSessionToLobby()
    {
        using namespace SteamPlatformInternal;
        const CSteamID Lobby(LobbyId);
        ISteamMatchmaking* Matchmaking = SteamMatchmaking();

        // Searchers are not members, so everything they see has to be lobby data, the address to dial included.
        const bool bGameUp = SessionPort != 0 && IsHostingOverSteam();
        const FString Address = bGameUp ? Steam::MakeAddress(SteamUser()->GetSteamID().ConvertToUint64()) : FString();
        Matchmaking->SetLobbyData(Lobby, kSessionId, *Session.Id);
        Matchmaking->SetLobbyData(Lobby, kSessionName, *Session.Name);
        Matchmaking->SetLobbyData(Lobby, kSessionMap, *Session.Map);
        Matchmaking->SetLobbyData(Lobby, kSessionData, *Session.Data);
        Matchmaking->SetLobbyData(Lobby, kSessionAddress, *Address);
        Matchmaking->SetLobbyData(Lobby, kSessionPlayers, *Format("{}", Session.Players));
        Matchmaking->SetLobbyData(Lobby, kSessionPassword, Session.bNeedsPassword ? "1" : "0");
        Matchmaking->SetLobbyMemberLimit(Lobby, Math::Max(Session.MaxPlayers, 1));
        Matchmaking->SetLobbyType(Lobby, static_cast<ELobbyType>(SessionLobbyType));
    }

    void FSteamPlatform::ReadFoundSessions()
    {
        using namespace SteamPlatformInternal;
        ISteamMatchmaking* Matchmaking = SteamMatchmaking();
        FoundSessions.Reset();
        for (const uint64 Found : FoundLobbies)
        {
            const CSteamID Lobby(Found);
            SNetSessionInfo& Info = FoundSessions[FoundSessions.Emplace()];
            Info.Id             = Matchmaking->GetLobbyData(Lobby, kSessionId);
            Info.Service        = GetName();
            Info.Name           = Matchmaking->GetLobbyData(Lobby, kSessionName);
            Info.Map            = Matchmaking->GetLobbyData(Lobby, kSessionMap);
            Info.Data           = Matchmaking->GetLobbyData(Lobby, kSessionData);
            Info.Address        = Matchmaking->GetLobbyData(Lobby, kSessionAddress);
            Info.Players        = atoi(Matchmaking->GetLobbyData(Lobby, kSessionPlayers));
            Info.MaxPlayers     = Matchmaking->GetLobbyMemberLimit(Lobby);
            Info.bNeedsPassword = FStringView(Matchmaking->GetLobbyData(Lobby, kSessionPassword)) == "1";

            // A lobby made through CSteamLibrary carries none of the session data, so it shows as what Steam knows of it.
            if (Info.Id.IsEmpty())
            {
                Info.Id      = Format("{}", Found);
                Info.Name    = Format("Lobby {}", Found);
                Info.Players = Matchmaking->GetNumLobbyMembers(Lobby);
            }
        }
    }

    void FSteamPlatform::AppendFound(TVector<SNetSessionInfo>& OutSessions) const
    {
        for (const SNetSessionInfo& Found : FoundSessions)
        {
            OutSessions.Add(Found);
        }
    }

    bool FSteamPlatform::Join(const SNetSessionInfo& Joined, FStringView Options, CWorld*)
    {
        // A session keeps its host's id on every service, so its lobby is the one found beside it.
        uint64 Lobby = Steam::ParseSteamId(FStringView(*Joined.Id, Joined.Id.Len()));
        for (int32 Index = 0; Index < FoundSessions.Num(); ++Index)
        {
            if (FoundSessions[Index].Id == Joined.Id)
            {
                Lobby = FoundLobbies[Index];
                break;
            }
        }
        JoinOptions        = FString(Options.GetData(), Options.Len());
        bFollowSessionHost = JoinLobby(Lobby);
        return bFollowSessionHost;
    }

    void FSteamPlatform::Leave()
    {
        bFollowSessionHost = false;
        JoinOptions.Reset();
        LeaveLobby();
    }

    bool FSteamPlatform::HandlesAddress(FStringView Host) const
    {
        return !Steam::StripScheme(Host).IsEmpty();
    }

    TUniquePtr<INetworkTransport> FSteamPlatform::CreateClientTransport(FStringView Host)
    {
        if (!IsClientReady())
        {
            LOG_ERROR("[Steam] Cannot dial {} without Steam running and signed in.", SteamPlatformInternal::ToString(Host));
            return nullptr;
        }
        return MakeUnique<FSteamNetTransport>(*this, SteamNetworkingSockets(), GetDefault<CSteamSettings>()->VirtualPort, uint16(0));
    }

    TUniquePtr<INetworkTransport> FSteamPlatform::CreateServerTransport(const FWorldContext& Context)
    {
        const CSteamSettings* Settings = GetDefault<CSteamSettings>();
        if (Context.NetMode == ENetMode::DedicatedServer)
        {
            if (!Settings->bDedicatedServerOverSteam || !InitializeGameServer(Context))
            {
                return nullptr;
            }
            return MakeUnique<FSteamNetTransport>(*this, SteamGameServerNetworkingSockets(), Settings->VirtualPort, static_cast<uint16>(Settings->GamePort));
        }
        if (Context.NetMode == ENetMode::ListenServer && Settings->bHostOverSteam && IsClientReady())
        {
            return MakeUnique<FSteamNetTransport>(*this, SteamNetworkingSockets(), Settings->VirtualPort, uint16(0));
        }
        return nullptr;
    }
}
