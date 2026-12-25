#include "RuntimePCH.h"
#include "PakArchive.h"
#include "miniz.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Log/Log.h"
#include "Memory/Memcpy.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    namespace
    {
        // Bounds checked, so a truncated pak fails cleanly.
        template<typename T>
        bool ReadPOD(const uint8* Data, int64 Size, int64& Offset, T& Out)
        {
            if (Offset < 0 || Offset + static_cast<int64>(sizeof(T)) > Size)
            {
                return false;
            }
            Memory::Memcpy(&Out, Data + Offset, sizeof(T));
            Offset += static_cast<int64>(sizeof(T));
            return true;
        }

        FString TopLevelOf(FStringView Path)
        {
            if (Path.IsEmpty() || Path[0] != '/')
            {
                return FString();
            }
            const int32 Second = Path.Find('/', 1);
            return Second == Constants::kIndexNone
                ? FString(Path.GetData(), Path.Len())
                : FString(Path.GetData(), Path.GetData() + Second);
        }

        uint64 HashOf(TSpan64<const uint8> Bytes)
        {
            return Hash::XXHash::GetHash64(Bytes.GetData(), static_cast<size_t>(Bytes.Num()));
        }
    }

    TSharedPtr<FPakArchive> FPakArchive::Open(FStringView NativeFilePath)
    {
        // Native IO, since a pak is opened before any mount exists.
        TSharedPtr<FPakArchive> Archive(new FPakArchive{});
        Archive->File = MakeShared<Filesystem::FMappedFile>(Filesystem::FMappedFile::OpenRead(NativeFilePath));
        if (!Archive->File->IsValid() || Archive->File->Size() < static_cast<int64>(sizeof(FPakHeader)))
        {
            LOG_ERROR("FPakArchive: '{}' is missing or too small to be a pak", NativeFilePath);
            return nullptr;
        }

        const uint8* Data = Archive->File->Data();
        const int64 Size = Archive->File->Size();

        FPakHeader Header{};
        int64 Cursor = 0;
        ReadPOD(Data, Size, Cursor, Header);

        if (Header.Magic != PAK_MAGIC)
        {
            LOG_ERROR("FPakArchive: bad magic 0x{:08X} (expected 0x{:08X})", Header.Magic, PAK_MAGIC);
            return nullptr;
        }
        if (Header.Version != PAK_VERSION)
        {
            LOG_ERROR("FPakArchive: '{}' is version {} and this build reads version {}, so the project needs packaging again",
                NativeFilePath, Header.Version, PAK_VERSION);
            return nullptr;
        }
        if (Header.TocOffset < sizeof(FPakHeader) || Header.TocOffset >= static_cast<uint64>(Size))
        {
            LOG_ERROR("FPakArchive: TOC offset {} is outside the file ({} bytes)", Header.TocOffset, Size);
            return nullptr;
        }

        const int64 TocOffset = static_cast<int64>(Header.TocOffset);
        Cursor = TocOffset;

        // Each record is at least its fixed fields, so a count the table could not hold is caught before it allocates.
        constexpr int64 MinEntryBytes = sizeof(uint32) + sizeof(uint64) * 2;
        const int64 TocBytes = Size - TocOffset;
        if (Header.EntryCount > TocBytes / MinEntryBytes || Header.BlockCount > TocBytes / static_cast<int64>(sizeof(FPakBlock)))
        {
            LOG_ERROR("FPakArchive: TOC claims {} entries and {} blocks, more than its {} bytes can hold",
                Header.EntryCount, Header.BlockCount, TocBytes);
            return nullptr;
        }

        Archive->Entries.Reserve(static_cast<int32>(Header.EntryCount));

        int64 NextBlock = 0;
        int64 TotalUncompressed = 0;
        for (uint32 i = 0; i < Header.EntryCount; ++i)
        {
            uint32 PathLen = 0;
            uint64 Offset = 0;
            uint64 EntryBytes = 0;
            if (!ReadPOD(Data, Size, Cursor, PathLen) || PathLen > Size - Cursor)
            {
                LOG_ERROR("FPakArchive: TOC entry {} path read failed", i);
                return nullptr;
            }

            FFixedString Path(reinterpret_cast<const char*>(Data + Cursor), PathLen);
            Cursor += PathLen;

            if (!ReadPOD(Data, Size, Cursor, Offset) || !ReadPOD(Data, Size, Cursor, EntryBytes))
            {
                LOG_ERROR("FPakArchive: TOC entry {} fields read failed", i);
                return nullptr;
            }

            // An entry is handed out as one int32-counted buffer, and its bytes sit between the header and the TOC.
            if (EntryBytes > static_cast<uint64>(TNumericLimits<int32>::Max()) || Offset < sizeof(FPakHeader) || Offset > Header.TocOffset)
            {
                LOG_ERROR("FPakArchive: entry '{}' is outside the file (offset={}, size={})", Path, Offset, EntryBytes);
                return nullptr;
            }

            FPakEntry Entry;
            Entry.Offset     = static_cast<int64>(Offset);
            Entry.Size       = static_cast<int32>(EntryBytes);
            Entry.FirstBlock = static_cast<int32>(NextBlock);

            NextBlock += PakBlockCount(Entry.Size);
            if (NextBlock > Header.BlockCount)
            {
                LOG_ERROR("FPakArchive: entry '{}' needs more blocks than the {} the pak holds", Path, Header.BlockCount);
                return nullptr;
            }

            TotalUncompressed += Entry.Size;
            Archive->Entries.TryAdd(Move(Path), Entry);
        }

        if (NextBlock != Header.BlockCount)
        {
            LOG_ERROR("FPakArchive: the block table holds {} blocks and the entries need {}", Header.BlockCount, NextBlock);
            return nullptr;
        }
        if (NextBlock * static_cast<int64>(sizeof(FPakBlock)) > Size - Cursor)
        {
            LOG_ERROR("FPakArchive: the block table runs past the end of the file, so the pak is truncated");
            return nullptr;
        }

        Archive->Blocks.SetNum(static_cast<int32>(NextBlock));
        if (NextBlock > 0)
        {
            Memory::Memcpy(Archive->Blocks.GetData(), Data + Cursor, static_cast<size_t>(NextBlock) * sizeof(FPakBlock));
        }

        // Checked once here, so a read never has to doubt where a block's bytes lie.
        for (const auto& [Path, Entry] : Archive->Entries)
        {
            uint32 Begin = 0;
            for (int32 Block = 0; Block < PakBlockCount(Entry.Size); ++Block)
            {
                const uint32 End = Archive->Blocks[Entry.FirstBlock + Block].End;
                const int64 BlockBytes = Math::Min<int64>(PAK_BLOCK_SIZE, Entry.Size - Block * PAK_BLOCK_SIZE);
                if (End <= Begin || End - Begin > BlockBytes || Entry.Offset + End > TocOffset)
                {
                    LOG_ERROR("FPakArchive: entry '{}' has a malformed block {} (begin={}, end={})", Path, Block, Begin, End);
                    return nullptr;
                }
                Begin = End;
            }
        }

        LOG_INFO("FPakArchive: opened '{}' ({} entries, {} bytes on disk, {} bytes uncompressed)",
            NativeFilePath, Header.EntryCount, Size, TotalUncompressed);

        return Archive;
    }

    const FPakEntry* FPakArchive::FindEntry(FStringView VirtualPath) const
    {
        return Entries.Find(FFixedString(VirtualPath.GetData(), VirtualPath.Len()));
    }

    bool FPakArchive::CopyRange(const FPakEntry& Entry, int64 Offset, int64 Size, uint8* Dst) const
    {
        const uint8* EntryData = File->Data() + Entry.Offset;
        TVector<uint8> Whole;

        for (int64 Block = Offset / PAK_BLOCK_SIZE; Size > 0; ++Block)
        {
            const int64 BlockStart = Block * PAK_BLOCK_SIZE;
            const int64 BlockBytes = Math::Min<int64>(PAK_BLOCK_SIZE, Entry.Size - BlockStart);
            const int32 Index      = Entry.FirstBlock + static_cast<int32>(Block);
            const uint32 Begin     = Block == 0 ? 0u : Blocks[Index - 1].End;
            const TSpan64<const uint8> Stored(EntryData + Begin, Blocks[Index].End - Begin);

            if (HashOf(Stored) != Blocks[Index].Hash)
            {
                LOG_ERROR("FPakArchive: block {} of an entry at offset {} fails its hash, so the pak is corrupt", Block, Entry.Offset);
                return false;
            }

            const int64 Skip = Math::Max<int64>(0, Offset - BlockStart);
            const int64 Take = Math::Min(BlockBytes - Skip, Size);

            if (Stored.Num() == BlockBytes)
            {
                Memory::Memcpy(Dst, Stored.GetData() + Skip, static_cast<size_t>(Take));
            }
            else
            {
                // A read covering the whole block inflates straight into the caller's buffer.
                uint8* Target = Dst;
                if (Take != BlockBytes)
                {
                    Whole.SetNum(static_cast<int32>(BlockBytes));
                    Target = Whole.GetData();
                }

                const size_t Inflated = tinfl_decompress_mem_to_mem(Target, static_cast<size_t>(BlockBytes),
                    Stored.GetData(), static_cast<size_t>(Stored.Num()), TINFL_FLAG_PARSE_ZLIB_HEADER);
                if (Inflated != static_cast<size_t>(BlockBytes))
                {
                    LOG_ERROR("FPakArchive: block {} of an entry at offset {} did not inflate to {} bytes", Block, Entry.Offset, BlockBytes);
                    return false;
                }

                if (Target != Dst)
                {
                    Memory::Memcpy(Dst, Target + Skip, static_cast<size_t>(Take));
                }
            }

            Dst  += Take;
            Size -= Take;
        }
        return true;
    }

    bool FPakArchive::ReadEntry(FStringView VirtualPath, TVector<uint8>& Out) const
    {
        return ReadEntryRange(VirtualPath, 0, TNumericLimits<int32>::Max(), Out);
    }

    bool FPakArchive::ReadEntryRange(FStringView VirtualPath, int64 Offset, int64 Size, TVector<uint8>& Out) const
    {
        Out.Reset();

        const FPakEntry* Entry = FindEntry(VirtualPath);
        if (Entry == nullptr)
        {
            return false;
        }
        if (Offset < 0 || Size <= 0 || Offset >= Entry->Size)
        {
            return true;
        }

        Out.SetNum(static_cast<int32>(Math::Min<int64>(Size, Entry->Size - Offset)));
        if (!CopyRange(*Entry, Offset, Out.Num(), Out.GetData()))
        {
            Out.Reset();
            return false;
        }
        return true;
    }

    Filesystem::FMappedFile FPakArchive::MapEntry(FStringView VirtualPath) const
    {
        const FPakEntry* Entry = FindEntry(VirtualPath);
        if (Entry == nullptr || Entry->Size == 0)
        {
            return {};
        }

        // Blocks only ever shrink, so an entry whose last block ends at its full size has none compressed.
        const uint32 StoredBytes = Blocks[Entry->FirstBlock + PakBlockCount(Entry->Size) - 1].End;
        if (StoredBytes != static_cast<uint32>(Entry->Size))
        {
            return {};
        }
        return Filesystem::FMappedFile::Section(File, Entry->Offset, Entry->Size);
    }

    bool FPakArchive::HasEntry(FStringView VirtualPath) const
    {
        return FindEntry(VirtualPath) != nullptr;
    }

    int64 FPakArchive::EntrySize(FStringView VirtualPath) const
    {
        const FPakEntry* Entry = FindEntry(VirtualPath);
        return Entry == nullptr ? 0 : Entry->Size;
    }

    TVector<FString> FPakArchive::GetTopLevelAliases() const
    {
        TVector<FString> Out;
        for (const auto& [Key, Entry] : Entries)
        {
            FString Alias = TopLevelOf(FStringView(Key.GetData(), Key.Len()));
            if (!Alias.IsEmpty() && !Algo::Contains(Out, Alias))
            {
                Out.Add(Move(Alias));
            }
        }
        return Out;
    }

    void FPakArchive::ForEachEntry(const TFunction<void(FStringView, int64)>& Func) const
    {
        for (const auto& [Key, Entry] : Entries)
        {
            Func(FStringView(Key.GetData(), Key.Len()), Entry.Size);
        }
    }

    void FPakArchive::ForEachEntryUnder(FStringView Prefix, const TFunction<void(FStringView, int64)>& Func) const
    {
        for (const auto& [Key, Entry] : Entries)
        {
            FStringView KeyView(Key.GetData(), Key.Len());
            if (KeyView == Prefix)
            {
                continue;
            }
            if (KeyView.Len() > Prefix.Len()
                && KeyView.StartsWith(Prefix)
                && KeyView[Prefix.Len()] == '/')
            {
                Func(KeyView, Entry.Size);
            }
        }
    }
}
