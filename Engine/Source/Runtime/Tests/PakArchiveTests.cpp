#include <gtest/gtest.h>
#include "Containers/StringFormat.h"
#include "Containers/Vector.h"
#include "FileSystem/PakFileSystem.h"
#include "GUID/GUID.h"
#include "Pak/PakArchive.h"
#include "Pak/PakWriter.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

using namespace Lumina;

namespace
{
    class PakArchiveTest : public ::testing::Test
    {
    protected:

        void SetUp() override
        {
            Root = Filesystem::GetTempDirectory();
            while (!Root.IsEmpty() && (Root.Last() == '/' || Root.Last() == '\\'))
            {
                Root.LeftChopInline(1);
            }

            Root.Append(Format("/LuminaPakTests_{}", FGuid::New()));
            ASSERT_TRUE(Filesystem::MakeDirectoryTree(Root));
            PakPath = Root + "/Test.pak";
        }

        void TearDown() override
        {
            Filesystem::RemoveTree(Root);
        }

        // Repeats every few bytes, so deflate shrinks it to almost nothing.
        static TVector<uint8> Compressible(int32 Count)
        {
            TVector<uint8> Bytes;
            Bytes.SetNum(Count);
            for (int32 i = 0; i < Count; ++i)
            {
                Bytes[i] = static_cast<uint8>((i / 7) % 13);
            }
            return Bytes;
        }

        // A xorshift stream, which deflate cannot shrink and the writer therefore stores.
        static TVector<uint8> Incompressible(int32 Count)
        {
            TVector<uint8> Bytes;
            Bytes.SetNum(Count);
            uint32 State = 0x9E3779B9u;
            for (int32 i = 0; i < Count; ++i)
            {
                State ^= State << 13;
                State ^= State >> 17;
                State ^= State << 5;
                Bytes[i] = static_cast<uint8>(State >> 11);
            }
            return Bytes;
        }

        static TSpan<const uint8> SpanOf(const TVector<uint8>& Bytes)
        {
            return TSpan<const uint8>(Bytes.GetData(), Bytes.Num());
        }

        static bool SameBytes(const TVector<uint8>& Read, const TVector<uint8>& Source, int64 Offset)
        {
            for (int32 i = 0; i < Read.Num(); ++i)
            {
                if (Read[i] != Source[static_cast<int32>(Offset) + i])
                {
                    return false;
                }
            }
            return true;
        }

        FString Root;
        FString PakPath;
    };

    constexpr int32 kThreeAndABitBlocks = static_cast<int32>(PAK_BLOCK_SIZE) * 3 + 4321;
}

TEST_F(PakArchiveTest, EntriesOfEveryShapeRoundTrip)
{
    const TVector<uint8> Deflated = Compressible(kThreeAndABitBlocks);
    const TVector<uint8> Stored   = Incompressible(kThreeAndABitBlocks);
    const TVector<uint8> OneBlock = Compressible(static_cast<int32>(PAK_BLOCK_SIZE));
    const TVector<uint8> Tiny     = Compressible(40);

    FPakWriter Writer;
    ASSERT_TRUE(Writer.AddEntry("/Game/Deflated.bin", SpanOf(Deflated)));
    ASSERT_TRUE(Writer.AddEntry("/Game/Stored.bin", SpanOf(Stored)));
    ASSERT_TRUE(Writer.AddEntry("/Game/OneBlock.bin", SpanOf(OneBlock)));
    ASSERT_TRUE(Writer.AddEntry("/Engine/Tiny.bin", SpanOf(Tiny)));
    ASSERT_TRUE(Writer.AddEntry("/Engine/Empty.bin", TSpan<const uint8>()));
    ASSERT_TRUE(Writer.AddEntry("/Game/Precompressed.bin", TVector<uint8>(Deflated), true));
    ASSERT_TRUE(Writer.Finalize(PakPath));

    // The deflated entries make the file far smaller than the bytes it carries.
    EXPECT_LT(Filesystem::FileSize(PakPath), static_cast<int64>(kThreeAndABitBlocks) * 3);

    const TSharedPtr<FPakArchive> Archive = FPakArchive::Open(PakPath);
    ASSERT_TRUE(Archive != nullptr);
    EXPECT_EQ(Archive->NumEntries(), 6);
    EXPECT_EQ(Archive->GetTopLevelAliases().Num(), 2);
    EXPECT_EQ(Archive->EntrySize("/Game/Stored.bin"), kThreeAndABitBlocks);

    TVector<uint8> Read;
    ASSERT_TRUE(Archive->ReadEntry("/Game/Deflated.bin", Read));
    EXPECT_TRUE(Read == Deflated);
    ASSERT_TRUE(Archive->ReadEntry("/Game/Stored.bin", Read));
    EXPECT_TRUE(Read == Stored);
    ASSERT_TRUE(Archive->ReadEntry("/Game/OneBlock.bin", Read));
    EXPECT_TRUE(Read == OneBlock);
    ASSERT_TRUE(Archive->ReadEntry("/Engine/Tiny.bin", Read));
    EXPECT_TRUE(Read == Tiny);
    ASSERT_TRUE(Archive->ReadEntry("/Game/Precompressed.bin", Read));
    EXPECT_TRUE(Read == Deflated);

    ASSERT_TRUE(Archive->ReadEntry("/Engine/Empty.bin", Read));
    EXPECT_TRUE(Read.IsEmpty());
    EXPECT_TRUE(Archive->HasEntry("/Engine/Empty.bin"));

    EXPECT_FALSE(Archive->ReadEntry("/Game/Missing.bin", Read));
    EXPECT_FALSE(Archive->HasEntry("/Game/Missing.bin"));
}

