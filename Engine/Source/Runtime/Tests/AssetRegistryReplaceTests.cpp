#include <gtest/gtest.h>

#include "AssetRegistryTestAccess.h"
#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "GUID/GUID.h"
#include <thread>

using namespace Lumina;

// A replace import writes a new asset with a fresh GUID into a file the registry already lists.
TEST(AssetRegistryReplace, ANewAssetAtAKnownPathReplacesTheOldEntry)
{
    const char* Path = "/RegistryReplace/Table";
    CPackage* Package = CPackage::CreatePackage(Path);
    ASSERT_NE(Package, nullptr);

    FAssetRegistry& Registry = FAssetRegistry::Get();

    CDataTable* Original = NewObjectUnowned<CDataTable>(Package, "Table");
    ASSERT_NE(Original, nullptr);
    Registry.AssetCreated(Original);
    ASSERT_NE(Registry.GetAssetByPath(Path), nullptr);

    CDataTable* Replacement = NewObjectUnowned<CDataTable>(Package, "TableReplacement");
    ASSERT_NE(Replacement, nullptr);
    ASSERT_NE(Original->GetGUID(), Replacement->GetGUID());
    Registry.AssetCreated(Replacement);

    const FAssetDataPtr ByPath = Registry.GetAssetByPath(Path);
    ASSERT_NE(ByPath, nullptr);
    EXPECT_EQ(ByPath->AssetGUID, Replacement->GetGUID());
    EXPECT_EQ(Registry.GetAssetByGUID(Original->GetGUID()), nullptr);

    const TVector<FAssetDataPtr> AtPath = Registry.FindByPredicate([&](const FAssetData& Data)
    {
        return Data.Path == ByPath->Path;
    });
    EXPECT_EQ(AtPath.Num(), 1);

    Registry.AssetDeleted(Replacement->GetGUID());
}

// Creating the same asset again must not leave a second entry behind under its old path.
TEST(AssetRegistryReplace, ReRegisteringAnAssetKeepsOneEntry)
{
    const char* Path = "/RegistryReplace/Again";
    CPackage* Package = CPackage::CreatePackage(Path);
    ASSERT_NE(Package, nullptr);

    FAssetRegistry& Registry = FAssetRegistry::Get();

    CDataTable* Table = NewObjectUnowned<CDataTable>(Package, "Again");
    ASSERT_NE(Table, nullptr);
    Registry.AssetCreated(Table);
    Registry.AssetCreated(Table);

    const TVector<FAssetDataPtr> WithGuid = Registry.FindByPredicate([&](const FAssetData& Data)
    {
        return Data.AssetGUID == Table->GetGUID();
    });
    EXPECT_EQ(WithGuid.Num(), 1);
    EXPECT_NE(Registry.GetAssetByPath(Path), nullptr);

    Registry.AssetDeleted(Table->GetGUID());
}

// A rename lists a new entry rather than editing the old one, so a reader holding the old one never sees its fields change under it.
TEST(AssetRegistryReplace, ARenameOnAnotherThreadLeavesAHeldEntryUnchanged)
{
    const char* Path = "/RegistryReplace/Renamed";
    CPackage* Package = CPackage::CreatePackage(Path);
    ASSERT_NE(Package, nullptr);

    FAssetRegistry& Registry = FAssetRegistry::Get();

    CDataTable* Table = NewObjectUnowned<CDataTable>(Package, "Renamed");
    ASSERT_NE(Table, nullptr);
    Registry.AssetCreated(Table);

    const FAssetDataPtr Held = Registry.GetAssetByGUID(Table->GetGUID());
    ASSERT_NE(Held, nullptr);
    const FFixedString OldPath = Held->Path;
    const FName OldName = Held->AssetName;
    const FFixedString NewPath("/RegistryReplace/RenamedTo.lasset");

    std::thread Renamer([&]
    {
        Registry.AssetRenamed(FStringView(*OldPath, OldPath.Len()), FStringView(*NewPath, NewPath.Len()));
    });
    Renamer.join();

    EXPECT_EQ(Held->Path, OldPath);
    EXPECT_EQ(Held->AssetName, OldName);

    const FAssetDataPtr Current = Registry.GetAssetByGUID(Table->GetGUID());
    ASSERT_NE(Current, nullptr);
    EXPECT_EQ(Current->Path, NewPath);
    EXPECT_EQ(Registry.GetAssetByPath(NewPath), Current);
    EXPECT_EQ(Registry.GetAssetByPath(OldPath), nullptr);

    Registry.AssetDeleted(Table->GetGUID());
}

// Renaming an entity file to beside a different world, the way a world rename moves its entity folder, must drop it from the old owner.
TEST(AssetRegistryReplace, RenamingAnEntityFileDropsItFromTheOldOwner)
{
    FAssetRegistry& Registry = FAssetRegistry::Get();

    const char* OldEntityPath = "/RegistryReplace/EntityRename/__ExternalEntities__/Level/AB/AB1234.lasset";
    const char* NewEntityPath = "/RegistryReplace/EntityRename/__ExternalEntities__/Renamed/AB/AB1234.lasset";

    const FGuid EntityGuid = FGuid::New();
    FAssetRegistryTestAccess::ReplaceEntry(Registry, FAssetData{ .AssetGUID = EntityGuid, .Path = FFixedString(OldEntityPath) });
    ASSERT_NE(FAssetRegistryTestAccess::FindSource(Registry, OldEntityPath), nullptr);

    Registry.AssetRenamed(OldEntityPath, NewEntityPath);

    EXPECT_EQ(FAssetRegistryTestAccess::FindSource(Registry, OldEntityPath), nullptr) << "the old owner must not still list the moved entity file";
    EXPECT_NE(FAssetRegistryTestAccess::FindSource(Registry, NewEntityPath), nullptr);

    Registry.AssetDeleted(EntityGuid);
}

