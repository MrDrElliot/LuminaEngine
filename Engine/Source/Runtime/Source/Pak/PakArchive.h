#pragma once

#include "PakFile.h"
#include "Containers/HashTable.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Containers/Function.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Memory/SmartPtr.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

namespace Lumina
{
    // A mapped .pak, where opening reads only the table and each read inflates the blocks it covers.
    class RUNTIME_API FPakArchive
    {
    public:

        // Null for a missing, truncated or malformed file.
        static TSharedPtr<FPakArchive> Open(FStringView NativeFilePath);

        // False for a missing entry or a block that fails its hash, and safe to call from any thread.
        bool ReadEntry(FStringView VirtualPath, TVector<uint8>& Out) const;

        // Clamped to the entry, so a range past its end succeeds with nothing in Out.
        bool ReadEntryRange(FStringView VirtualPath, int64 Offset, int64 Size, TVector<uint8>& Out) const;

        // The entry's bytes where they lie in the pak, unless any of it is compressed. The hashes are not checked, since that would read it all.
        Filesystem::FMappedFile MapEntry(FStringView VirtualPath) const;

        bool  HasEntry(FStringView VirtualPath) const;
        int64 EntrySize(FStringView VirtualPath) const;
        int32 NumEntries() const { return Entries.Num(); }

        // Unique top-level components such as "/Engine" and "/Game", one mount each.
        TVector<FString> GetTopLevelAliases() const;

        void ForEachEntry(const TFunction<void(FStringView, int64)>& Func) const;

        // Walks the entries below Prefix, leaving out Prefix itself.
        void ForEachEntryUnder(FStringView Prefix, const TFunction<void(FStringView, int64)>& Func) const;

    private:

        FPakArchive() = default;

        const FPakEntry* FindEntry(FStringView VirtualPath) const;
        bool CopyRange(const FPakEntry& Entry, int64 Offset, int64 Size, uint8* Dst) const;

        TSharedPtr<const Filesystem::FMappedFile> File;
        TVector<FPakBlock>                      Blocks;
        THashMap<FFixedString, FPakEntry>       Entries;
    };
}
