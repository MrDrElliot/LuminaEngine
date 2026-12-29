#include "RuntimePCH.h"
#include "Net/NetSessions.h"

#include "Config/NetworkSettings.h"
#include "Core/Engine/Engine.h"
#include "Core/Engine/EngineURL.h"
#include "GUID/GUID.h"
#include "Net/NetLanSessions.h"
#include "Net/NetWorldState.h"
#include "Platform/Time/PlatformTime.h"
#include "World/Subsystems/SessionSubsystem.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/WorldManager.h"

namespace Lumina
{
    namespace NetSessionsInternal
    {
        constexpr double ListingRetrySeconds = 10.0;

        // The world hosting a game in this process, which the session follows from map to map.
        const FWorldContext* FindHostContext()
        {
            if (Global::GWorldManager == nullptr)
            {
                return nullptr;
            }
            for (const TUniquePtr<FWorldContext>& Context : Global::GWorldManager->GetContexts())
            {
                if (IsServerMode(Context->NetMode) && !Context->bBot && Context->World.Get() != nullptr)
                {
                    return Context.get();
                }
            }
            return nullptr;
        }

        // Null until the host's network system has opened its transport.
        const FNetWorldState* HostState(const FWorldContext& Host)
        {
            const FNetWorldState* State = Host.World.Get()->GetEntityRegistry().Ctx().Find<FNetWorldState>();
            return State != nullptr && State->Transport != nullptr ? State : nullptr;
        }

        // Every game world hears it, since the session belongs to the process and not to one of them.
        template<typename TArg>
        void Broadcast(TScriptDelegate<TArg> CSessionSubsystem::* Event, TArg Value)
        {
            if (Global::GWorldManager == nullptr)
            {
                return;
            }
            for (const TUniquePtr<FWorldContext>& Context : Global::GWorldManager->GetContexts())
            {
                CWorld* World = Context->World.Get();
                if (World != nullptr && Context->Type == EWorldType::Game && !Context->bBot)
                {
                    (World->GetSessions()->*Event).Broadcast(Value);
                }
            }
        }

        // An unmeasured ping sorts last.
        bool NearerFirst(const SNetSessionInfo& A, const SNetSessionInfo& B)
        {
            return static_cast<uint32>(A.Ping) < static_cast<uint32>(B.Ping);
        }
    }

    FNetSessions::FNetSessions()
        : Lan(MakeUnique<FNetLanSessions>())
    {
        Services.Add(Lan.get());
    }

    FNetSessions::~FNetSessions() = default;

    void FNetSessions::AddService(INetSessionService* Service)
    {
        if (FindService(Service->GetName()) != nullptr)
        {
            LOG_ERROR("[Net] Session service '{}' is already registered, so a second plugin providing it is ignored.", Service->GetName());
            return;
        }
        Services.Add(Service);
        bListingStale = true;
        LOG_INFO("[Net] Session service '{}' registered.", Service->GetName());
    }

    void FNetSessions::RemoveService(INetSessionService* Service)
    {
        Services.Remove(Service);
        if (JoinedThrough == Service)
        {
            JoinedThrough = nullptr;
        }
    }

    INetSessionService* FNetSessions::FindService(FStringView Name) const
    {
        for (INetSessionService* Service : Services)
        {
            if (Service->GetName() == Name)
            {
                return Service;
            }
        }
        return nullptr;
    }

    bool FNetSessions::ListsOn(const INetSessionService& Service) const
    {
        return Settings.Service.IsEmpty() || Service.GetName() == FStringView(*Settings.Service, Settings.Service.Len());
    }

    void FNetSessions::Tick()
    {
        Lan->Tick();
        ListDedicatedServer();
        if (bInSession && bOwner)
        {
            RefreshListing();
        }
        if (bCreating)
        {
            FinishCreate();
        }
        if (bFinding)
        {
            FinishFind();
        }
    }

