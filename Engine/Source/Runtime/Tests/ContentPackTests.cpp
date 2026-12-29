#include <gtest/gtest.h>

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/ContentPacks.h"
#include "Containers/StringFormat.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "EngineStandInTestUtil.h"
#include "FileSystem/FileSystem.h"
#include "FileSystem/MemoryFileSystem.h"
#include "LogCountTestHelpers.h"
#include "Pak/PakWriter.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "ScopedTempMountTestUtil.h"
#include "Scripting/ScriptableTest.h"

#include <atomic>
#include <thread>

using namespace Lumina;

namespace
{
    class ContentPackTest : public testing::Test
    {
    protected:

        void SetUp() override { RegisterPendingTypes(); }

        void TearDown() override
        {
            for (const FString& Pack : ContentPacks::GetMounted())
            {
                EXPECT_TRUE(ContentPacks::Unmount(Pack));
            }
            for (const FGuid& Asset : Created)
            {
                FAssetRegistry::Get().AssetDeleted(Asset);
            }
        }

        // Saves an asset holding Value, leaves nothing of it in memory, and returns the guid it is listed by.
        FGuid Save(FStringView Path, float Value)
        {
            CPackage* const Package = CPackage::CreatePackage(Path);
            CScriptableTest* const Asset = NewObjectUnowned<CScriptableTest>(Package, FName(VFS::FileName(Path, true)));
            Asset->NativeValue = Value;
            const FGuid Guid = Asset->GetGUID();
            EXPECT_TRUE(CPackage::SavePackage(Package, Path));
            FAssetRegistry::Get().AssetCreated(Asset);
            Package->Unload();
            Created.Add(Guid);
            return Guid;
        }

        // Moves saved assets out of the game and into a pack, as a cook does.
        FString MakePack(const char* Name, const TVector<FString>& Paths, TVector<FGuid> Needs = {})
        {
            FPakWriter Writer;
            THashSet<FGuid> Shipped;
            for (const FString& Path : Paths)
            {
                TVector<uint8> Bytes;
                EXPECT_TRUE(VFS::ReadFile(Bytes, Path));
                Writer.AddEntry(Path, Move(Bytes));
                Shipped.Add(FAssetRegistry::Get().GetAssetByPath(Path)->AssetGUID);
            }

            TVector<uint8> Listing;
            FMemoryWriter Ar(Listing);
            FContentPackListing::Write(Ar, Move(Needs), Shipped, [](FStringView) { return false; });
            Writer.AddEntry(FContentPackListing::kPath, Move(Listing));

            const FString File = Format("{}/{}.pak", Mount.Dir, Name);
            EXPECT_TRUE(Writer.Finalize(File));
            for (const FGuid& Guid : Shipped)
            {
                FAssetRegistry::Get().AssetDeleted(Guid);
            }
            for (const FString& Path : Paths)
            {
                EXPECT_TRUE(VFS::Remove(Path));
            }
            return File;
        }

        static TStrongObjectPtr<CScriptableTest> Load(FStringView Path)
        {
            return LoadObject<CScriptableTest>(Path);
        }

        TestUtil::FScopedTempMount Mount{ "/PackTest", "LuminaContentPackTests" };
        TestUtil::FEngineStandIn   Engine;
        TVector<FGuid>             Created;
    };
}

TEST_F(ContentPackTest, ItsAssetsLoadWhileItIsMountedAndAreGoneAfter)
{
    Save("/PackTest/Snow.lasset", 7.0f);
    const FString Pack = MakePack("Winter", { "/PackTest/Snow.lasset" });
    ASSERT_EQ(Load("/PackTest/Snow.lasset"), nullptr);

    ASSERT_TRUE(ContentPacks::Mount(Pack));
    EXPECT_TRUE(ContentPacks::Mount(Pack)) << "mounting twice changes nothing";
    EXPECT_TRUE(ContentPacks::IsMounted(Pack));
    EXPECT_EQ(ContentPacks::GetMounted().Num(), 1);
    EXPECT_EQ(ContentPacks::GetAssets(Pack).Num(), 1);

    TStrongObjectPtr<CScriptableTest> Snow = Load("/PackTest/Snow.lasset");
    ASSERT_NE(Snow, nullptr);
    EXPECT_EQ(Snow->NativeValue, 7.0f);

    EXPECT_FALSE(ContentPacks::Unmount(Pack)) << "something still holds one of its assets";
    EXPECT_TRUE(ContentPacks::IsMounted(Pack));
    Snow = nullptr;
    EXPECT_TRUE(ContentPacks::Unmount(Pack));
    EXPECT_FALSE(ContentPacks::IsMounted(Pack));
    EXPECT_FALSE(VFS::Exists("/PackTest/Snow.lasset"));
    EXPECT_EQ(Load("/PackTest/Snow.lasset"), nullptr);
}

