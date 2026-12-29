#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Memory/SmartPtr.h"
#include "SaveGameLibrary.generated.h"

namespace Lumina
{
    class CSaveGame;
    struct FSaveTicket;

    // Slots are files in the project's Saved/SaveGames while developing and in the user's app data once shipped, unless the project has a CSaveStorage.
    namespace SaveGame
    {
        inline constexpr FStringView kSlotExtension = ".sav";

        // The slot functions need their answer during the call, so with a storage that waits on a server they fail and World.SaveGames is the way to save.
        FUNCTION()
        RUNTIME_API bool SaveGameToSlot(CSaveGame* SaveGame, const FString& SlotName, int32 UserIndex);

        // A new object of the class it was saved as, or null when the slot is empty, unreadable or that class is gone.
        FUNCTION()
        RUNTIME_API TStrongObjectPtr<CSaveGame> LoadGameFromSlot(const FString& SlotName, int32 UserIndex);

        FUNCTION()
        RUNTIME_API bool DoesSaveGameExist(const FString& SlotName, int32 UserIndex);

        FUNCTION()
        RUNTIME_API bool DeleteGameInSlot(const FString& SlotName, int32 UserIndex);

        FUNCTION()
        RUNTIME_API FString GetSaveGameDirectory(int32 UserIndex);

        FUNCTION()
        RUNTIME_API FString GetSlotFilePath(const FString& SlotName, int32 UserIndex);

        // The user's slot names, newest first.
        FUNCTION()
        RUNTIME_API TVector<FString> GetSlotNames(int32 UserIndex);

        // What a slot's file would hold, for a game that keeps its saves elsewhere, and empty when it could not be written.
        FUNCTION()
        RUNTIME_API TVector<uint8> SaveGameToBytes(CSaveGame* SaveGame);

        FUNCTION()
        RUNTIME_API TStrongObjectPtr<CSaveGame> LoadGameFromBytes(const TVector<uint8>& Bytes);

        // Start one without waiting for its answer, and are null when there was nothing to ask.
        RUNTIME_API TSharedPtr<const FSaveTicket> BeginSaveToSlot(CSaveGame* SaveGame, const FString& SlotName, int32 UserIndex);
        RUNTIME_API TSharedPtr<const FSaveTicket> BeginLoadFromSlot(const FString& SlotName, int32 UserIndex);
    }
}
