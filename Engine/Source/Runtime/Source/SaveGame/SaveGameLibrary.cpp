#include "RuntimePCH.h"
#include "SaveGameLibrary.h"

#include <ctime>
#include "SaveGame.h"
#include "SaveGameArchive.h"
#include "SaveGameEvents.h"
#include "SaveStorage.h"
#include "Containers/Algorithm.h"
#include "Core/Engine/Engine.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Object/Class.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Paths/Paths.h"
#include "Scripting/ScriptableObject.h"

namespace Lumina
{
    namespace
    {
        constexpr uint32 SlotMagic         = 0x5641534C;
        constexpr uint32 SlotFormatVersion = 2;
        constexpr uint32 SlotVersionWithHash = 2;
        constexpr int32  SlotHashOffset = sizeof(SlotMagic) + sizeof(SlotFormatVersion);
        constexpr int32  SlotContentOffset = SlotHashOffset + sizeof(uint64);

        // A file cut short or blanked by a power cut can otherwise read to its end and load as wrong values.
        uint64 HashContent(const TVector<uint8>& Bytes)
        {
            return Hash::XXHash::GetHash64(Bytes.GetData() + SlotContentOffset, size_t(Bytes.Num() - SlotContentOffset));
        }

        bool IsSlotCharacter(char Character)
        {
            return (Character >= 'a' && Character <= 'z') || (Character >= 'A' && Character <= 'Z')
                || (Character >= '0' && Character <= '9') || Character == ' ' || Character == '-' || Character == '_' || Character == '.';
        }

        // Anything a filename cannot hold becomes an underscore, so a slot name never leaves its directory.
        FString SanitizeSlotName(const FString& SlotName)
        {
            FString Clean;
            for (char Character : SlotName)
            {
                Clean += IsSlotCharacter(Character) ? Character : '_';
            }
            while (!Clean.IsEmpty() && (Clean[0] == '.' || Clean[0] == ' '))
            {
                Clean.RemoveAt(0);
            }
            while (!Clean.IsEmpty() && (Clean.Last() == '.' || Clean.Last() == ' '))
            {
                Clean.LeftChopInline(1);
            }
            return Clean;
        }

        FStringView View(const FString& String)
        {
            return FStringView(*String, String.Len());
        }

        // Null when the name has nothing a file name can use, which every storage may then rely on.
        TSharedPtr<const FSaveTicket> AskSlot(ESaveStorageAction Action, const FString& SlotName, int32 UserIndex, TVector<uint8> Bytes = {})
        {
            SSaveRequest Request;
            Request.SlotName  = SanitizeSlotName(SlotName);
            Request.UserIndex = UserIndex;
            Request.Bytes     = Move(Bytes);
            if (Request.SlotName.IsEmpty() && Action != ESaveStorageAction::List)
            {
                LOG_WARN("Save game slot name '{}' has nothing a file name can use.", SlotName);
                return nullptr;
            }

            // A tool that runs no engine still saves to files.
            const TStrongObjectPtr<CSaveStorage> Storage = Global::GEngine != nullptr ? Global::GEngine->GetSaveStorage().Get() : NewObject<CSaveStorage>();
            return Storage->Ask(Action, Move(Request));
        }

        bool Succeeded(const TSharedPtr<const FSaveTicket>& Ticket)
        {
            if (Ticket != nullptr && !Ticket->bAnswered.load(std::memory_order_acquire))
            {
                LOG_ERROR("The project's save storage has not answered yet, so this call cannot tell how it went. Save and load through World.SaveGames, which waits.");
                return false;
            }
            return Ticket != nullptr && Ticket->bSucceeded;
        }
    }

    FString SaveGame::GetSaveGameDirectory(int32 UserIndex)
    {
        FFixedString Directory;
        if (Global::GEngine != nullptr && !Global::GEngine->GetProjectPath().IsEmpty())
        {
            Directory = Paths::Combine(Global::GEngine->GetProjectPath(), "Saved", "SaveGames");
        }
        else
        {
            const FStringView ProjectName = Global::GEngine != nullptr ? Global::GEngine->GetProjectName() : FStringView();
            Directory = Paths::Combine(View(Paths::GetUserDataDirectory()), ProjectName.IsEmpty() ? FStringView("Lumina") : ProjectName, "SaveGames");
        }
        if (UserIndex > 0)
        {
            Directory = Paths::Combine(Directory, View(Format("User{}", UserIndex)));
        }
        return FString(*Directory, Directory.Len());
    }

    FString SaveGame::GetSlotFilePath(const FString& SlotName, int32 UserIndex)
    {
        const FString Clean = SanitizeSlotName(SlotName);
        if (Clean.IsEmpty())
        {
            LOG_WARN("Save game slot name '{}' has nothing a file name can use.", *SlotName);
            return FString();
        }
        return GetSaveGameDirectory(UserIndex) + "/" + Clean + FString(kSlotExtension);
    }

