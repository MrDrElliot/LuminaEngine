#pragma once

#include "Platform/GenericPlatform.h"
#include "Core/LuminaMacros.h"
#include "Core/Object/ObjectMacros.h"
#include "NetworkTypes.generated.h"

namespace Lumina
{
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

    // How an RPC or a net message travels, spelled the same in FUNCTION(NetFlags = ...).
    REFLECT(BitMask)
    enum class ENetFlags : uint8
    {
        None       = 0,
        Unreliable = 1 << 0, // may be dropped, for frequent cosmetic calls and messages
        AnyCaller  = 1 << 1, // for RPCs, accepted from every connection, where by default only the entity's owner and the host may call it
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

    // Who may write a Sync field, who is sent it and how often, spelled the same in PROPERTY(Sync = ...).
    REFLECT(BitMask)
    enum class ESyncFlags : uint8
    {
        None      = 0,
        FromOwner = 1 << 0, // the owning client writes it too, and the host may refuse the write through Validate
        OwnerOnly = 1 << 1, // only the owning client is sent it, such as what a player carries
        SkipOwner = 1 << 2, // every client but the owner, who works the value out itself
        Once      = 1 << 3, // it arrives with its component, and from then on each peer works it out itself
    };

    ENUM_CLASS_FLAGS(ESyncFlags);
}
