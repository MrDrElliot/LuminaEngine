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

    bool CSteamLibrary::IsSteamAvailable()
    {
        return SteamLibraryInternal::IsReady();
    }

    uint32 CSteamLibrary::GetAppId()
    {
        return SteamLibraryInternal::IsReady() ? FSteamPlatform::Find()->GetAppId() : 0;
    }

    uint64 CSteamLibrary::GetLocalSteamId()
    {
        return SteamLibraryInternal::IsReady() ? FSteamPlatform::Find()->GetLocalSteamId() : 0;
    }

    FString CSteamLibrary::GetLocalPlayerName()
    {
        return SteamLibraryInternal::IsReady() ? FString(SteamFriends()->GetPersonaName()) : FString();
    }

    FString CSteamLibrary::GetPlayerName(uint64 SteamId)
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

    FString CSteamLibrary::GetLocalAddress()
    {
        const uint64 SteamId = GetLocalSteamId();
        return SteamId != 0 ? Steam::MakeAddress(SteamId) : FString();
    }

    uint64 CSteamLibrary::AddressToSteamId(const FString& Address)
    {
        return Steam::ParseSteamId(Steam::StripScheme(FStringView(*Address, Address.Len())));
    }

    bool CSteamLibrary::OwnsApp(uint32 AppId)
    {
        if (!SteamLibraryInternal::IsReady())
        {
            return false;
        }
        return AppId == 0 ? SteamApps()->BIsSubscribed() : SteamApps()->BIsSubscribedApp(AppId);
    }

    bool CSteamLibrary::IsDlcInstalled(uint32 DlcAppId)
    {
        return SteamLibraryInternal::IsReady() && SteamApps()->BIsDlcInstalled(DlcAppId);
    }

    FString CSteamLibrary::GetGameLanguage()
    {
        return SteamLibraryInternal::IsReady() ? FString(SteamApps()->GetCurrentGameLanguage()) : FString();
    }

    bool CSteamLibrary::CreateLobby(ESteamLobbyType Type, int32 MaxMembers)
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr && Platform->CreateLobby(Type, MaxMembers);
    }

    bool CSteamLibrary::JoinLobby(uint64 LobbyId)
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr && Platform->JoinLobby(LobbyId);
    }

    void CSteamLibrary::LeaveLobby()
    {
        if (FSteamPlatform* Platform = FSteamPlatform::Find())
        {
            Platform->LeaveLobby();
        }
    }

    uint64 CSteamLibrary::GetLobbyId()
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr ? Platform->GetLobbyId() : 0;
    }

    uint64 CSteamLibrary::GetLobbyOwner()
    {
        const uint64 LobbyId = GetLobbyId();
        return LobbyId != 0 ? SteamMatchmaking()->GetLobbyOwner(CSteamID(LobbyId)).ConvertToUint64() : 0;
    }

    void CSteamLibrary::GetLobbyMembers(TVector<uint64>& OutMembers)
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

    bool CSteamLibrary::SetLobbyData(const FString& Key, const FString& Value)
    {
        const uint64 LobbyId = GetLobbyId();
        return LobbyId != 0 && SteamMatchmaking()->SetLobbyData(CSteamID(LobbyId), *Key, *Value);
    }

    FString CSteamLibrary::GetLobbyData(uint64 LobbyId, const FString& Key)
    {
        if (!SteamLibraryInternal::IsReady() || LobbyId == 0)
        {
            return {};
        }
        return FString(SteamMatchmaking()->GetLobbyData(CSteamID(LobbyId), *Key));
    }

    bool CSteamLibrary::InviteFriends()
    {
        const uint64 LobbyId = GetLobbyId();
        if (LobbyId == 0)
        {
            return false;
        }
        SteamFriends()->ActivateGameOverlayInviteDialog(CSteamID(LobbyId));
        return true;
    }

    bool CSteamLibrary::FindLobbies()
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr && Platform->FindLobbies();
    }

    bool CSteamLibrary::IsFindingLobbies()
    {
        FSteamPlatform* Platform = FSteamPlatform::Find();
        return Platform != nullptr && Platform->IsFindingLobbies();
    }

    void CSteamLibrary::GetFoundLobbies(TVector<uint64>& OutLobbies)
    {
        OutLobbies.Reset();
        if (FSteamPlatform* Platform = FSteamPlatform::Find())
        {
            OutLobbies = Platform->GetFoundLobbies();
        }
    }

    bool CSteamLibrary::SetRichPresence(const FString& Key, const FString& Value)
    {
        return SteamLibraryInternal::IsReady() && SteamFriends()->SetRichPresence(*Key, *Value);
    }
}
