#include <gtest/gtest.h>

#include "Containers/StringFormat.h"
#include "Core/DerivedData/DerivedDataStore.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

#include <filesystem>

using namespace Lumina;

namespace
{
    class DerivedDataStoreTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            Root = Format("{}/LuminaDerivedDataTests_{}", Filesystem::GetTempDirectory(), FGuid::New());
            Store.SetDirectory(Root + "/Local");
        }

        void TearDown() override { Filesystem::RemoveTree(Root); }

        static TVector<uint8> Bytes(uint8 Seed, int32 Count)
        {
            TVector<uint8> Out;
            for (int32 i = 0; i < Count; ++i)
            {
                Out.Add(static_cast<uint8>(Seed + i * 7));
            }
            return Out;
        }

        static bool Put(FDerivedDataStore& Into, uint64 Key, const TVector<uint8>& Data)
        {
            return Into.Store(Key, TSpan<const uint8>(Data.GetData(), Data.Num()));
        }

        TVector<std::filesystem::path> Files(const char* Folder = "Local") const
        {
            TVector<std::filesystem::path> Out;
            std::error_code Error;
            for (const auto& Entry : std::filesystem::recursive_directory_iterator(*(Root + "/" + Folder), Error))
            {
                if (Entry.is_regular_file())
                {
                    Out.Add(Entry.path());
                }
            }
            return Out;
        }

        static void Age(const std::filesystem::path& Path, int32 Days)
        {
            std::filesystem::last_write_time(Path, std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * Days));
        }

        FString           Root;
        FDerivedDataStore Store;
    };
}

TEST_F(DerivedDataStoreTest, BytesComeBackAndAMissingKeyMisses)
{
    const TVector<uint8> Data = Bytes(3, 5000);
    ASSERT_TRUE(Put(Store, 0x1234, Data));

    TVector<uint8> Loaded;
    EXPECT_TRUE(Store.Load(0x1234, Loaded));
    EXPECT_EQ(Loaded, Data);
    EXPECT_FALSE(Store.Load(0x1235, Loaded));
}

TEST_F(DerivedDataStoreTest, ShadersShareTheModulesTheyHaveInCommon)
{
    const TVector<uint32> Common = { 1, 2, 3, 4 };
    const FDerivedShaders First{ .Meta = Bytes(1, 16), .Modules = { Common, { 5, 6 } } };
    const FDerivedShaders Second{ .Meta = Bytes(2, 16), .Modules = { Common } };
    ASSERT_TRUE(Store.Store(1, First));
    const int32 FilesAfterFirst = Files().Num();
    ASSERT_TRUE(Store.Store(2, Second));
    EXPECT_EQ(Files().Num(), FilesAfterFirst + 1);

    FDerivedShaders Loaded;
    ASSERT_TRUE(Store.Load(1, Loaded));
    EXPECT_EQ(Loaded.Meta, First.Meta);
    EXPECT_EQ(Loaded.Modules, First.Modules);
}

TEST_F(DerivedDataStoreTest, ADamagedEntryMissesAndCanBeStoredAgain)
{
    const TVector<uint8> Data = Bytes(9, 4000);
    ASSERT_TRUE(Put(Store, 7, Data));
    ASSERT_EQ(Files().Num(), 1);
    std::filesystem::resize_file(Files()[0], std::filesystem::file_size(Files()[0]) / 2);

    TVector<uint8> Loaded;
    EXPECT_FALSE(Store.Load(7, Loaded));
    EXPECT_TRUE(Files().IsEmpty());
    EXPECT_TRUE(Put(Store, 7, Data));
    EXPECT_TRUE(Store.Load(7, Loaded));
    EXPECT_EQ(Loaded, Data);
}

TEST_F(DerivedDataStoreTest, ASharedFolderFillsAnotherComputersMisses)
{
    Store.SetSharedDirectory(Root + "/Shared");
    const TVector<uint8> Data = Bytes(5, 300);
    ASSERT_TRUE(Put(Store, 11, Data));

    FDerivedDataStore Other(Root + "/Other");
    TVector<uint8> Loaded;
    EXPECT_FALSE(Other.Load(11, Loaded));
    Other.SetSharedDirectory(Root + "/Shared");
    ASSERT_TRUE(Other.Load(11, Loaded));
    EXPECT_EQ(Loaded, Data);
    EXPECT_EQ(Files("Other").Num(), 1);
}

TEST_F(DerivedDataStoreTest, PruneDropsIdleEntriesThenTheLongestUnread)
{
    for (uint64 Key = 1; Key <= 4; ++Key)
    {
        ASSERT_TRUE(Put(Store, Key, Bytes(static_cast<uint8>(Key), 64)));
        for (const std::filesystem::path& File : Files())
        {
            if (std::filesystem::last_write_time(File) > std::filesystem::file_time_type::clock::now() - std::chrono::hours(12))
            {
                Age(File, static_cast<int32>(Key) * 10);
            }
        }
    }

    TVector<uint8> Loaded;
    const FDerivedDataPruneResult Idle = Store.Prune(1ull << 30, 35);
    EXPECT_EQ(Idle.FilesRemoved, 1u);
    EXPECT_EQ(Idle.FilesKept, 3u);
    EXPECT_FALSE(Store.Load(4, Loaded));

    const FDerivedDataPruneResult Sized = Store.Prune(Idle.BytesKept - 1, 35);
    EXPECT_EQ(Sized.FilesRemoved, 1u);
    EXPECT_FALSE(Store.Load(3, Loaded));
    EXPECT_TRUE(Store.Load(2, Loaded));
    EXPECT_TRUE(Store.Load(1, Loaded));
}

TEST_F(DerivedDataStoreTest, ReadingAnOldEntryKeepsItFromBeingPruned)
{
    ASSERT_TRUE(Put(Store, 21, Bytes(1, 64)));
    Age(Files()[0], 90);
    TVector<uint8> Loaded;
    ASSERT_TRUE(Store.Load(21, Loaded));
    EXPECT_EQ(Store.Prune(1ull << 30, 30).FilesRemoved, 0u);
}

TEST_F(DerivedDataStoreTest, PruneLeavesFilesThatAreNotEntries)
{
    ASSERT_TRUE(Put(Store, 1, Bytes(1, 64)));
    const FString Stranger = Root + "/Local/Notes.txt";
    const uint8 Byte = 1;
    ASSERT_TRUE(Filesystem::WriteFile(Stranger, TSpan<const uint8>(&Byte, 1)));
    Age(*Stranger, 400);
    Store.Prune(0, 30);
    EXPECT_TRUE(Filesystem::Exists(Stranger));
    EXPECT_EQ(Files().Num(), 1);
}

TEST(DerivedDataStore, WithoutAFolderNothingIsKept)
{
    FDerivedDataStore Store;
    const uint8 Byte = 1;
    EXPECT_FALSE(Store.Store(1, TSpan<const uint8>(&Byte, 1)));
    TVector<uint8> Loaded;
    EXPECT_FALSE(Store.Load(1, Loaded));
    EXPECT_EQ(Store.Prune(0, 0).FilesRemoved, 0u);
}
