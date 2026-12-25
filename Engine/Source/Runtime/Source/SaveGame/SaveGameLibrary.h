#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "SaveGameLibrary.generated.h"

namespace Lumina
{
    class CSaveGame;

    // Slots live in the project's Saved/SaveGames while developing and in the user's app data once shipped.
    namespace SaveGame
    {
        // Writes through a temporary file, so a crash mid-save leaves the previous save intact.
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

        // Slot names in the user's save directory, newest first.
        FUNCTION()
        RUNTIME_API TVector<FString> GetSlotNames(int32 UserIndex);

        // What a slot's file would hold, for a game that keeps its saves elsewhere, and empty when it could not be written.
        FUNCTION()
        RUNTIME_API TVector<uint8> SaveGameToBytes(CSaveGame* SaveGame);

        FUNCTION()
        RUNTIME_API TStrongObjectPtr<CSaveGame> LoadGameFromBytes(const TVector<uint8>& Bytes);
    }
}