    TVector<uint8> SaveGame::SaveGameToBytes(CSaveGame* SaveGame)
    {
        TVector<uint8> Bytes;
        if (SaveGame == nullptr || SaveGame->GetClass() == nullptr)
        {
            LOG_WARN("Asked to save a null save game.");
            return Bytes;
        }

        SaveGame->OnBeforeSave();
        SaveGame->SavedUnixTime = (int64)std::time(nullptr);

        FMemoryWriter Writer(Bytes);
        uint32 Magic       = SlotMagic;
        uint32 Version     = SlotFormatVersion;
        uint64 ContentHash = 0;
        int32  FileVersion = Global::GPackageFileLuminaVersion.FileVersion;
        FName  ClassName   = SaveGame->GetClass()->GetName();
        Writer << Magic << Version << ContentHash << FileVersion << ClassName;

        FSaveGameArchive Ar(Writer);
        SaveGame::SerializeObjectState(Ar, SaveGame);
        if (Writer.HasError())
        {
            Bytes.Reset();
            return Bytes;
        }
        ContentHash = HashContent(Bytes);
        Memory::Memcpy(Bytes.GetData() + SlotHashOffset, &ContentHash, sizeof(ContentHash));
        return Bytes;
    }

    TStrongObjectPtr<CSaveGame> SaveGame::LoadGameFromBytes(const TVector<uint8>& Bytes)
    {
        FMemoryReader Reader(Bytes);
        uint32 Magic       = 0;
        uint32 Version     = 0;
        int32  FileVersion = 0;
        Reader << Magic << Version;
        if (Reader.HasError() || Magic != SlotMagic || Version == 0 || Version > SlotFormatVersion)
        {
            LOG_ERROR("Not a save game this engine can read (magic {:x}, version {}).", Magic, Version);
            return nullptr;
        }

        if (Version >= SlotVersionWithHash)
        {
            uint64 ContentHash = 0;
            Reader << ContentHash;
            if (Reader.HasError() || ContentHash != HashContent(Bytes))
            {
                LOG_ERROR("The save game is damaged, what it holds is not what was written.");
                return nullptr;
            }
        }

        Reader << FileVersion;
        if (FileVersion > Global::GPackageFileLuminaVersion.FileVersion)
        {
            LOG_ERROR("The save game was written by a newer engine (format {}, this engine reads up to {}).",
                FileVersion, Global::GPackageFileLuminaVersion.FileVersion);
            return nullptr;
        }
        Reader.SetFileVersion(FileVersion);

        FName ClassName;
        Reader << ClassName;
        CClass* Class = FScriptableRegistry::ResolveClass(ClassName);
        if (Class == nullptr || !Class->IsChildOf(CSaveGame::StaticClass()))
        {
            LOG_ERROR("The save game's class '{}' is not a loaded CSaveGame class.", *ClassName);
            return nullptr;
        }

        TStrongObjectPtr<CSaveGame> SaveGame = NewObject<CSaveGame>(Class, nullptr, NAME_None, FGuid::New(), OF_Transient);
        FSaveGameArchive Ar(Reader);
        SaveGame::SerializeObjectState(Ar, SaveGame.Get());
        // Older files hold no hash, but one blanked partway ends its values early and leaves the rest unread.
        if (Reader.HasError() || (Version < SlotVersionWithHash && Reader.Tell() != Bytes.Num()))
        {
            LOG_ERROR("The save game is damaged and could not be read to the end.");
            return nullptr;
        }

        SaveGame->OnAfterLoad();
        return SaveGame;
    }

    TSharedPtr<const FSaveTicket> SaveGame::BeginSaveToSlot(CSaveGame* SaveGame, const FString& SlotName, int32 UserIndex)
    {
        TVector<uint8> Bytes = SaveGameToBytes(SaveGame);
        return Bytes.IsEmpty() ? nullptr : AskSlot(ESaveStorageAction::Write, SlotName, UserIndex, Move(Bytes));
    }

    TSharedPtr<const FSaveTicket> SaveGame::BeginLoadFromSlot(const FString& SlotName, int32 UserIndex)
    {
        return AskSlot(ESaveStorageAction::Read, SlotName, UserIndex);
    }

    bool SaveGame::SaveGameToSlot(CSaveGame* SaveGame, const FString& SlotName, int32 UserIndex)
    {
        return Succeeded(BeginSaveToSlot(SaveGame, SlotName, UserIndex));
    }

    TStrongObjectPtr<CSaveGame> SaveGame::LoadGameFromSlot(const FString& SlotName, int32 UserIndex)
    {
        const TSharedPtr<const FSaveTicket> Ticket = BeginLoadFromSlot(SlotName, UserIndex);
        return Succeeded(Ticket) ? LoadGameFromBytes(Ticket->Bytes) : nullptr;
    }

    bool SaveGame::DoesSaveGameExist(const FString& SlotName, int32 UserIndex)
    {
        // Names that differ only by case are one file on Windows, so they are one slot everywhere.
        return Algo::AnyOf(GetSlotNames(UserIndex), [Clean = SanitizeSlotName(SlotName)](const FString& Slot) { return Slot.EqualsIgnoreCase(Clean); });
    }

    bool SaveGame::DeleteGameInSlot(const FString& SlotName, int32 UserIndex)
    {
        return Succeeded(AskSlot(ESaveStorageAction::Delete, SlotName, UserIndex));
    }

    TVector<FString> SaveGame::GetSlotNames(int32 UserIndex)
    {
        const TSharedPtr<const FSaveTicket> Ticket = AskSlot(ESaveStorageAction::List, {}, UserIndex);
        return Succeeded(Ticket) ? Ticket->SlotNames : TVector<FString>();
    }
}
