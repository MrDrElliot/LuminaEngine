#include <gtest/gtest.h>

#include <string>

#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Object/SoftObjectPtr.h"

using namespace Lumina;

namespace
{
    std::string ToStd(FStringView View)
    {
        return std::string(View.GetData(), View.Len());
    }

    std::string ToStd(const FFixedString& Str)
    {
        return std::string(*Str, Str.Len());
    }
}

TEST(SoftObjectPath, ResolveFollowsRenameByGUID)
{
    CPackage* Package = CPackage::CreatePackage("/SoftPathTest/OldName");
    ASSERT_NE(Package, nullptr);

    CDataTable* Table = NewObjectUnowned<CDataTable>(Package, "OldName");
    ASSERT_NE(Table, nullptr);

    FAssetRegistry& Registry = FAssetRegistry::Get();
    Registry.AssetCreated(Table);

    const FAssetDataPtr Data = Registry.GetAssetByGUID(Table->GetGUID());
    ASSERT_NE(Data, nullptr);

    const FFixedString OldPath = Data->Path;
    FFixedString NewPath = OldPath;
    const int32 NamePos = NewPath.Find("OldName");
    ASSERT_NE(NamePos, Constants::kIndexNone);
    NewPath.RemoveAt(NamePos, 7).InsertAt(NamePos, "NewName");

    const FSoftObjectPath Soft{ FStringView(*OldPath, OldPath.Len()) };
    ASSERT_TRUE(Soft.GetGUID() == Table->GetGUID());

    Registry.AssetRenamed(FStringView(*OldPath, OldPath.Len()),
                          FStringView(*NewPath, NewPath.Len()));

    EXPECT_TRUE(Soft.GetGUID() == Table->GetGUID());
    EXPECT_EQ(ToStd(Soft.GetPath().View()), ToStd(NewPath));
    EXPECT_TRUE(Soft == FSoftObjectPath(FStringView(*NewPath, NewPath.Len()))) << "the old path must match a reference written after the rename";

    Registry.AssetDeleted(Table->GetGUID());
}

TEST(SoftObjectPath, ResolveAdoptsAnAssetRecreatedAtTheSamePath)
{
    FAssetRegistry& Registry = FAssetRegistry::Get();

    CDataTable* First = NewObjectUnowned<CDataTable>(CPackage::CreatePackage("/SoftPathTest/Recreated"), "Recreated");
    ASSERT_NE(First, nullptr);
    Registry.AssetCreated(First);
    const FFixedString Path = Registry.GetAssetByGUID(First->GetGUID())->Path;

    const FSoftObjectPath Soft{ FStringView(*Path, Path.Len()) };
    ASSERT_TRUE(Soft.GetGUID() == First->GetGUID());
    Registry.AssetDeleted(First->GetGUID());

    CDataTable* Second = NewObjectUnowned<CDataTable>(CPackage::CreatePackage("/SoftPathTest/StandIn"), "StandIn");
    ASSERT_NE(Second, nullptr);
    Registry.AssetCreated(Second);
    const FFixedString StandInPath = Registry.GetAssetByGUID(Second->GetGUID())->Path;
    Registry.AssetRenamed(FStringView(*StandInPath, StandInPath.Len()), FStringView(*Path, Path.Len()));

    EXPECT_TRUE(Soft.GetGUID() == Second->GetGUID());

    Registry.AssetDeleted(Second->GetGUID());
}

TEST(SoftObjectPath, ResolveKeepsPathWhenGUIDHasNoRegistryEntry)
{
    const FGuid Unregistered = FGuid::New();
    const FSoftObjectPath Soft{ FStringView("/SoftPathTest/Absent"), Unregistered };

    EXPECT_TRUE(Soft.GetGUID() == Unregistered);
    EXPECT_EQ(ToStd(Soft.GetPath().View()), std::string("/SoftPathTest/Absent"));
}

TEST(SoftObjectPath, ReferencesAnObjectThatIsNotAnAsset)
{
    TStrongObjectPtr<CDataTable> Table(NewObject<CDataTable>(CPackage::CreatePackage("/SoftPathTest/Unregistered"), "Unregistered"));
    ASSERT_NE(Table.Get(), nullptr);

    TSoftObjectPtr<CDataTable> Soft = Table.Get();
    EXPECT_TRUE(Soft.GetPath().IsEmpty());
    EXPECT_TRUE(Soft.GetGUID() == Table->GetGUID());
    EXPECT_EQ(Soft.Get(), Table.Get());
    EXPECT_EQ(Soft.LoadSynchronous().Get(), Table.Get());
    EXPECT_EQ(Soft.GetSoftPath().Get(CPackage::StaticClass()), nullptr);

    Soft = nullptr;
    EXPECT_TRUE(Soft.IsNull());
    EXPECT_EQ(Soft.Get(), nullptr);
}

TEST(SoftObjectPath, GUIDOnlyReferencesCompareByGUID)
{
    const FGuid First = FGuid::New();
    const FGuid Second = FGuid::New();

    EXPECT_TRUE(FSoftObjectPath(First) == FSoftObjectPath(First));
    EXPECT_TRUE(FSoftObjectPath(First) != FSoftObjectPath(Second));
    EXPECT_TRUE(FSoftObjectPath(FStringView("/SoftPathTest/Same")) == FSoftObjectPath(FStringView("/SoftPathTest/Same"), First));
}

TEST(SoftObjectPath, SpellingOfTheSameTargetDoesNotMatter)
{
    const FGuid Target = FGuid::New();
    const FSoftObjectPath Bare(FStringView("/SoftPathTest/Spelled"), Target);
    const FSoftObjectPath WithExtension(FStringView("/SoftPathTest/Spelled.lasset"), Target);
    EXPECT_TRUE(Bare == WithExtension);

    const FSoftObjectPath PathOnly(FStringView("/SoftPathTest/Spelled"));
    const FSoftObjectPath PathOnlyWithExtension(FStringView("/SoftPathTest/Spelled.lasset"));
    EXPECT_TRUE(PathOnly == PathOnlyWithExtension);
    EXPECT_EQ(GetTypeHash(PathOnly), GetTypeHash(PathOnlyWithExtension));

    EXPECT_TRUE(Bare != FSoftObjectPath(FStringView("/SoftPathTest/Spelled"), FGuid::New()));
}

TEST(SoftObjectPath, LoadObjectRefusesAnotherClass)
{
    TStrongObjectPtr<CDataTable> Table(NewObject<CDataTable>(CPackage::CreatePackage("/SoftPathTest/WrongClass"), "WrongClass"));
    ASSERT_NE(Table.Get(), nullptr);

    EXPECT_EQ(LoadObject<CDataTable>(Table->GetGUID()), Table.Get());
    EXPECT_EQ(LoadObject<CPackage>(Table->GetGUID()), nullptr);
    EXPECT_EQ(FindObject<CPackage>(Table->GetGUID()), nullptr);
    EXPECT_EQ(LoadObject<CDataTable>(FGuid::New()), nullptr);
}