TEST_F(PakArchiveTest, RangedReadsCrossBlockEdges)
{
    const TVector<uint8> Deflated = Compressible(kThreeAndABitBlocks);
    const TVector<uint8> Stored   = Incompressible(kThreeAndABitBlocks);

    FPakWriter Writer;
    ASSERT_TRUE(Writer.AddEntry("/Game/Deflated.bin", SpanOf(Deflated)));
    ASSERT_TRUE(Writer.AddEntry("/Game/Stored.bin", SpanOf(Stored)));
    ASSERT_TRUE(Writer.Finalize(PakPath));

    const TSharedPtr<FPakArchive> Archive = FPakArchive::Open(PakPath);
    ASSERT_TRUE(Archive != nullptr);

    struct FRange { int64 Offset; int64 Size; };
    const FRange Ranges[] =
    {
        { 0, 16 },
        { 100, PAK_BLOCK_SIZE },
        { PAK_BLOCK_SIZE - 8, 16 },
        { PAK_BLOCK_SIZE, PAK_BLOCK_SIZE },
        { PAK_BLOCK_SIZE + 5, PAK_BLOCK_SIZE * 2 },
        { PAK_BLOCK_SIZE * 3, 4321 },
        { kThreeAndABitBlocks - 3, 3 },
    };

    TVector<uint8> Read;
    for (const FRange& Range : Ranges)
    {
        ASSERT_TRUE(Archive->ReadEntryRange("/Game/Deflated.bin", Range.Offset, Range.Size, Read));
        ASSERT_EQ(Read.Num(), Range.Size);
        EXPECT_TRUE(SameBytes(Read, Deflated, Range.Offset)) << "deflated range at " << Range.Offset;

        ASSERT_TRUE(Archive->ReadEntryRange("/Game/Stored.bin", Range.Offset, Range.Size, Read));
        ASSERT_EQ(Read.Num(), Range.Size);
        EXPECT_TRUE(SameBytes(Read, Stored, Range.Offset)) << "stored range at " << Range.Offset;
    }

    // A range running off the end is cut to what the entry holds, and one starting past it reads nothing.
    ASSERT_TRUE(Archive->ReadEntryRange("/Game/Deflated.bin", kThreeAndABitBlocks - 10, 500, Read));
    EXPECT_EQ(Read.Num(), 10);
    ASSERT_TRUE(Archive->ReadEntryRange("/Game/Deflated.bin", kThreeAndABitBlocks, 10, Read));
    EXPECT_TRUE(Read.IsEmpty());

    VFS::FPakFileSystem Mounted("/Game", Archive);
    ASSERT_TRUE(Mounted.ReadFileRange(Read, "/Game/Stored.bin", PAK_BLOCK_SIZE - 8, 16));
    EXPECT_EQ(Read.Num(), 16);
    EXPECT_TRUE(SameBytes(Read, Stored, PAK_BLOCK_SIZE - 8));
    EXPECT_EQ(Mounted.Size("/Game/Stored.bin"), kThreeAndABitBlocks);
}