    bool FNetSessions::Create(CWorld* World, const SNetSessionSettings& InSettings)
    {
        Leave();
        Settings = InSettings;
        Settings.MaxPlayers = Math::Max(Settings.MaxPlayers, 1);
        if (Settings.Name.IsEmpty())
        {
            const FStringView Project = Global::GEngine->GetProjectName();
            Settings.Name = FString(Project.GetData(), Project.Len());
        }

        bool bAnyService = false;
        for (const INetSessionService* Service : Services)
        {
            bAnyService |= ListsOn(*Service);
        }
        if (!bAnyService)
        {
            LOG_WARN("[Net] No session service named '{}' is running, so the session was not created.", Settings.Service);
            return false;
        }

        Session = SNetSessionInfo{};
        Session.Id             = FGuid::New().ToString();
        Session.Service        = Settings.Service;
        Session.Name           = Settings.Name;
        Session.Map            = Settings.Map;
        Session.Data           = Settings.Data;
        Session.MaxPlayers     = Settings.MaxPlayers;
        Session.bNeedsPassword = !Settings.Password.IsEmpty();

        bInSession    = true;
        bOwner        = true;
        bCreating     = true;
        bListingStale = true;
        ListedPort    = 0;

        if (!Settings.Map.IsEmpty())
        {
            // A listen host plays too and takes one of the session's places, which a dedicated server does not.
            const bool bDedicated = World != nullptr && World->GetNetMode() == ENetMode::DedicatedServer;
            FURL URL;
            URL.Map        = Settings.Map;
            URL.Port       = static_cast<uint16>(Settings.Port);
            URL.bListen    = true;
            URL.bDedicated = bDedicated;
            URL.Options    = Format("maxclients={}", Math::Max(Settings.MaxPlayers - (bDedicated ? 0 : 1), 1));
            if (!Settings.Password.IsEmpty())
            {
                URL.Options += Format("?password={}", Settings.Password);
            }
            Global::GEngine->OpenLevel(URL, World);
        }
        LOG_INFO("[Net] Creating session '{}' for {} players.", Settings.Name, Settings.MaxPlayers);
        return true;
    }

    void FNetSessions::Leave()
    {
        if (!bInSession)
        {
            return;
        }
        if (bOwner)
        {
            for (INetSessionService* Service : Services)
            {
                Service->Unpublish();
            }
        }
        else if (JoinedThrough != nullptr)
        {
            JoinedThrough->Leave();
        }
        LOG_INFO("[Net] Left session '{}'.", Session.Name);
        JoinedThrough = nullptr;
        Session       = SNetSessionInfo{};
        bInSession    = false;
        bOwner        = false;
        bCreating     = false;
    }

    void FNetSessions::LeaveJoined()
    {
        if (bInSession && !bOwner)
        {
            Leave();
        }
    }

    bool FNetSessions::Find(FStringView Service)
    {
        if (bFinding)
        {
            return false;
        }
        Found.Reset();
        FindFilter = FString(Service.GetData(), Service.Len());
        for (INetSessionService* Candidate : Services)
        {
            if (Service.IsEmpty() || Candidate->GetName() == Service)
            {
                bFinding |= Candidate->StartSearch();
            }
        }
        return bFinding;
    }

    bool FNetSessions::Join(CWorld* World, const SNetSessionInfo& Joined, FStringView Options)
    {
        // Copied first, since the caller may hand back the very session Leave is about to clear.
        const SNetSessionInfo InSession = Joined;
        Leave();
        INetSessionService* Service = FindService(FStringView(*InSession.Service, InSession.Service.Len()));
        const bool bServiceJoined = Service != nullptr && Service->Join(InSession, Options, World);
        if (!bServiceJoined)
        {
            if (InSession.Address.IsEmpty())
            {
                LOG_WARN("[Net] Session '{}' has no game running to join.", InSession.Name);
                return false;
            }
            FURL URL = FURL::Parse(FStringView(*InSession.Address, InSession.Address.Len()));
            URL.ApplyOptions(FString(Options.GetData(), Options.Len()));
            Global::GEngine->OpenLevel(URL, World);
        }
        Session       = InSession;
        JoinedThrough = bServiceJoined ? Service : nullptr;
        bInSession    = true;
        bOwner        = false;
        LOG_INFO("[Net] Joining session '{}'.", Session.Name);
        return true;
    }

