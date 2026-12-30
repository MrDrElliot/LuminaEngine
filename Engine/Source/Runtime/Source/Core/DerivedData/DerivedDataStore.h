#pragma once

#include "Containers/HashTable.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "Memory/SmartPtr.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    // Compiled shaders with a few bytes saying what each one is, kept apart because many results share the same module.
    struct FDerivedShaders
    {
        TVector<uint8>           Meta;
        TVector<TVector<uint32>> Modules;
    };

    struct FDerivedDataPruneResult
    {
        uint32 FilesRemoved = 0;
        uint32 FilesKept    = 0;
        uint64 BytesRemoved = 0;
        uint64 BytesKept    = 0;
    };

    // Compressed entries that can all be rebuilt, each named by a hash of whatever it was made from and kept many to a file.
    class RUNTIME_API FDerivedDataStore
    {
    public:
        // Without a directory every load misses and nothing is written.
        FDerivedDataStore();
        explicit FDerivedDataStore(FString InDirectory);
        ~FDerivedDataStore();

        LE_NO_COPYMOVE(FDerivedDataStore);

        // Not safe beside a load or store on another thread, so the owner calls it before sharing the store.
        void SetDirectory(FString InDirectory);
        NODISCARD const FString& GetDirectory() const { return Directory; }

        // A second folder, often on a network and one file per entry, that is read on a local miss and given everything stored here.
        void SetSharedDirectory(FString InDirectory);

        // A damaged entry is forgotten and reads as a miss, so the next store replaces it.
        bool Load(uint64 Key, TVector<uint8>& OutBytes);
        bool Load(uint64 Key, FDerivedShaders& OutShaders);

        // An entry already there is left alone, since equal keys mean equal bytes.
        bool Store(uint64 Key, TSpan<const uint8> Bytes);
        bool Store(uint64 Key, const FDerivedShaders& Shaders);

        // Deletes files last written over MaxIdleDays ago, then the oldest until the rest fits in MaxBytes, and joins up small ones.
        FDerivedDataPruneResult Prune(uint64 MaxBytes, int32 MaxIdleDays);

    private:
        struct FPack;

        struct FSpot
        {
            TSharedPtr<FPack> Pack;
            uint32            Offset = 0;
            uint32            Size   = 0;
        };

        static constexpr uint32 kWriteLocks = 16;

        void OpenPack(FString Path, int64 LastWritten);
        void FinishCurrentPack();
        bool RemovePack(const TSharedPtr<FPack>& Pack);
        void JoinSmallPacks();

        NODISCARD FSpot FindSpot(uint64 Key);
        // Leaves an entry that is already held alone, unless it is in the pack it is being moved out of.
        bool Append(uint64 Key, const TVector<uint8>& File, const FPack* MovedFrom = nullptr);

        // Empty without a shared directory.
        NODISCARD FString GetSharedPath(uint64 Key);
        bool WriteSharedEntry(const FString& Path, uint64 Key, const TVector<uint8>& File);

        FString       Directory;

        FSharedMutex               IndexMutex;
        THashMap<uint64, FSpot>    Spots;
        TVector<TSharedPtr<FPack>> Packs;

        // Guards the one pack this store writes, which stays null until there is something to store.
        FMutex                     AppendMutex;
        TSharedPtr<FPack>          Current;

        FMutex        SharedMutex;
        FString       SharedDirectory;
        TAtomic<bool> bReportedUnwritable{false};
        TAtomic<bool> bReportedReadOnlyShare{false};

        // Parallel compiles often finish the same shader at once, and two writers would share one temporary file.
        FMutex        WriteLocks[kWriteLocks];
    };
}