TEST_F(ContentPackTest, OneReplacesAnAssetOfTheGameAndPutsItBack)
{
    Save("/PackTest/Hat.lasset", 2.0f);
    const FString Pack = MakePack("Hats", { "/PackTest/Hat.lasset" });
    Save("/PackTest/Hat.lasset", 1.0f);

    TStrongObjectPtr<CScriptableTest> Hat = Load("/PackTest/Hat.lasset");
    ASSERT_NE(Hat, nullptr);
    EXPECT_EQ(Hat->NativeValue, 1.0f);
    EXPECT_FALSE(ContentPacks::Mount(Pack)) << "a game must not be left with two versions of one asset";

    Hat = nullptr;
    ASSERT_TRUE(ContentPacks::Mount(Pack));
    Hat = Load("/PackTest/Hat.lasset");
    ASSERT_NE(Hat, nullptr);
    EXPECT_EQ(Hat->NativeValue, 2.0f);

    Hat = nullptr;
    ASSERT_TRUE(ContentPacks::Unmount(Pack));
    Hat = Load("/PackTest/Hat.lasset");
    ASSERT_NE(Hat, nullptr);
    EXPECT_EQ(Hat->NativeValue, 1.0f);
}

TEST_F(ContentPackTest, OneThatReplacesAnothersAssetHasToGoFirst)
{
    Save("/PackTest/Flag.lasset", 1.0f);
    const FString Old = MakePack("Old", { "/PackTest/Flag.lasset" });
    Save("/PackTest/Flag.lasset", 2.0f);
    const FString New = MakePack("New", { "/PackTest/Flag.lasset" });

    ASSERT_TRUE(ContentPacks::Mount(Old));
    ASSERT_TRUE(ContentPacks::Mount(New));
    EXPECT_FALSE(ContentPacks::Unmount(Old));
    EXPECT_EQ(Load("/PackTest/Flag.lasset")->NativeValue, 2.0f);
    EXPECT_TRUE(ContentPacks::Unmount(New));
    EXPECT_EQ(Load("/PackTest/Flag.lasset")->NativeValue, 1.0f);
    EXPECT_TRUE(ContentPacks::Unmount(Old));
}

TEST_F(ContentPackTest, OneThisGameCannotUseIsRefusedWithTheReason)
{
    Save("/PackTest/Boat.lasset", 1.0f);
    const FString Lonely = MakePack("Lonely", { "/PackTest/Boat.lasset" }, { FGuid::New() });
    const int32 Missing = CountLoggedMessages(ELogLevel::Error, "which this game does not have");
    EXPECT_FALSE(ContentPacks::Mount(Lonely));
    EXPECT_EQ(CountLoggedMessages(ELogLevel::Error, "which this game does not have"), Missing + 1);
    EXPECT_FALSE(VFS::Exists("/PackTest/Boat.lasset")) << "a refused pack leaves nothing mounted";

    FPakWriter Writer;
    Writer.AddEntry("/PackTest/Loose.txt", FStringView("text"));
    const FString Plain = Mount.Dir + "/Plain.pak";
    ASSERT_TRUE(Writer.Finalize(Plain));
    EXPECT_FALSE(ContentPacks::Mount(Plain));
    EXPECT_FALSE(ContentPacks::Mount(Mount.Dir + "/NoSuch.pak"));
    EXPECT_TRUE(ContentPacks::GetMounted().IsEmpty());
}

TEST(FileSystemMounts, OtherThreadsKeepReadingWhileMountsComeAndGo)
{
    constexpr FStringView kAlias = "/MountRace";
    VFS::IFileSystem& Base = VFS::Mount<VFS::FMemoryFileSystem>(FFixedString(kAlias));
    const uint8 Byte = 42;
    ASSERT_TRUE(VFS::WriteFile("/MountRace/File.bin", TSpan<const uint8>(&Byte, 1)));

    std::atomic<bool> bStop{ false };
    std::atomic<int32> Misses{ 0 };
    TVector<std::thread> Readers;
    for (int32 Index = 0; Index < 4; ++Index)
    {
        Readers.Emplace([&]
        {
            while (!bStop.load())
            {
                TVector<uint8> Bytes;
                Misses += VFS::ReadFile(Bytes, "/MountRace/File.bin") && Bytes.Num() == 1 && Bytes[0] == 42 ? 0 : 1;
            }
        });
    }
    for (int32 Index = 0; Index < 2000; ++Index)
    {
        VFS::IFileSystem& Over = VFS::Mount<VFS::FMemoryFileSystem>(FFixedString(kAlias));
        VFS::Unmount(Over);
    }
    bStop = true;
    for (std::thread& Reader : Readers)
    {
        Reader.join();
    }
    EXPECT_EQ(Misses.load(), 0);

    VFS::Unmount(Base);
    EXPECT_FALSE(VFS::Exists("/MountRace/File.bin"));
    VFS::Unmount(kAlias);
}