    void FNetSessions::ListDedicatedServer()
    {
        // A dedicated server has no player to create its session, so it lists itself once it is hosting.
        const CNetworkSettings* NetSettings = GetDefault<CNetworkSettings>();
        const double Now = PlatformTime::Seconds();
        if (bInSession || !NetSettings->bListDedicatedServers || Now < NextServerListing)
        {
            return;
        }
        const FWorldContext* Host = NetSessionsInternal::FindHostContext();
        if (Host == nullptr || Host->NetMode != ENetMode::DedicatedServer)
        {
            return;
        }
        const FNetWorldState* State = NetSessionsInternal::HostState(*Host);
        if (State == nullptr)
        {
            return;
        }
        // A listing that fails ends the session, which would otherwise start another every frame.
        NextServerListing = Now + NetSessionsInternal::ListingRetrySeconds;

        SNetSessionSettings ServerSettings;
        ServerSettings.Name       = NetSettings->ServerName;
        ServerSettings.MaxPlayers = static_cast<int32>(State->MaxClients);
        ServerSettings.Port       = Host->NetPort;
        Create(nullptr, ServerSettings);
    }

    void FNetSessions::RefreshListing()
    {
        const FWorldContext*  Host  = NetSessionsInternal::FindHostContext();
        const FNetWorldState* State = Host != nullptr ? NetSessionsInternal::HostState(*Host) : nullptr;

        // Until a game is up the session is its creator waiting, and after that it is whoever the host has joined.
        uint16  Port    = 0;
        int32   Players = Global::GIsHeadless ? 0 : 1;
        FString Map     = Settings.Map;
        bool    bNeedsPassword = !Settings.Password.IsEmpty();
        if (State != nullptr)
        {
            Port           = Host->NetPort;
            Players        = State->ReadyClientIds.Num() + (Host->NetMode == ENetMode::ListenServer ? 1 : 0);
            Map            = Host->MapPath;
            bNeedsPassword = !State->SessionPassword.IsEmpty();
        }

        const bool bChanged = Port != ListedPort || Players != Session.Players || Map != Session.Map || bNeedsPassword != Session.bNeedsPassword;
        if (!bChanged && !bListingStale)
        {
            return;
        }
        bListingStale          = false;
        ListedPort             = Port;
        Session.Players        = Players;
        Session.Map            = Move(Map);
        Session.bNeedsPassword = bNeedsPassword;
        for (INetSessionService* Service : Services)
        {
            if (ListsOn(*Service))
            {
                Service->Publish(Settings, Session, Port);
            }
        }
    }

    void FNetSessions::FinishCreate()
    {
        bool bListed = false;
        for (const INetSessionService* Service : Services)
        {
            if (!ListsOn(*Service))
            {
                continue;
            }
            const ENetSessionListing Listing = Service->GetListing();
            if (Listing == ENetSessionListing::Pending)
            {
                return;
            }
            bListed |= Listing == ENetSessionListing::Listed;
        }
        bCreating = false;
        if (bListed)
        {
            LOG_INFO("[Net] Session '{}' is listed.", Session.Name);
        }
        else
        {
            LOG_WARN("[Net] No service could list session '{}'.", Session.Name);
            Leave();
        }
        NetSessionsInternal::Broadcast(&CSessionSubsystem::OnSessionCreated, bListed);
    }

    void FNetSessions::FinishFind()
    {
        for (const INetSessionService* Service : Services)
        {
            if (Service->IsSearching())
            {
                return;
            }
        }
        bFinding = false;
        for (const INetSessionService* Service : Services)
        {
            // A service the search left out still holds what an earlier search found.
            if (FindFilter.IsEmpty() || Service->GetName() == FStringView(*FindFilter, FindFilter.Len()))
            {
                Service->AppendFound(Found);
            }
        }
        Algo::Sort(Found, &NetSessionsInternal::NearerFirst);

        // A session listed on two services is still one session, and the nearer listing is the one kept.
        for (int32 Index = Found.Num() - 1; Index > 0; --Index)
        {
            for (int32 Earlier = 0; Earlier < Index; ++Earlier)
            {
                if (Found[Earlier].Id == Found[Index].Id)
                {
                    Found.RemoveAt(Index);
                    break;
                }
            }
        }
        NetSessionsInternal::Broadcast(&CSessionSubsystem::OnSessionsFound, static_cast<int32>(Found.Num()));
    }
}
