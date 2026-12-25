#pragma once

#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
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

    // A folder of compressed entries that can all be rebuilt, each named by a hash of whatever it was made from.
    class RUNTIME_API FDerivedDataStore
    {
    public:
        // Without a directory every load misses and nothing is written.
        FDerivedDataStore() = default;
        explicit FDerivedDataStore(FString InDirectory) : Directory(Move(InDirectory)) {}

        FDerivedDataStore(const FDerivedDataStore&) = delete;
        FDerivedDataStore& operator=(const FDerivedDataStore&) = delete;

        // Not safe beside a load or store on another thread, so the owner calls it before sharing the store.
        void SetDirectory(FString InDirectory) { Directory = Move(InDirectory); }
        NODISCARD const FString& GetDirectory() const { return Directory; }

        // A second folder, often on a network, that is read on a local miss and given everything stored here.
        void SetSharedDirectory(FString InDirectory);

        // A damaged entry is deleted and reads as a miss, so the next store replaces it.
        bool Load(uint64 Key, TVector<uint8>& OutBytes);
        bool Load(uint64 Key, FDerivedShaders& OutShaders);

        // An entry already there is left alone, since equal keys mean equal bytes.
        bool Store(uint64 Key, TSpan<const uint8> Bytes);
        bool Store(uint64 Key, const FDerivedShaders& Shaders);

        // Deletes what nothing has read for MaxIdleDays, then the longest unread until the rest fits in MaxBytes.
        FDerivedDataPruneResult Prune(uint64 MaxBytes, int32 MaxIdleDays) const;

    private:
        static constexpr uint32 kWriteLocks = 16;

        NODISCARD FString GetSharedDirectory();
        bool WriteEntry(const FString& Path, uint64 Key, const TVector<uint8>& File);

        FString       Directory;
        FMutex        SharedMutex;
        FString       SharedDirectory;
        TAtomic<bool> bReportedUnwritable{false};
        TAtomic<bool> bReportedReadOnlyShare{false};

        // Parallel compiles often finish the same shader at once, and two writers would share one temporary file.
        FMutex        WriteLocks[kWriteLocks];
    };
}
