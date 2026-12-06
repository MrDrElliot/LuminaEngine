#pragma once

#include "Core/Object/FunctionLibrary.h"
#include "Core/Object/ObjectMacros.h"
#include "SteamSettings.h"
#include "SteamLibrary.generated.h"

namespace Lumina
{
    // Steam for gameplay code. A SteamID travels as its 64-bit number, and a player's address is the steam scheme followed by it.
    REFLECT()
    class STEAMNETWORKINGRUNTIME_API CSteamLibrary : public CFunctionLibrary
    {
        GENERATED_BODY()

    public:

        // Signed in to a running Steam client, which everything below except the server calls needs.
        FUNCTION()
        static bool IsSteamAvailable();

        // The App ID Steam runs this game as.
        FUNCTION()
        static uint32 GetAppId();

        FUNCTION()
        static uint64 GetLocalSteamId();

        FUNCTION()
        static FString GetLocalPlayerName();

        // A friend's or fellow player's name, which can read as empty until Steam has fetched it.
        FUNCTION()
        static FString GetPlayerName(uint64 SteamId);

        // The address other players dial to join this one's listen server.
        FUNCTION()
        static FString GetLocalAddress();

        // The SteamID in an address like the one NetSubsystem.GetConnectionAddress gives, or 0 when it is not a player's.
        FUNCTION()
        static uint64 AddressToSteamId(const FString& Address);

        // Whether the signed in account owns this game, or a DLC when given its App ID.
        FUNCTION()
        static bool OwnsApp(uint32 AppId = 0);

        FUNCTION()
        static bool IsDlcInstalled(uint32 DlcAppId);

        // The language the player picked for this game in Steam, such as english.
        FUNCTION()
        static FString GetGameLanguage();

        //~ Lobbies. Members follow the lobby's host into its game once the host starts a listen server, unless Join Lobby Host is off in the Steam settings.

        // Starts creating a lobby, and returns false when one is already being made or Steam is off.
        FUNCTION()
        static bool CreateLobby(ESteamLobbyType Type = ESteamLobbyType::FriendsOnly, int32 MaxMembers = 0);

        FUNCTION()
        static bool JoinLobby(uint64 LobbyId);

        FUNCTION()
        static void LeaveLobby();

        // The lobby this player is in, or 0.
        FUNCTION()
        static uint64 GetLobbyId();

        FUNCTION()
        static uint64 GetLobbyOwner();

        FUNCTION()
        static void GetLobbyMembers(TVector<uint64>& OutMembers);

        // Data every member reads, which only the owner may write.
        FUNCTION()
        static bool SetLobbyData(const FString& Key, const FString& Value);

        FUNCTION()
        static FString GetLobbyData(uint64 LobbyId, const FString& Key);

        // Opens the Steam overlay's invite dialog for the current lobby.
        FUNCTION()
        static bool InviteFriends();

        // Starts a search for public lobbies of this project, read back with GetFoundLobbies once IsFindingLobbies turns false.
        FUNCTION()
        static bool FindLobbies();

        FUNCTION()
        static bool IsFindingLobbies();

        FUNCTION()
        static void GetFoundLobbies(TVector<uint64>& OutLobbies);

        // Shown to friends, and Steam reserves the connect key for Join Game, which this plugin keeps up to date.
        FUNCTION()
        static bool SetRichPresence(const FString& Key, const FString& Value);
    };
}
