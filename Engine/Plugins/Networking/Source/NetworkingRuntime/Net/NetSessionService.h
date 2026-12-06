#pragma once

#include "Containers/Vector.h"
#include "Networking/NetSession.h"

namespace Lumina
{
    class CWorld;

    // Where a listing stands with the service it was sent to.
    enum class ENetSessionListing : uint8
    {
        None,
        Pending,
        Listed,
        Failed,
    };

    // Somewhere sessions are listed and found, such as the local network or Steam.
    class INetSessionService
    {
    public:

        virtual ~INetSessionService() = default;

        // What SNetSessionSettings::Service and SNetSessionInfo::Service call it.
        virtual FStringView GetName() const = 0;

        // Lists the session, or brings its listing up to date. HostPort is 0 until a world is hosting it.
        virtual void Publish(const SNetSessionSettings& Settings, const SNetSessionInfo& Session, uint16 HostPort) = 0;
        virtual void Unpublish() = 0;
        virtual ENetSessionListing GetListing() const = 0;

        virtual bool StartSearch() = 0;
        virtual bool IsSearching() const = 0;
        virtual void AppendFound(TVector<SNetSessionInfo>& OutSessions) const = 0;

        // Joins by the service's own means, or returns false for the caller to dial the session's address.
        virtual bool Join(const SNetSessionInfo& Session, FStringView Options, CWorld* World) { return false; }

        // The player left a session it joined through this service.
        virtual void Leave() {}
    };
}
