#include <gtest/gtest.h>

#include "Containers/StringFormat.h"
#include "Core/DerivedData/DerivedDataStore.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

#include <filesystem>
#include <fstream>

using namespace Lumina;

namespace
{
    class DerivedDataStoreTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            Root = Format("{}/LuminaDerivedDataTests_{}", Filesystem::GetTempDirectory(), FGuid::New());
            Reopen();
        }

        void TearDown() override
        {
            Store.SetDirectory({});
            Filesystem::RemoveTree(Root);
        }

        void Reopen() { Store.SetDirectory(Root + "/Local"); }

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

TEST_F(DerivedDataStoreTest, ThousandsOfEntriesShareOneFileAndOutliveTheStore)
{
    constexpr uint64 kEntries = 3000;
    for (uint64 Key = 1; Key <= kEntries; ++Key)
    {
        ASSERT_TRUE(Put(Store, Key, Bytes(static_cast<uint8>(Key), 40)));
    }
    EXPECT_EQ(Files().Num(), 1);

    Reopen();
    TVector<uint8> Loaded;
    for (uint64 Key = 1; Key <= kEntries; ++Key)
    {
        ASSERT_TRUE(Store.Load(Key, Loaded));
        ASSERT_EQ(Loaded, Bytes(static_cast<uint8>(Key), 40));
    }
}

TEST_F(DerivedDataStoreTest, AFullFileIsFollowedByAnother)
{
    TVector<uint8> Noise;
    uint32 State = 1;
    for (int32 i = 0; i < 12 << 20; ++i)
    {
        State = State * 1664525u + 1013904223u;
        Noise.Add(static_cast<uint8>(State >> 24));
    }
    for (uint64 Key = 1; Key <= 4; ++Key)
    {
        Noise[0] = static_cast<uint8>(Key);
        ASSERT_TRUE(Put(Store, Key, Noise));
    }
    EXPECT_EQ(Files().Num(), 2);

    Reopen();
    TVector<uint8> Loaded;
    ASSERT_TRUE(Store.Load(1, Loaded));
    EXPECT_EQ(Loaded[0], 1);
    ASSERT_TRUE(Store.Load(4, Loaded));
    EXPECT_EQ(Loaded, Noise);
}

TEST_F(DerivedDataStoreTest, ReadingWritesNothing)
{
    ASSERT_TRUE(Put(Store, 1, Bytes(1, 64)));
    Reopen();
    Age(Files()[0], 3);
    const auto Written = std::filesystem::last_write_time(Files()[0]);
    Reopen();
    TVector<uint8> Loaded;
    ASSERT_TRUE(Store.Load(1, Loaded));
    EXPECT_EQ(Files().Num(), 1);
    EXPECT_EQ(std::filesystem::last_write_time(Files()[0]), Written);
}

TEST_F(DerivedDataStoreTest, ShadersShareTheModulesTheyHaveInCommon)
{
    const TVector<uint32> Common = { 1, 2, 3, 4 };
    const FDerivedShaders First{ .Meta = Bytes(1, 16), .Modules = { Common, { 5, 6 } } };
    const FDerivedShaders Second{ .Meta = Bytes(2, 16), .Modules = { Common } };
    ASSERT_TRUE(Store.Store(1, First));
    const auto BytesAfterFirst = std::filesystem::file_size(Files()[0]);
    ASSERT_TRUE(Store.Store(2, Second));
    const auto BytesAfterSecond = std::filesystem::file_size(Files()[0]);
    ASSERT_TRUE(Store.Store(3, Second));
    EXPECT_EQ(std::filesystem::file_size(Files()[0]) - BytesAfterSecond, BytesAfterSecond - BytesAfterFirst);

    FDerivedShaders Loaded;
    ASSERT_TRUE(Store.Load(1, Loaded));
    EXPECT_EQ(Loaded.Meta, First.Meta);
    EXPECT_EQ(Loaded.Modules, First.Modules);
}

