#include <gtest/gtest.h>

#include "ScriptableEditorTestTypes.h"
#include "Cooker/AssetCooker.h"
#include "Cooker/CookCache.h"
#include "Cooker/Graph/CookGraph.h"
#include "Cooker/PackageLog.h"
#include "Cooker/PackageSteps.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "Pak/PakArchive.h"
#include "Pak/PakWriter.h"
#include "ScopedTempMountTestUtil.h"

using namespace Lumina;

namespace
{
    constexpr FStringView kClipPath = "/PackageStepTests/Clip.lasset";
    constexpr FStringView kCookedClipPath = "/PackageStepTests/Cooked/Clip.lasset";

    class PackageSteps : public testing::Test
    {
    protected:

        void SetUp() override
        {
            RegisterPendingTypes();
            Defaults().bCreate = true;
            Clip = NewObject<CSequence>(CPackage::CreatePackage(kClipPath), "Clip");
            Clip->FrameRate = 24;
            ASSERT_TRUE(CPackage::SavePackage(Clip->GetPackage(), kClipPath));
            FAssetRegistry::Get().AssetCreated(Clip.Get());
        }

        void TearDown() override
        {
            Defaults().bCreate = false;
            FAssetRegistry::Get().AssetDeleted(Clip->GetGUID());
            Clip = nullptr;
            Forget(kClipPath);
        }

        static void Forget(FStringView Path)
        {
            if (CPackage* const Package = CPackage::FindPackageByPath(Path))
            {
                Package->Unload();
            }
            Object::Internal::FlushPendingDestroys();
        }

        static CDoublingTestPackageStep& Defaults() { return *CDoublingTestPackageStep::StaticClass()->GetDefaultObject<CDoublingTestPackageStep>(); }

        // The frame rate the clip ships with, read back from a written pak.
        int32 CookedFrameRate(FPackageSteps* Steps, FCookCache& Cache)
        {
            FCookNode Node;
            Node.Path = kClipPath;
            Node.AssetClass = CSequence::StaticClass()->GetName();
            FPakWriter Writer;
            FCookResult Result;
            for (int32 Done : BundleChunkAssets(Writer, { &Node }, Cache, Steps, Result, Log))
            {
                EXPECT_EQ(Done, 1);
            }

            const FString PakClipPath = Mount.Dir + "/Cooked.pak";
            EXPECT_TRUE(Writer.Finalize(PakClipPath));
            TVector<uint8> Bytes;
            const TSharedPtr<FPakArchive> Pak = FPakArchive::Open(PakClipPath);
            EXPECT_TRUE(Pak != nullptr && Pak->ReadEntry(kClipPath, Bytes));
            EXPECT_TRUE(VFS::WriteFile(kCookedClipPath, TSpan<const uint8>(Bytes.GetData(), Bytes.Num())));
            EXPECT_EQ(Clip->FrameRate, 24);
            EXPECT_FALSE(Clip->GetPackage()->IsDirty()) << "packaging must not leave the project with something to save";

            // Both have one GUID, and a load returns whichever is in memory.
            Clip = nullptr;
            Forget(kClipPath);
            CPackage* const Cooked = CPackage::LoadPackage(kCookedClipPath);
            TStrongObjectPtr<CSequence> Shipped = Cooked != nullptr ? Cast<CSequence>(Cooked->LoadObjectByName("Clip")) : nullptr;
            const int32 FrameRate = Shipped != nullptr ? Shipped->FrameRate : -1;
            Shipped = nullptr;
            Forget(kCookedClipPath);
            Clip = LoadObject<CSequence>(kClipPath);
            return FrameRate;
        }

        TestUtil::FScopedTempMount  Mount{ "/PackageStepTests", "LuminaPackageStepTests" };
        TStrongObjectPtr<CSequence> Clip;
        FPackageLog                 Log;
    };
}

TEST_F(PackageSteps, WhatOneChangesShipsAndTheProjectKeepsItsOwn)
{
    FCookCache Cache{ FString() };
    EXPECT_EQ(CookedFrameRate(nullptr, Cache), 24);

    SPackageInfo Package;
    Package.Platform = "Windows64";
    FPackageSteps Steps(Package, Log);
    Steps.BeforeCook();
    EXPECT_TRUE(Steps.Wants(CSequence::StaticClass()->GetName()));
    EXPECT_FALSE(Steps.Wants("CMaterial"));
    EXPECT_FALSE(Steps.Wants("CNoSuchClass"));

    EXPECT_EQ(CookedFrameRate(&Steps, Cache), 48);
    EXPECT_EQ(CookedFrameRate(nullptr, Cache), 24) << "what a step made must not come back from the cache without it";
    EXPECT_FALSE(Log.HasErrors()) << *Log.SummarizeErrors();
}

TEST_F(PackageSteps, OneAddsAssetsAndFilesAndFailsThePackageWithAnError)
{
    FPackageSteps Steps(SPackageInfo(), Log);
    Steps.BeforeCook();

    const TVector<FCookRoot> Assets = Steps.GetAssets();
    ASSERT_EQ(Assets.Num(), 2);
    EXPECT_FALSE(Assets[0].bOnDemand);
    EXPECT_TRUE(Assets[1].bOnDemand);
    EXPECT_EQ(Assets[1].Chunk, FName("Winter"));

    int32 Files = 0;
    Steps.ForEachFile([&Files](const FString& File, const FString& PackagePath)
    {
        ++Files;
        EXPECT_EQ(File, "C:/Notes.txt");
        EXPECT_EQ(PackagePath, "/Extras/Notes.txt");
    });
    EXPECT_EQ(Files, 1);
    EXPECT_FALSE(Log.HasErrors());
    EXPECT_EQ(Log.GetNumWarnings(), 1);

    Steps.Packaged();
    EXPECT_TRUE(Log.HasErrors());
    EXPECT_NE(Log.SummarizeErrors().Find("the upload failed"), Constants::kIndexNone);
}
