#pragma once

#include "Memory/SmartPtr.h"
#include "Net/NetSessionService.h"

namespace Lumina
{
    class FNetLanSessions;

    // The one session this process is in, listed on every service that will have it. The local network is always one of them, and plugins add more.
    class FNetSessions
    {
    public:

        FNetSessions();
        ~FNetSessions();

        void AddService(INetSessionService* Service);
        void RemoveService(INetSessionService* Service);

        // Once a frame, before any world ticks. Keeps the listing current and reports finished creates and searches.
        void Tick();

        bool Create(CWorld* World, const SNetSessionSettings& InSettings);
        void Leave();

        // Leaves only a session this process joined, never one it created.
        void LeaveJoined();
        const SNetSessionInfo* GetSession() const { return bInSession ? &Session : nullptr; }

        bool Find(FStringView Service);
        bool IsFinding() const { return bFinding; }
        const TVector<SNetSessionInfo>& GetFound() const { return Found; }

        bool Join(CWorld* World, const SNetSessionInfo& Joined, FStringView Options);

    private:

        INetSessionService* FindService(FStringView Name) const;
        bool ListsOn(const INetSessionService& Service) const;
        void ListDedicatedServer();
        void RefreshListing();
        void FinishCreate();
        void FinishFind();

        TUniquePtr<FNetLanSessions>     Lan;
        TVector<INetSessionService*>    Services;

        SNetSessionSettings             Settings;
        SNetSessionInfo                 Session;
        TVector<SNetSessionInfo>        Found;
        FString                         FindFilter;

        // The service a joined session came through, told when the player leaves.
        INetSessionService*             JoinedThrough = nullptr;
        uint16                          ListedPort = 0;
        double                          NextServerListing = 0.0;
        bool                            bInSession = false;
        bool                            bOwner = false;
        bool                            bCreating = false;
        bool                            bFinding = false;
        bool                            bListingStale = false;
    };
}
