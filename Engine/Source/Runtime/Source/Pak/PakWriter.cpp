#include "RuntimePCH.h"
#include "PakWriter.h"
#include <fstream>
#include "miniz.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Core/Profiler/Profile.h"
#include "TaskSystem/TaskSystem.h"
#include "Log/Log.h"

namespace Lumina
{
    bool FPakWriter::AddEntry(FStringView VirtualPath, TSpan<const uint8> Data)
    {
        return AddEntry(VirtualPath, TVector<uint8>(Data.begin(), Data.end()));
    }

    bool FPakWriter::AddEntry(FStringView VirtualPath, FStringView Data)
    {
        return AddEntry(VirtualPath, TSpan<const uint8>(reinterpret_cast<const uint8*>(Data.GetData()), Data.Len()));
    }

    bool FPakWriter::AddEntry(FStringView VirtualPath, TVector<uint8>&& Data, bool bPrecompressed)
    {
        FFixedString Key(VirtualPath.GetData(), VirtualPath.Len());

        if (!SeenPaths.TryAdd(Key))
        {
            // Silently de-dup; dependency walker can revisit assets via different paths.
            return false;
        }

        FPendingEntry Pending;
        Pending.VirtualPath    = Move(Key);
        Pending.Data           = Move(Data);
        Pending.bPrecompressed = bPrecompressed;
        TotalDataSize += Pending.Data.Num();
        Entries.Emplace(Move(Pending));
        return true;
    }

    void FPakWriter::GetEntryPaths(TVector<FFixedString>& OutPaths) const
    {
        OutPaths.Reset();
        OutPaths.Reserve(Entries.Num());
        for (const FPendingEntry& Entry : Entries)
        {
            OutPaths.Add(Entry.VirtualPath);
        }
    }

