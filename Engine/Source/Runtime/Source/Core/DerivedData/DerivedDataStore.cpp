#include "RuntimePCH.h"
#include "DerivedDataStore.h"

#include "Containers/Algorithm.h"
#include "Core/Compression/Compression.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Profiler/Profile.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Log/Log.h"
#include "Memory/Memcpy.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Time/PlatformTime.h"

namespace Lumina
{
    namespace
    {
        constexpr uint32 kMagic            = 0x5344444C; // 'LDDS'
        constexpr uint32 kVersion          = 1;
        constexpr int32  kCompressionLevel = 3;
        constexpr FStringView kExtension   = ".ldd";
        constexpr uint64 kModuleSeed       = 0x4D4F44554C455631ull;
        constexpr int64  kNanosPerDay      = 24ll * 60 * 60 * 1000 * 1000 * 1000;

        // Reads refresh an entry's age at most this often, so a warm start does not rewrite the time of every file.
        constexpr int64  kTouchInterval    = kNanosPerDay / 2;

        struct FEntryHeader
        {
            uint32 Magic;
            uint32 Version;
            uint64 Key;
        };
        static_assert(sizeof(FEntryHeader) == 16, "FEntryHeader is the on-disk prefix of every entry.");

        FString EntryPath(const FString& Root, uint64 Key)
        {
            const FString Hex = *Format("{:016x}", Key);
            return FString(*Paths::Combine(Root, Hex.Mid(0, 2), Hex + FString(kExtension)));
        }

        bool EncodeEntry(uint64 Key, TSpan<const uint8> Bytes, TVector<uint8>& OutFile)
        {
            TVector<uint8> Frame;
            if (!Compression::CompressZstd(TSpan64<const uint8>(Bytes.GetData(), Bytes.Num()), kCompressionLevel, Frame))
            {
                return false;
            }

            const FEntryHeader Header{ kMagic, kVersion, Key };
            OutFile.Reserve(sizeof(Header) + Frame.Num());
            OutFile.Append(reinterpret_cast<const uint8*>(&Header), sizeof(Header));
            OutFile.Append(Frame);
            return true;
        }

        bool DecodeEntry(uint64 Key, const TVector<uint8>& File, TVector<uint8>& OutBytes)
        {
            FEntryHeader Header;
            if (static_cast<size_t>(File.Num()) < sizeof(Header))
            {
                return false;
            }
            Memory::Memcpy(&Header, File.GetData(), sizeof(Header));
            if (Header.Magic != kMagic || Header.Version != kVersion || Header.Key != Key)
            {
                return false;
            }

            const TSpan64<const uint8> Frame(File.GetData() + sizeof(Header), File.Num() - sizeof(Header));
            const int64 Size = Compression::GetZstdDecompressedSize(Frame);
            if (Size < 0 || Size > TNumericLimits<int32>::Max())
            {
                return false;
            }
            OutBytes.SetNum(static_cast<int32>(Size));
            return Compression::DecompressZstd(Frame, TSpan64<uint8>(OutBytes.GetData(), Size));
        }
    }

    void FDerivedDataStore::SetSharedDirectory(FString InDirectory)
    {
        FScopeLock Lock(SharedMutex);
        SharedDirectory = Move(InDirectory);
    }

    FString FDerivedDataStore::GetSharedDirectory()
    {
        FScopeLock Lock(SharedMutex);
        return SharedDirectory;
    }

    bool FDerivedDataStore::WriteEntry(const FString& Path, uint64 Key, const TVector<uint8>& File)
    {
        FScopeLock Lock(WriteLocks[Key % kWriteLocks]);
        return Filesystem::IsFile(Path) || (Filesystem::MakeParentDirectoryTree(Path) && Filesystem::AtomicWriteFile(Path, File));
    }

    bool FDerivedDataStore::Load(uint64 Key, TVector<uint8>& OutBytes)
    {
        LUMINA_PROFILE_SCOPE();
        if (Directory.IsEmpty() || Key == 0)
        {
            return false;
        }

        TVector<uint8> File;
        const FString Path = EntryPath(Directory, Key);
        if (const Filesystem::FFileStat Stat = Filesystem::Stat(Path); Stat.bValid && Filesystem::ReadFile(File, Path))
        {
            if (DecodeEntry(Key, File, OutBytes))
            {
                if (PlatformTime::UtcNanoseconds() - Stat.LastModifyTime > kTouchInterval)
                {
                    Filesystem::Touch(Path);
                }
                return true;
            }
            LOG_WARN("Derived data entry '{}' is damaged, so it was deleted and will be rebuilt.", Path);
            Filesystem::RemoveFile(Path);
        }

        const FString Shared = GetSharedDirectory();
        const FString SharedPath = Shared.IsEmpty() ? FString() : EntryPath(Shared, Key);
        if (Shared.IsEmpty() || !Filesystem::IsFile(SharedPath) || !Filesystem::ReadFile(File, SharedPath) || !DecodeEntry(Key, File, OutBytes))
        {
            OutBytes.Reset();
            return false;
        }

        // The share may be slow or offline next time, so a hit is kept locally too.
        WriteEntry(Path, Key, File);
        return true;
    }

