#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Core/Threading/Sync.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    class FTerrainStore;

    // Finds a live terrain store by data file, so a component rebuilt by undo, PIE or a reload shares the edits its holders keep alive.
    class RUNTIME_API FTerrainStoreRegistry
    {
    public:

        FTerrainStoreRegistry();
        ~FTerrainStoreRegistry();

        static constexpr FStringView kDataFileExtension = ".lterrain";

        // The registered store while something holds it, else the file opened from disk or the pak, else null.
        TSharedPtr<FTerrainStore> Acquire(FStringView DataFile);
        void Register(FStringView DataFile, const TSharedPtr<FTerrainStore>& Store);

        // Forgets the data files whose stores are gone. Cheap every frame.
        void Collect();

        // A fresh data file under the project content, which the world saves the store to.
        static FString MakeDataFile();
        // The disk path of a data file, empty when no mount maps it.
        static FString ResolveDiskPath(FStringView DataFile);

    private:

        FMutex Lock;
        THashMap<FString, TWeakPtr<FTerrainStore>> Stores;
        uint32 CollectCalls = 0;
    };
}