    bool FPakWriter::Finalize(FStringView NativeFilePath)
    {
        LUMINA_PROFILE_SCOPE();

        std::ofstream File(*FString(NativeFilePath.GetData(), NativeFilePath.Len()), std::ios::binary | std::ios::trunc);
        if (!File)
        {
            LOG_ERROR("FPakWriter: cannot open '{}' for write", *FString(NativeFilePath.GetData(), NativeFilePath.Len()));
            return false;
        }

        // The header is written again at the end, once the table's offset and block count are known.
        FPakHeader Header{};
        Header.Magic      = PAK_MAGIC;
        Header.Version    = PAK_VERSION;
        Header.EntryCount = (uint32)Entries.Num();

        File.write(reinterpret_cast<const char*>(&Header), sizeof(Header));

        struct FEncoded
        {
            // Empty for an entry whose blocks are all stored, which is written from its own bytes.
            TVector<uint8>      Bytes;
            TVector<FPakBlock>  Blocks;
        };

        TVector<uint64> Offsets;
        TVector<FPakBlock> Blocks;
        Offsets.Reserve(Entries.Num());
        int64 TotalCompressed = 0;

        // Encoded in parallel batches and written in order, so the file is deterministic and only one batch of output is held at once.
        constexpr int32 kBatchSize = 512;
        TVector<FEncoded> Batch;
        for (int32 First = 0; First < Entries.Num(); First += kBatchSize)
        {
            const int32 Count = Math::Min(kBatchSize, Entries.Num() - First);
            Batch.Reset();
            Batch.SetNum(Count);

            Jobs::ParallelFor((uint32)Count, [&](uint32 i)
            {
                const FPendingEntry& Entry = Entries[First + i];
                FEncoded& Out = Batch[i];
                const int64 Original = Entry.Data.Num();
                const bool bDeflate = !Entry.bPrecompressed && static_cast<size_t>(Original) >= PAK_COMPRESSION_MIN_SIZE;

                Out.Blocks.SetNum(PakBlockCount(Original));
                TVector<uint8> Deflated;
                if (bDeflate)
                {
                    Deflated.SetNum(IntCastChecked<int32>(mz_compressBound((mz_ulong)PAK_BLOCK_SIZE)));
                    Out.Bytes.Reserve(Entry.Data.Num());
                }

                uint32 End = 0;
                for (int32 Block = 0; Block < Out.Blocks.Num(); ++Block)
                {
                    const uint8* Raw = Entry.Data.GetData() + Block * PAK_BLOCK_SIZE;
                    const int64 RawBytes = Math::Min<int64>(PAK_BLOCK_SIZE, Original - Block * PAK_BLOCK_SIZE);
                    const uint8* Stored = Raw;
                    int64 StoredBytes = RawBytes;

                    if (bDeflate)
                    {
                        // A block that deflate cannot shrink is kept raw, which is also how the reader tells the two apart.
                        mz_ulong OutLen = (mz_ulong)Deflated.Num();
                        if (mz_compress2(Deflated.GetData(), &OutLen, Raw, (mz_ulong)RawBytes, MZ_DEFAULT_COMPRESSION) == MZ_OK && OutLen < (mz_ulong)RawBytes)
                        {
                            Stored = Deflated.GetData();
                            StoredBytes = OutLen;
                        }
                        Out.Bytes.Append(Stored, static_cast<int32>(StoredBytes));
                    }

                    End += static_cast<uint32>(StoredBytes);
                    Out.Blocks[Block].Hash = Hash::XXHash::GetHash64(Stored, static_cast<size_t>(StoredBytes));
                    Out.Blocks[Block].End  = End;
                }
            }, 1);

            for (int32 i = 0; i < Count; ++i)
            {
                const TVector<uint8>& Bytes = Batch[i].Bytes.IsEmpty() ? Entries[First + i].Data : Batch[i].Bytes;

                constexpr char Padding[PAK_ENTRY_ALIGNMENT] = {};
                const uint64 Unaligned = (uint64)File.tellp();
                const uint64 Offset = Math::AlignUp(Unaligned, PAK_ENTRY_ALIGNMENT);
                File.write(Padding, (std::streamsize)(Offset - Unaligned));

                Offsets.Add(Offset);
                if (!Bytes.IsEmpty())
                {
                    File.write(reinterpret_cast<const char*>(Bytes.GetData()), Bytes.Num());
                }

                TotalCompressed += Bytes.Num();
                Blocks.Append(Batch[i].Blocks);
            }
        }

        const uint64 TocOffset = (uint64)File.tellp();
        for (int32 i = 0; i < Entries.Num(); ++i)
        {
            const FPendingEntry& Entry = Entries[i];
            const uint32 PathLen = (uint32)Entry.VirtualPath.Len();
            const uint64 Size = (uint64)Entry.Data.Num();

            File.write(reinterpret_cast<const char*>(&PathLen), sizeof(PathLen));
            File.write(*Entry.VirtualPath, PathLen);
            File.write(reinterpret_cast<const char*>(&Offsets[i]), sizeof(uint64));
            File.write(reinterpret_cast<const char*>(&Size), sizeof(Size));
        }

        if (!Blocks.IsEmpty())
        {
            File.write(reinterpret_cast<const char*>(Blocks.GetData()), (std::streamsize)Blocks.Num() * sizeof(FPakBlock));
        }

        Header.TocOffset  = TocOffset;
        Header.BlockCount = (uint32)Blocks.Num();
        File.seekp(0);
        File.write(reinterpret_cast<const char*>(&Header), sizeof(Header));

        if (!File.good())
        {
            LOG_ERROR("FPakWriter: write failed for '{}'", *FString(NativeFilePath.GetData(), NativeFilePath.Len()));
            return false;
        }

        const double Ratio = TotalDataSize > 0
            ? (double)TotalCompressed / (double)TotalDataSize
            : 1.0;

        LOG_INFO("FPakWriter: wrote '{}' ({} entries, {} -> {} bytes, ratio {:.2f}, TOC at {})",
            *FString(NativeFilePath.GetData(), NativeFilePath.Len()),
            Entries.Num(), TotalDataSize, TotalCompressed, Ratio, TocOffset);
        return true;
    }
}