// A dot in a folder name is not an extension, so listing an asset under it leaves the asset the folder name looks like alone.
TEST(AssetRegistryReplace, AnAssetUnderADottedFolderKeepsItsLookalikeSibling)
{
    FAssetRegistry& Registry = FAssetRegistry::Get();

    const char* SiblingPath = "/RegistryDotted/v1";
    CDataTable* Sibling = NewObjectUnowned<CDataTable>(CPackage::CreatePackage(SiblingPath), "v1");
    ASSERT_NE(Sibling, nullptr);
    Registry.AssetCreated(Sibling);

    CDataTable* Nested = NewObjectUnowned<CDataTable>(CPackage::CreatePackage("/RegistryDotted/v1.2/Mesh"), "Mesh");
    ASSERT_NE(Nested, nullptr);
    Registry.AssetCreated(Nested);

    const FAssetDataPtr Found = Registry.GetAssetByPath(SiblingPath);
    ASSERT_NE(Found, nullptr);
    EXPECT_EQ(Found->AssetGUID, Sibling->GetGUID());
    EXPECT_NE(Registry.GetAssetByGUID(Sibling->GetGUID()), nullptr);

    Registry.AssetDeleted(Nested->GetGUID());
    Registry.AssetDeleted(Sibling->GetGUID());
}

namespace
{
    FAssetData DiscoveredCopy(const FGuid& Guid, const char* Path)
    {
        FAssetData Data;
        Data.AssetGUID     = Guid;
        Data.AssetName     = "Skeleton";
        Data.AssetClass    = "CSkeleton";
        Data.Path          = Path;
        return Data;
    }
}

// The cache keeps only the copy listed last, so keeping either made the two files trade places on every launch.
TEST(AssetRegistryReplace, TwoFilesSharingAGuidAreBothDropped)
{
    FAssetRegistry& Registry = FAssetRegistry::Get();
    const FGuid Guid = FGuid::New();
    const char* First  = "/GuidClash/Edited/Skeleton.lasset";
    const char* Second = "/GuidClash/Stale/Skeleton.lasset";
    const char* Third  = "/GuidClash/Backup/Skeleton.lasset";

    for (const bool bFirstListedFirst : { true, false })
    {
        FAssetRegistryTestAccess::SetLastDiscovery(Registry, { FFixedString("/GuidClash") }, { FFixedString(First), FFixedString(Second), FFixedString(Third) });
        FAssetRegistryTestAccess::ReplaceEntry(Registry, DiscoveredCopy(Guid, bFirstListedFirst ? First : Second));
        FAssetRegistryTestAccess::ReplaceEntry(Registry, DiscoveredCopy(Guid, bFirstListedFirst ? Second : First));
        FAssetRegistryTestAccess::ReplaceEntry(Registry, DiscoveredCopy(Guid, Third));

        EXPECT_EQ(Registry.GetAssetByGUID(Guid), nullptr) << (bFirstListedFirst ? "first listed first" : "second listed first");
        EXPECT_EQ(Registry.GetAssetByPath(First), nullptr);
        EXPECT_EQ(Registry.GetAssetByPath(Second), nullptr);
        EXPECT_EQ(Registry.GetAssetByPath(Third), nullptr) << "a later copy must not slip in once the clash is found";
    }

    FAssetRegistryTestAccess::SetLastDiscovery(Registry, {}, {});
}

// A file moved outside the editor keeps its GUID, and its old path is gone from disk, so the new path takes over.
TEST(AssetRegistryReplace, AFileMovedOutsideTheEditorTakesItsNewPath)
{
    FAssetRegistry& Registry = FAssetRegistry::Get();
    const FGuid Guid = FGuid::New();
    const char* OldPath = "/GuidMove/Before/Skeleton.lasset";
    const char* NewPath = "/GuidMove/After/Skeleton.lasset";

    FAssetRegistryTestAccess::ReplaceEntry(Registry, DiscoveredCopy(Guid, OldPath));
    FAssetRegistryTestAccess::SetLastDiscovery(Registry, { FFixedString("/GuidMove") }, { FFixedString(NewPath) });
    FAssetRegistryTestAccess::ReplaceEntry(Registry, DiscoveredCopy(Guid, NewPath));

    const FAssetDataPtr Moved = Registry.GetAssetByGUID(Guid);
    ASSERT_NE(Moved, nullptr);
    EXPECT_EQ(Moved->Path, FFixedString(NewPath));
    EXPECT_EQ(Registry.GetAssetByPath(OldPath), nullptr);

    Registry.AssetDeleted(Guid);
    FAssetRegistryTestAccess::SetLastDiscovery(Registry, {}, {});
}
