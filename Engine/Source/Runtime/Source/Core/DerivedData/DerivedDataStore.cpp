#include "RuntimePCH.h"
#include "DerivedDataStore.h"

#include "Containers/Algorithm.h"
#include "Core/Compression/Compression.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Profiler/Profile.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "GUID/GUID.h"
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
        constexpr FStringView kSharedExtension = ".ldd";
        constexpr FStringView kPackExtension   = ".ldp";
        constexpr uint64 kModuleSeed       = 0x4D4F44554C455631ull;
        constexpr int64  kNanosPerDay      = 24ll * 60 * 60 * 1000 * 1000 * 1000;

        constexpr uint32 kRecordMagic      = 0x5244444C; // 'LDDR'
        constexpr uint32 kIndexMagic       = 0x4944444C; // 'LDDI'
        constexpr int64  kPackBytes        = 32ll << 20;

        // Every run that stores anything leaves a pack behind, so small ones are joined once there are this many.
        constexpr int64  kSmallPackBytes   = 8ll << 20;
        constexpr int32  kMaxSmallPacks    = 8;

        // Packs are dropped by age, so an entry read from one this old is written again into the current one.
        constexpr int64  kRenewAfter       = 10 * kNanosPerDay;

        // A pack is records back to back, each a whole entry behind this header, then an index and a footer once it is finished.
        struct FRecordHeader
        {
            uint32 Magic;
            uint32 Size;
        };

        struct FIndexEntry
        {
            uint64 Key;
            uint32 Offset;
            uint32 Size;
        };

        struct FPackFooter
        {
            uint64 IndexHash;
            uint32 Count;
            uint32 Magic;
        };

        struct FEntryHeader
        {
            uint32 Magic;
            uint32 Version;
            uint64 Key;
        };
        static_assert(sizeof(FEntryHeader) == 16, "FEntryHeader is the on-disk prefix of every entry.");

        FString SharedEntryPath(const FString& Root, uint64 Key)
        {
            const FString Hex = *Format("{:016x}", Key);
            return FString(*Paths::Combine(Root, Hex.Mid(0, 2), Hex + FString(kSharedExtension)));
        }

        bool ReadIndex(const Filesystem::FFileHandle& File, int64 FileBytes, TVector<FIndexEntry>& OutRecords)
        {
            FPackFooter Footer;
            const int64 FooterAt = FileBytes - static_cast<int64>(sizeof(Footer));
            if (FooterAt < 0 || File.ReadAt(&Footer, sizeof(Footer), FooterAt) != sizeof(Footer) || Footer.Magic != kIndexMagic)
            {
                return false;
            }

            const int64 IndexBytes = static_cast<int64>(Footer.Count) * sizeof(FIndexEntry);
            if (IndexBytes > FooterAt)
            {
                return false;
            }
            OutRecords.SetNum(static_cast<int32>(Footer.Count));
            return File.ReadAt(OutRecords.GetData(), IndexBytes, FooterAt - IndexBytes) == IndexBytes
                && Hash::GetHash64(OutRecords.GetData(), IndexBytes, kModuleSeed) == Footer.IndexHash;
        }

        bool WriteIndex(Filesystem::FFileHandle& File, int64 RecordsEnd, const TVector<FIndexEntry>& Records)
        {
            const int64 IndexBytes = static_cast<int64>(Records.Num()) * sizeof(FIndexEntry);
            const FPackFooter Footer{ Hash::GetHash64(Records.GetData(), IndexBytes, kModuleSeed), static_cast<uint32>(Records.Num()), kIndexMagic };
            return File.WriteAt(Records.GetData(), IndexBytes, RecordsEnd) == IndexBytes
                && File.WriteAt(&Footer, sizeof(Footer), RecordsEnd + IndexBytes) == sizeof(Footer)
                && File.Truncate(RecordsEnd + IndexBytes + sizeof(Footer));
        }

        // Stops at the first record that is not whole, and returns where that is.
        int64 ScanRecords(const Filesystem::FFileHandle& File, int64 FileBytes, TVector<FIndexEntry>& OutRecords)
        {
            TVector64<uint8> Data;
            Data.SetNum(FileBytes);
            OutRecords.Reset();
            const int64 Read = Math::Max<int64>(File.ReadAt(Data.GetData(), FileBytes, 0), 0);

            int64 At = 0;
            for (;;)
            {
                FRecordHeader Record;
                FEntryHeader Entry;
                const int64 EntryAt = At + static_cast<int64>(sizeof(Record));
                if (EntryAt + static_cast<int64>(sizeof(Entry)) > Read)
                {
                    return At;
                }
                Memory::Memcpy(&Record, Data.GetData() + At, sizeof(Record));
                Memory::Memcpy(&Entry, Data.GetData() + EntryAt, sizeof(Entry));
                if (Record.Magic != kRecordMagic || Record.Size < sizeof(Entry) || EntryAt + Record.Size > Read || Entry.Magic != kMagic)
                {
                    return At;
                }
                OutRecords.Add({ Entry.Key, static_cast<uint32>(EntryAt), Record.Size });
                At = EntryAt + Record.Size;
            }
        }

        // A store holds the pack it writes open without sharing writes, so this fails while that lasts.
        Filesystem::FFileHandle OpenUnlessBeingWritten(const FString& Path)
        {
            return Filesystem::Open(Path, Filesystem::EAccess::ReadWrite, Filesystem::ECreateMode::OpenExisting, Filesystem::EShare::All);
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

    struct FDerivedDataStore::FPack
    {
        FString                 Path;
        Filesystem::FFileHandle File;
        int64                   Bytes       = 0;
        int64                   LastWritten = 0;
        // Only filled while this store is writing the pack.
        TVector<FIndexEntry>    Records;
    };

    FDerivedDataStore::FDerivedDataStore() = default;

    FDerivedDataStore::FDerivedDataStore(FString InDirectory)
    {
        SetDirectory(Move(InDirectory));
    }

    FDerivedDataStore::~FDerivedDataStore()
    {
        FinishCurrentPack();
    }

    void FDerivedDataStore::SetDirectory(FString InDirectory)
    {
        LUMINA_PROFILE_SCOPE();
        FinishCurrentPack();
        Spots.Reset();
        Packs.Reset();
        Directory = Move(InDirectory);

        if (!Directory.IsEmpty() && Filesystem::IsDirectory(Directory))
        {
            Filesystem::IterateDirectory(Directory, [this](const Filesystem::FDirectoryEntry& Entry)
            {
                if (Entry.IsFile() && Entry.GetExtension() == kPackExtension)
                {
                    OpenPack(FString(Entry.FullPath), Entry.LastModifyTime);
                }
            });
        }
    }

    void FDerivedDataStore::OpenPack(FString Path, int64 LastWritten)
    {
        TSharedPtr<FPack> Pack = MakeShared<FPack>();
        Pack->File = Filesystem::Open(Path, Filesystem::EAccess::Read, Filesystem::ECreateMode::OpenExisting, Filesystem::EShare::All, Filesystem::EHint::Random);
        if (!Pack->File.IsValid())
        {
            return;
        }
        Pack->Path = Move(Path);
        Pack->Bytes = Pack->File.Size();
        Pack->LastWritten = LastWritten;

        TVector<FIndexEntry> Records;
        if (!ReadIndex(Pack->File, Pack->Bytes, Records))
        {
            const int64 RecordsEnd = ScanRecords(Pack->File, Pack->Bytes, Records);
            if (Filesystem::FFileHandle Unfinished = OpenUnlessBeingWritten(Pack->Path))
            {
                WriteIndex(Unfinished, RecordsEnd, Records);
            }
        }

        Spots.Reserve(Spots.Num() + Records.Num());
        for (const FIndexEntry& Record : Records)
        {
            Spots.FindOrAdd(Record.Key) = FSpot{ Pack, Record.Offset, Record.Size };
        }
        Packs.Add(Move(Pack));
    }

    void FDerivedDataStore::FinishCurrentPack()
    {
        if (Current)
        {
            WriteIndex(Current->File, Current->Bytes, Current->Records);
            Current->Records = {};
            Current.reset();
        }
    }

    FDerivedDataStore::FSpot FDerivedDataStore::FindSpot(uint64 Key)
    {
        FReadScopeLock Lock(IndexMutex);
        const FSpot* Found = Spots.Find(Key);
        return Found != nullptr ? *Found : FSpot{};
    }

    bool FDerivedDataStore::Append(uint64 Key, const TVector<uint8>& File, const FPack* MovedFrom)
    {
        FScopeLock Lock(AppendMutex);
        if (const FSpot Held = FindSpot(Key); Held.Pack && Held.Pack.get() != MovedFrom)
        {
            return true;
        }

        const FRecordHeader Header{ kRecordMagic, static_cast<uint32>(File.Num()) };
        TVector<uint8> Record;
        Record.Reserve(sizeof(Header) + File.Num());
        Record.Append(reinterpret_cast<const uint8*>(&Header), sizeof(Header));
        Record.Append(File);

        if (Current && Current->Bytes + Record.Num() > kPackBytes)
        {
            FinishCurrentPack();
        }
        if (!Current)
        {
            TSharedPtr<FPack> Pack = MakeShared<FPack>();
            Pack->Path = Format("{}/{}{}", Directory, FGuid::New(), kPackExtension);
            Pack->LastWritten = PlatformTime::UtcNanoseconds();
            if (Filesystem::MakeParentDirectoryTree(Pack->Path))
            {
                Pack->File = Filesystem::Open(Pack->Path, Filesystem::EAccess::ReadWrite, Filesystem::ECreateMode::CreateNew, Filesystem::EShare::Read | Filesystem::EShare::Delete);
            }
            if (!Pack->File.IsValid())
            {
                return false;
            }
            FWriteScopeLock IndexLock(IndexMutex);
            Packs.Add(Pack);
            Current = Move(Pack);
        }

        // The size only moves on after a whole write, so a failed one is overwritten by the next.
        if (Current->File.WriteAt(Record.GetData(), Record.Num(), Current->Bytes) != Record.Num())
        {
            return false;
        }
        const FIndexEntry Written{ Key, static_cast<uint32>(Current->Bytes + sizeof(Header)), Header.Size };
        Current->Records.Add(Written);
        Current->Bytes += Record.Num();

        FWriteScopeLock IndexLock(IndexMutex);
        Spots.FindOrAdd(Key) = FSpot{ Current, Written.Offset, Written.Size };
        return true;
    }

    void FDerivedDataStore::SetSharedDirectory(FString InDirectory)
    {
        FScopeLock Lock(SharedMutex);
        SharedDirectory = Move(InDirectory);
    }

    FString FDerivedDataStore::GetSharedPath(uint64 Key)
    {
        FScopeLock Lock(SharedMutex);
        return SharedDirectory.IsEmpty() ? FString() : SharedEntryPath(SharedDirectory, Key);
    }

    bool FDerivedDataStore::WriteSharedEntry(const FString& Path, uint64 Key, const TVector<uint8>& File)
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
        if (const FSpot Spot = FindSpot(Key); Spot.Pack)
        {
            File.SetNum(static_cast<int32>(Spot.Size));
            if (Spot.Pack->File.ReadAt(File.GetData(), Spot.Size, Spot.Offset) == Spot.Size && DecodeEntry(Key, File, OutBytes))
            {
                if (PlatformTime::UtcNanoseconds() - Spot.Pack->LastWritten > kRenewAfter)
                {
                    Append(Key, File, Spot.Pack.get());
                }
                return true;
            }
            LOG_WARN("Derived data entry {:016x} in '{}' is damaged, so it will be rebuilt.", Key, Spot.Pack->Path);
            FWriteScopeLock Lock(IndexMutex);
            Spots.Remove(Key);
        }

        const FString SharedPath = GetSharedPath(Key);
        if (SharedPath.IsEmpty() || !Filesystem::IsFile(SharedPath) || !Filesystem::ReadFile(File, SharedPath) || !DecodeEntry(Key, File, OutBytes))
        {
            OutBytes.Reset();
            return false;
        }

        // The share may be slow or offline next time, so a hit is kept locally too.
        Append(Key, File);
        return true;
    }

    bool FDerivedDataStore::Store(uint64 Key, TSpan<const uint8> Bytes)
    {
        LUMINA_PROFILE_SCOPE();
        if (Directory.IsEmpty() || Key == 0)
        {
            return false;
        }

        const FString SharedPath = GetSharedPath(Key);
        if (FindSpot(Key).Pack && (SharedPath.IsEmpty() || Filesystem::IsFile(SharedPath)))
        {
            return true;
        }

        TVector<uint8> File;
        if (!EncodeEntry(Key, Bytes, File))
        {
            return false;
        }

        if (!SharedPath.IsEmpty() && !WriteSharedEntry(SharedPath, Key, File) && !bReportedReadOnlyShare.exchange(true))
        {
            LOG_WARN("Could not write '{}' to the shared derived data folder, so what is built now only reaches the local one.", SharedPath);
        }

        const bool bStored = Append(Key, File);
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

    bool FDerivedDataStore::RemovePack(const TSharedPtr<FPack>& Pack)
    {
        if (!OpenUnlessBeingWritten(Pack->Path) || !Filesystem::RemoveFile(Pack->Path))
        {
            return false;
        }

        FWriteScopeLock Lock(IndexMutex);
        Spots.RemoveAll([&Pack](const auto& Entry) { return Entry.Value.Pack == Pack; });
        Packs.Remove(Pack);
        return true;
    }

    void FDerivedDataStore::JoinSmallPacks()
    {
        TVector<TSharedPtr<FPack>> Small;
        TVector<TPair<uint64, FSpot>> Moving;
        {
            FReadScopeLock Lock(IndexMutex);
            for (const TSharedPtr<FPack>& Pack : Packs)
            {
                if (Pack->Bytes < kSmallPackBytes && OpenUnlessBeingWritten(Pack->Path))
                {
                    Small.Add(Pack);
                }
            }
            if (Small.Num() <= kMaxSmallPacks)
            {
                return;
            }
            for (const auto& [Key, Spot] : Spots)
            {
                if (Algo::Contains(Small, Spot.Pack))
                {
                    Moving.Add({ Key, Spot });
                }
            }
        }

        TVector<uint8> File;
        for (const auto& [Key, Spot] : Moving)
        {
            File.SetNum(static_cast<int32>(Spot.Size));
            if (Spot.Pack->File.ReadAt(File.GetData(), Spot.Size, Spot.Offset) == Spot.Size)
            {
                Append(Key, File, Spot.Pack.get());
            }
        }
        for (const TSharedPtr<FPack>& Pack : Small)
        {
            RemovePack(Pack);
        }
    }

    FDerivedDataPruneResult FDerivedDataStore::Prune(uint64 MaxBytes, int32 MaxIdleDays)
    {
        LUMINA_PROFILE_SCOPE();
        TVector<TSharedPtr<FPack>> NewestFirst;
        {
            FReadScopeLock Lock(IndexMutex);
            NewestFirst = Packs;
        }
        Algo::Sort(NewestFirst, [](const TSharedPtr<FPack>& A, const TSharedPtr<FPack>& B) { return A->LastWritten > B->LastWritten; });

        FDerivedDataPruneResult Result;
        bool bFull = false;
        const int64 Oldest = PlatformTime::UtcNanoseconds() - MaxIdleDays * kNanosPerDay;
        for (const TSharedPtr<FPack>& Pack : NewestFirst)
        {
            // Once one pack does not fit every older one goes too.
            bFull |= Pack->LastWritten < Oldest || Result.BytesKept + Pack->Bytes > MaxBytes;
            if (bFull && RemovePack(Pack))
            {
                ++Result.FilesRemoved;
                Result.BytesRemoved += Pack->Bytes;
                continue;
            }
            ++Result.FilesKept;
            Result.BytesKept += Pack->Bytes;
        }
        JoinSmallPacks();
        return Result;
    }
}