TEST_F(PakArchiveTest, DamagedBlockFailsOnlyTheReadsThatTouchIt)
{
    const TVector<uint8> Stored = Incompressible(kThreeAndABitBlocks);

    FPakWriter Writer;
    ASSERT_TRUE(Writer.AddEntry("/Game/Stored.bin", SpanOf(Stored)));
    ASSERT_TRUE(Writer.Finalize(PakPath));

    // The only entry starts right after the header, so this lands in its second block.
    TVector<uint8> File;
    ASSERT_TRUE(Filesystem::ReadFile(File, PakPath));
    File[static_cast<int32>(sizeof(FPakHeader) + PAK_BLOCK_SIZE + 100)] ^= 0xFF;
    ASSERT_TRUE(Filesystem::WriteFile(PakPath, SpanOf(File)));

    const TSharedPtr<FPakArchive> Archive = FPakArchive::Open(PakPath);
    ASSERT_TRUE(Archive != nullptr);

    TVector<uint8> Read;
    EXPECT_TRUE(Archive->ReadEntryRange("/Game/Stored.bin", 0, PAK_BLOCK_SIZE, Read));
    EXPECT_FALSE(Archive->ReadEntryRange("/Game/Stored.bin", PAK_BLOCK_SIZE, 16, Read));
    EXPECT_TRUE(Read.IsEmpty());
    EXPECT_FALSE(Archive->ReadEntry("/Game/Stored.bin", Read));
}

TEST_F(PakArchiveTest, TruncatedAndForeignFilesAreRefused)
{
    FPakWriter Writer;
    ASSERT_TRUE(Writer.AddEntry("/Game/Data.bin", SpanOf(Compressible(5000))));
    ASSERT_TRUE(Writer.Finalize(PakPath));

    TVector<uint8> File;
    ASSERT_TRUE(Filesystem::ReadFile(File, PakPath));

    const FString TruncatedPath = Root + "/Truncated.pak";
    ASSERT_TRUE(Filesystem::WriteFile(TruncatedPath, TSpan<const uint8>(File.GetData(), File.Num() - 12)));
    EXPECT_TRUE(FPakArchive::Open(TruncatedPath) == nullptr);

    const FString ForeignPath = Root + "/Foreign.pak";
    File[0] ^= 0xFF;
    ASSERT_TRUE(Filesystem::WriteFile(ForeignPath, SpanOf(File)));
    EXPECT_TRUE(FPakArchive::Open(ForeignPath) == nullptr);

    EXPECT_TRUE(FPakArchive::Open(Root + "/Absent.pak") == nullptr);
}

TEST_F(PakArchiveTest, StoredEntriesMapInPlaceAndCompressedOnesDoNot)
{
    const TVector<uint8> Stored = Incompressible(kThreeAndABitBlocks);
    const TVector<uint8> Deflated = Compressible(kThreeAndABitBlocks);

    // An odd size first, so the next entry only starts aligned if the writer pads for it.
    FPakWriter Writer;
    ASSERT_TRUE(Writer.AddEntry("/Game/Odd.bin", SpanOf(Incompressible(77))));
    ASSERT_TRUE(Writer.AddEntry("/Game/Stored.bin", SpanOf(Stored)));
    ASSERT_TRUE(Writer.AddEntry("/Game/Precompressed.bin", TVector<uint8>(Deflated), true));
    ASSERT_TRUE(Writer.AddEntry("/Game/Deflated.bin", SpanOf(Deflated)));
    ASSERT_TRUE(Writer.AddEntry("/Game/Empty.bin", TSpan<const uint8>()));
    ASSERT_TRUE(Writer.Finalize(PakPath));

    TSharedPtr<FPakArchive> Archive = FPakArchive::Open(PakPath);
    ASSERT_TRUE(Archive != nullptr);
    EXPECT_FALSE(Archive->MapEntry("/Game/Deflated.bin").IsValid());
    EXPECT_FALSE(Archive->MapEntry("/Game/Empty.bin").IsValid());
    EXPECT_FALSE(Archive->MapEntry("/Game/Missing.bin").IsValid());

    Filesystem::FMappedFile Mapped = Archive->MapEntry("/Game/Stored.bin");
    const Filesystem::FMappedFile Precompressed = Archive->MapEntry("/Game/Precompressed.bin");

    // The pak stays mapped under a section of it, even once the archive and the first handle are gone.
    Archive.reset();
    const Filesystem::FMappedFile Moved = Move(Mapped);
    EXPECT_FALSE(Mapped.IsValid());
    ASSERT_TRUE(Moved.IsValid());
    ASSERT_EQ(Moved.Size(), Stored.Num());
    EXPECT_EQ(reinterpret_cast<uintptr_t>(Moved.Data()) % PAK_ENTRY_ALIGNMENT, 0u);
    EXPECT_TRUE(TVector<uint8>(Moved.Data(), Moved.Data() + Moved.Size()) == Stored);

    ASSERT_EQ(Precompressed.Size(), Deflated.Num());
    EXPECT_TRUE(TVector<uint8>(Precompressed.Data(), Precompressed.Data() + Precompressed.Size()) == Deflated);
}