    bool FDerivedDataStore::Store(uint64 Key, TSpan<const uint8> Bytes)
    {
        LUMINA_PROFILE_SCOPE();
        if (Directory.IsEmpty() || Key == 0)
        {
            return false;
        }

        const FString Path = EntryPath(Directory, Key);
        const FString Shared = GetSharedDirectory();
        const FString SharedPath = Shared.IsEmpty() ? FString() : EntryPath(Shared, Key);
        if (Filesystem::IsFile(Path) && (Shared.IsEmpty() || Filesystem::IsFile(SharedPath)))
        {
            return true;
        }

        TVector<uint8> File;
        if (!EncodeEntry(Key, Bytes, File))
        {
            return false;
        }

        if (!Shared.IsEmpty() && !WriteEntry(SharedPath, Key, File) && !bReportedReadOnlyShare.exchange(true))
        {
            LOG_WARN("The shared derived data folder '{}' is not writable, so compiles only reach the local one.", Shared);
        }

        const bool bStored = WriteEntry(Path, Key, File);
        if (!bStored && !bReportedUnwritable.exchange(true))
        {
            LOG_WARN("Could not write to the derived data folder '{}', so what is built now is built again next time.", Directory);
        }
        return bStored;
    }

    bool FDerivedDataStore::Load(uint64 Key, FDerivedShaders& OutShaders)
    {
        TVector<uint8> Index;
        if (!Load(Key, Index))
        {
            return false;
        }

        TVector<uint64> ModuleKeys;
        FMemoryReader Reader(Index);
        Reader << OutShaders.Meta;
        Reader << ModuleKeys;
        if (Reader.HasError())
        {
            return false;
        }

        OutShaders.Modules.Reset();
        for (const uint64 ModuleKey : ModuleKeys)
        {
            TVector<uint8> Bytes;
            if (!Load(ModuleKey, Bytes) || Bytes.Num() % sizeof(uint32) != 0)
            {
                return false;
            }
            TVector<uint32>& Module = OutShaders.Modules.EmplaceGetRef();
            Module.SetNum(Bytes.Num() / sizeof(uint32));
            Memory::Memcpy(Module.GetData(), Bytes.GetData(), Bytes.Num());
        }
        return true;
    }

    bool FDerivedDataStore::Store(uint64 Key, const FDerivedShaders& Shaders)
    {
        TVector<uint64> ModuleKeys;
        for (const TVector<uint32>& Module : Shaders.Modules)
        {
            const TSpan<const uint8> Bytes(reinterpret_cast<const uint8*>(Module.GetData()), Module.Num() * sizeof(uint32));
            const uint64 ModuleKey = Hash::GetHash64(Bytes.GetData(), Bytes.Num(), kModuleSeed);
            if (!Store(ModuleKey, Bytes))
            {
                return false;
            }
            ModuleKeys.Add(ModuleKey);
        }

        TVector<uint8> Index;
        FMemoryWriter Writer(Index);
        Writer << const_cast<TVector<uint8>&>(Shaders.Meta);
        Writer << ModuleKeys;
        return Store(Key, Index);
    }

    FDerivedDataPruneResult FDerivedDataStore::Prune(uint64 MaxBytes, int32 MaxIdleDays) const
    {
        LUMINA_PROFILE_SCOPE();
        struct FEntry
        {
            FString Path;
            int64   LastUsed;
            uint64  Size;
        };

        TVector<FEntry> Entries;
        if (!Directory.IsEmpty() && Filesystem::IsDirectory(Directory))
        {
            Filesystem::IterateDirectoryRecursive(Directory, [&Entries](const Filesystem::FDirectoryEntry& Entry)
            {
                // Anywhere in the name, so a write that a crash cut short is cleaned up as well.
                if (Entry.IsFile() && Entry.Name.Find(kExtension) != Constants::kIndexNone)
                {
                    Entries.Add({ FString(Entry.FullPath), Entry.LastModifyTime, Entry.Size });
                }
            });
        }
        Algo::Sort(Entries, [](const FEntry& A, const FEntry& B) { return A.LastUsed > B.LastUsed; });

        FDerivedDataPruneResult Result;
        bool bFull = false;
        const int64 Oldest = PlatformTime::UtcNanoseconds() - MaxIdleDays * kNanosPerDay;
        for (const FEntry& Entry : Entries)
        {
            // Newest first, so once one entry does not fit every older one goes too.
            bFull |= Entry.LastUsed < Oldest || Result.BytesKept + Entry.Size > MaxBytes;
            if (bFull && Filesystem::RemoveFile(Entry.Path))
            {
                ++Result.FilesRemoved;
                Result.BytesRemoved += Entry.Size;
                continue;
            }
            ++Result.FilesKept;
            Result.BytesKept += Entry.Size;
        }
        return Result;
    }
}
