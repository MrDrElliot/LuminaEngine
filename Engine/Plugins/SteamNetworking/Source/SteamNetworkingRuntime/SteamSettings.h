#pragma once

#include "Config/DeveloperSettings.h"
#include "Core/Object/ObjectMacros.h"
#include "SteamSettings.generated.h"

namespace Lumina
{
    // Who can find and join a lobby.
    REFLECT()
    enum class ESteamLobbyType : uint8
    {
        Private     = 0, // invited players only
        FriendsOnly = 1, // friends of members and invited players
        Public      = 2, // anyone, and it shows up in FindLobbies
        Invisible   = 3, // shows up in FindLobbies but not to friends
    };

    REFLECT(MinimalAPI, ConfigFile = "/Config/SteamSettings.json", DisplayName = "Steam", Category = "Plugins")
    class CSteamSettings : public CDeveloperSettings
    {
        GENERATED_BODY()

    public:

        // Your Steamworks App ID. 480 is Valve's Spacewar test app, which any account can use while developing.
        PROPERTY(Editable, Category = "App", ClampMin = 1)
        int32 AppId = 480;

        // A packaged game started outside Steam relaunches through it. A release with its own App ID wants this, and Spacewar must not.
        PROPERTY(Editable, Category = "App")
        bool bRestartThroughSteam = false;

        // A listen server also takes players who dial its SteamID, reached through Steam's relays without opening a port.
        PROPERTY(Editable, Category = "Listen Server")
        bool bHostOverSteam = true;

        // The Steam port a listen server takes players on and a client dials, which only has to match between the two.
        PROPERTY(Editable, Category = "Listen Server", ClampMin = 0, ClampMax = 65535)
        int32 VirtualPort = 0;

        // A dedicated server logs on to Steam as a game server and takes players on GamePort.
        PROPERTY(Editable, Category = "Dedicated Server")
        bool bDedicatedServerOverSteam = true;

        PROPERTY(Editable, Category = "Dedicated Server", ClampMin = 1, ClampMax = 65535)
        int32 GamePort = 27015;

        // Where Steam answers server browser queries.
        PROPERTY(Editable, Category = "Dedicated Server", ClampMin = 1, ClampMax = 65535)
        int32 QueryPort = 27016;

        // Steam turns away a player whose build reports another version, written like 1.0.0.0.
        PROPERTY(Editable, Category = "Dedicated Server")
        FString ServerVersion = "1.0.0.0";

        // Players on the server are VAC protected.
        PROPERTY(Editable, Category = "Dedicated Server")
        bool bSecureServer = false;

        // The server shows up in Steam's server browser.
        PROPERTY(Editable, Category = "Dedicated Server")
        bool bAdvertiseServer = true;

        // The name the server browser shows. Empty uses the project name.
        PROPERTY(Editable, Category = "Dedicated Server")
        FString ServerName;

        // The game folder name the server browser filters by, which has to match your Steamworks configuration. Empty uses the project name.
        PROPERTY(Editable, Category = "Dedicated Server")
        FString GameDir;

        // A player who joins a lobby follows its host into the game straight away.
        PROPERTY(Editable, Category = "Lobbies")
        bool bJoinLobbyHost = true;

        // Most members a lobby takes.
        PROPERTY(Editable, Category = "Lobbies", ClampMin = 1, ClampMax = 250)
        int32 MaxLobbyMembers = 8;
    };
}
