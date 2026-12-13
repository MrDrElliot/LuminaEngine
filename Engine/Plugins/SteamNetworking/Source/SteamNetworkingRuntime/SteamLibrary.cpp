#include "RuntimePCH.h"
#include "SteamLibrary.h"

#include "SteamPlatform.h"

#include "SteamSDK.h"
#include <steam/steam_api.h>

namespace Lumina
{
    namespace SteamLibraryInternal
    {
        // Steam's own calls need a signed in client, which also makes sure the platform exists at all.
        bool IsReady()
        {
            FSteamPlatform* Platform = FSteamPlatform::Find();
            return Platform != nullptr && Platform->IsClientReady();
        }
    }

    bool Steam::IsSteamAvailable()
    {
        return SteamLibraryInternal::IsReady();
    }

    uint32 Steam::GetAppId()
    {
        return SteamLibraryInternal::IsReady() ? FSteamPlatform::Find()->GetAppId() : 0;
    }

    uint64 Steam::GetLocalSteamId()
    {
        return SteamLibraryInternal::IsReady() ? FSteamPlatform::Find()->GetLocalSteamId() : 0;
    }

    FString Steam::GetLocalPlayerName()
    {
        return SteamLibraryInternal::IsReady() ? FString(SteamFriends()->GetPersonaName()) : FString();
    }

    FString Steam::GetPlayerName(uint64 SteamId)
    {
        if (!SteamLibraryInternal::IsReady() || SteamId == 0)
        {
            return {};
        }
        const CSteamID Id(SteamId);
        if (SteamFriends()->RequestUserInformation(Id, true))
        {
            return {};
        }
        return FString(SteamFriends()->GetFriendPersonaName(Id));
    }

    FString Steam::GetLocalAddress()
    {
        const uint64 SteamId = GetLocalSteamId();
        return SteamId != 0 ? Steam::MakeAddress(SteamId) : FString();
    }

    uint64 Steam::AddressToSteamId(const FString& Address)
    {
        return Steam::ParseSteamId(Steam::StripScheme(FStringView(*Address, Address.Len())));
    }

    bool Steam::OwnsApp(uint32 AppId)
    {
        if (!SteamLibraryInternal::IsReady())
        {
            return false;
        }
        return AppId == 0 ? SteamApps()->BIsSubscribed() : SteamApps()->BIsSubscribedApp(AppId);
    }

    bool Steam::IsDlcInstalled(uint32 DlcAppId)
    {
        return SteamLibraryInternal::IsReady() && SteamApps()->BIsDlcInstalled(DlcAppId);
    }

    FString Steam::GetGameLanguage()
    {
        return SteamLibraryInternal::IsReady() ? FString(SteamApps()->GetCurrentGameLanguage()) : FString();
    }

    bool Steam::CreateLobby(ESteamLobbyType Type, int32 MaxMembers)
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr && Platform->CreateLobby(Type, MaxMembers);
    }

    bool Steam::JoinLobby(uint64 LobbyId)
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr && Platform->JoinLobby(LobbyId);
    }

    void Steam::LeaveLobby()
    {
        if (FSteamPlatform* Platform = FSteamPlatform::Find())
        {
            Platform->LeaveLobby();
        }
    }

    uint64 Steam::GetLobbyId()
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr ? Platform->GetLobbyId() : 0;
    }

    uint64 Steam::GetLobbyOwner()
    {
        const uint64 LobbyId = GetLobbyId();
        return LobbyId != 0 ? SteamMatchmaking()->GetLobbyOwner(CSteamID(LobbyId)).ConvertToUint64() : 0;
    }

    void Steam::GetLobbyMembers(TVector<uint64>& OutMembers)
    {
        OutMembers.Reset();
        const uint64 LobbyId = GetLobbyId();
        if (LobbyId == 0)
        {
            return;
        }
        const CSteamID Lobby(LobbyId);
        const int32 Count = SteamMatchmaking()->GetNumLobbyMembers(Lobby);
        for (int32 Index = 0; Index < Count; ++Index)
        {
            OutMembers.Add(SteamMatchmaking()->GetLobbyMemberByIndex(Lobby, Index).ConvertToUint64());
        }
    }

    bool Steam::SetLobbyData(const FString& Key, const FString& Value)
    {
        const uint64 LobbyId = GetLobbyId();
        return LobbyId != 0 && SteamMatchmaking()->SetLobbyData(CSteamID(LobbyId), *Key, *Value);
    }

    FString Steam::GetLobbyData(uint64 LobbyId, const FString& Key)
    {
        if (!SteamLibraryInternal::IsReady() || LobbyId == 0)
        {
            return {};
        }
        return FString(SteamMatchmaking()->GetLobbyData(CSteamID(LobbyId), *Key));
    }

    bool Steam::InviteFriends()
    {
        const uint64 LobbyId = GetLobbyId();
        if (LobbyId == 0)
        {
            return false;
        }
        SteamFriends()->ActivateGameOverlayInviteDialog(CSteamID(LobbyId));
        return true;
    }

    bool Steam::FindLobbies()
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr && Platform->FindLobbies();
    }

    bool Steam::IsFindingLobbies()
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr && Platform->IsFindingLobbies();
    }

    void Steam::GetFoundLobbies(TVector<uint64>& OutLobbies)
    {
        OutLobbies.Reset();
        if (FSteamPlatform* Platform = FSteamPlatform::Find())
        {
            OutLobbies = Platform->GetFoundLobbies();
        }
    }

    bool Steam::SetRichPresence(const FString& Key, const FString& Value)
    {
        return SteamLibraryInternal::IsReady() && SteamFriends()->SetRichPresence(*Key, *Value);
    }
}
