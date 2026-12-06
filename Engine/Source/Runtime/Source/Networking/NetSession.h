#pragma once

#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "NetSession.generated.h"

namespace Lumina
{
    // Who can find a session by searching. Anyone holding its address can still dial it.
    REFLECT()
    enum class ENetSessionVisibility : uint8
    {
        Public      = 0,
        FriendsOnly = 1,
        Private     = 2,
    };

    // What a player asks for when creating a session.
    REFLECT()
    struct RUNTIME_API SNetSessionSettings
    {
        GENERATED_BODY()

        // What a session list shows. Empty uses the project's name.
        PROPERTY(Editable)
        FString Name;

        // The map to open as a listen server. Empty gathers players first, and the session follows whichever level is hosted later.
        PROPERTY(Editable)
        FString Map;

        // Counts the host when it plays.
        PROPERTY(Editable, ClampMin = 1)
        int32 MaxPlayers = 8;

        PROPERTY(Editable)
        ENetSessionVisibility Visibility = ENetSessionVisibility::Public;

        // Joining players must give this. Empty leaves the session open.
        PROPERTY(Editable)
        FString Password;

        // Game facts a search shows, written like URL options, such as mode=ctf?region=eu.
        PROPERTY(Editable)
        FString Data;

        // The one service to list on, such as Lan or Steam. Empty lists on every service that is running.
        PROPERTY(Editable)
        FString Service;

        PROPERTY(Editable, ClampMin = 1, ClampMax = 65535)
        int32 Port = 7777;
    };

    // A session as a search found it, or the one this process is in.
    REFLECT()
    struct RUNTIME_API SNetSessionInfo
    {
        GENERATED_BODY()

        // Names the session within its service.
        PROPERTY(Hidden)
        FString Id;

        PROPERTY(Hidden)
        FString Service;

        PROPERTY(Hidden)
        FString Name;

        PROPERTY(Hidden)
        FString Map;

        // What a client dials. Empty until the session has a game running.
        PROPERTY(Hidden)
        FString Address;

        PROPERTY(Hidden)
        FString Data;

        PROPERTY(Hidden)
        int32 Players = 0;

        PROPERTY(Hidden)
        int32 MaxPlayers = 0;

        // Round trip in milliseconds, or -1 when the service does not measure one.
        PROPERTY(Hidden)
        int32 Ping = -1;

        PROPERTY(Hidden)
        bool bNeedsPassword = false;
    };
}
