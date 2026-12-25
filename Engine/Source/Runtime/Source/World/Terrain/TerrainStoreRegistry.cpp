#include "RuntimePCH.h"
#include "TerrainStoreRegistry.h"
#include "FileSystem/FileSystem.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "TerrainStore.h"

namespace Lumina
{
    FTerrainStoreRegistry::FTerrainStoreRegistry() = default;
    FTerrainStoreRegistry::~FTerrainStoreRegistry() = default;

    TSharedPtr<FTerrainStore> FTerrainStoreRegistry::Acquire(FStringView DataFile)
    {
        if (DataFile.IsEmpty())
        {
            return nullptr;
        }
        const FString Key(DataFile);
        TScopeLock Guard(Lock);
        if (const TWeakPtr<FTerrainStore>* Found = Stores.Find(Key))
        {
            if (TSharedPtr<FTerrainStore> Live = Found->Pin())
            {
                return Live;
            }
        }
        // A packaged game's data file lies inside its pak, so it has no path on disk.
        const FString DiskPath = ResolveDiskPath(DataFile);
        TSharedPtr<FTerrainStore> Store = FTerrainStore::Open(VFS::MapFile(DataFile), Filesystem::IsFile(DiskPath) ? FStringView(DiskPath) : DataFile);
        if (Store != nullptr)
        {
            Stores.FindOrAdd(Key) = Store;
        }
        return Store;
    }

    void FTerrainStoreRegistry::Register(FStringView DataFile, const TSharedPtr<FTerrainStore>& Store)
    {
        if (DataFile.IsEmpty())
        {
            return;
        }
        TScopeLock Guard(Lock);
        Stores.FindOrAdd(FString(DataFile)) = Store;
    }

    void FTerrainStoreRegistry::Collect()
    {
        constexpr uint32 kCollectInterval = 64u;
        if (++CollectCalls % kCollectInterval != 0u)
        {
            return;
        }

        TScopeLock Guard(Lock);
        TVector<FString> Gone;
        for (const auto& [DataFile, Store] : Stores)
        {
            if (Store.IsExpired())
            {
                Gone.Add(DataFile);
            }
        }
        for (const FString& DataFile : Gone)
        {
            Stores.Remove(DataFile);
        }
    }

    FString FTerrainStoreRegistry::MakeDataFile()
    {
        return FString("/Game/Content/Terrain/") + FGuid::New().ToString(true, false) + FString(kDataFileExtension);
    }

    FString FTerrainStoreRegistry::ResolveDiskPath(FStringView DataFile)
    {
        const FPathString Resolved = VFS::ResolvePath(DataFile);
        return FString(Resolved.View());
    }
}