TEST_F(DerivedDataStoreTest, ADamagedEntryMissesAndCanBeStoredAgain)
{
    const TVector<uint8> Data = Bytes(9, 4000);
    ASSERT_TRUE(Put(Store, 6, Bytes(1, 64)));
    const auto Intact = std::filesystem::file_size(Files()[0]);
    ASSERT_TRUE(Put(Store, 7, Data));
    Store.SetDirectory({});
    ASSERT_EQ(Files().Num(), 1);
    {
        std::fstream File(Files()[0], std::ios::binary | std::ios::in | std::ios::out);
        File.seekp(static_cast<std::streamoff>(Intact) + 40);
        File.write("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16);
    }

    Reopen();
    TVector<uint8> Loaded;
    EXPECT_TRUE(Store.Load(6, Loaded));
    EXPECT_FALSE(Store.Load(7, Loaded));
    EXPECT_TRUE(Put(Store, 7, Data));
    EXPECT_TRUE(Store.Load(7, Loaded));
    EXPECT_EQ(Loaded, Data);
}

TEST_F(DerivedDataStoreTest, ACrashOnlyLosesTheEntryItCutShort)
{
    ASSERT_TRUE(Put(Store, 1, Bytes(1, 64)));
    const auto Intact = std::filesystem::file_size(Files()[0]);
    ASSERT_TRUE(Put(Store, 2, Bytes(2, 64)));
    Store.SetDirectory({});
    std::filesystem::resize_file(Files()[0], Intact + 20);

    for (int32 Run = 0; Run < 2; ++Run)
    {
        Reopen();
        TVector<uint8> Loaded;
        EXPECT_TRUE(Store.Load(1, Loaded));
        EXPECT_FALSE(Store.Load(2, Loaded));
    }
}

TEST_F(DerivedDataStoreTest, AnotherStoreReadsWhatIsStillBeingWrittenAndLeavesItAlone)
{
    ASSERT_TRUE(Put(Store, 1, Bytes(1, 64)));
    FDerivedDataStore Other(Root + "/Local");
    TVector<uint8> Loaded;
    EXPECT_TRUE(Other.Load(1, Loaded));
    EXPECT_EQ(Other.Prune(0, 0).FilesRemoved, 0u);

    ASSERT_TRUE(Put(Store, 2, Bytes(2, 64)));
    Reopen();
    EXPECT_TRUE(Store.Load(1, Loaded));
    EXPECT_TRUE(Store.Load(2, Loaded));
}

TEST_F(DerivedDataStoreTest, SmallFilesAreJoinedOnceThereAreMany)
{
    for (uint64 Key = 1; Key <= 12; ++Key)
    {
        ASSERT_TRUE(Put(Store, Key, Bytes(static_cast<uint8>(Key), 64)));
        Reopen();
    }
    ASSERT_EQ(Files().Num(), 12);
    Store.Prune(1ull << 30, 30);
    EXPECT_EQ(Files().Num(), 1);

    Reopen();
    TVector<uint8> Loaded;
    for (uint64 Key = 1; Key <= 12; ++Key)
    {
        EXPECT_TRUE(Store.Load(Key, Loaded));
        EXPECT_EQ(Loaded, Bytes(static_cast<uint8>(Key), 64));
    }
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

TEST_F(DerivedDataStoreTest, PruneDropsIdleFilesThenTheOldest)
{
    for (uint64 Key = 1; Key <= 4; ++Key)
    {
        ASSERT_TRUE(Put(Store, Key, Bytes(static_cast<uint8>(Key), 64)));
        Store.SetDirectory({});
        for (const std::filesystem::path& File : Files())
        {
            if (std::filesystem::last_write_time(File) > std::filesystem::file_time_type::clock::now() - std::chrono::hours(12))
            {
                Age(File, static_cast<int32>(Key) * 2);
            }
        }
        Reopen();
    }

    TVector<uint8> Loaded;
    const FDerivedDataPruneResult Idle = Store.Prune(1ull << 30, 7);
    EXPECT_EQ(Idle.FilesRemoved, 1u);
    EXPECT_EQ(Idle.FilesKept, 3u);
    EXPECT_FALSE(Store.Load(4, Loaded));

    const FDerivedDataPruneResult Sized = Store.Prune(Idle.BytesKept - 1, 7);
    EXPECT_EQ(Sized.FilesRemoved, 1u);
    EXPECT_FALSE(Store.Load(3, Loaded));
    EXPECT_TRUE(Store.Load(2, Loaded));
    EXPECT_TRUE(Store.Load(1, Loaded));
}

TEST_F(DerivedDataStoreTest, WhatIsReadFromAnOldFileOutlivesIt)
{
    ASSERT_TRUE(Put(Store, 21, Bytes(1, 64)));
    ASSERT_TRUE(Put(Store, 22, Bytes(2, 64)));
    Store.SetDirectory({});
    Age(Files()[0], 90);
    Reopen();

    TVector<uint8> Loaded;
    ASSERT_TRUE(Store.Load(21, Loaded));
    EXPECT_EQ(Store.Prune(1ull << 30, 30).FilesRemoved, 1u);
    EXPECT_TRUE(Store.Load(21, Loaded));
    EXPECT_FALSE(Store.Load(22, Loaded));
}

TEST_F(DerivedDataStoreTest, PruneLeavesFilesThatAreNotEntries)
{
    ASSERT_TRUE(Put(Store, 1, Bytes(1, 64)));
    const FString Stranger = Root + "/Local/Notes.txt";
    const uint8 Byte = 1;
    ASSERT_TRUE(Filesystem::WriteFile(Stranger, TSpan<const uint8>(&Byte, 1)));
    Age(*Stranger, 400);
    Reopen();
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
