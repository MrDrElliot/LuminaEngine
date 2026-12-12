#include <gtest/gtest.h>

#include "Assets/Asset.h"
#include "Assets/AssetTypes/DataAsset/DataAsset.h"
#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "GUID/GUID.h"
#include "Scripting/InteropTestLibrary.h"
#include "World/World.h"

using namespace Lumina;

namespace
{
    TStrongObjectPtr<CDataAsset> NewAsset()
    {
        RegisterPendingTypes();
        return TStrongObjectPtr<CDataAsset>(NewObject<CDataAsset>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    }
}

TEST(AssetExtensions, FindOrAddKeepsOneExtensionPerType)
{
    const TStrongObjectPtr<CDataAsset> Asset = NewAsset();
    EXPECT_EQ(Asset->FindExtension<SInteropTestExtension>(), nullptr);

    Asset->FindOrAddExtension<SInteropTestExtension>().Level = 3;
    Asset->FindOrAddExtension<SInteropTestExtension>().Level += 1;

    ASSERT_EQ(Asset->GetExtensionCount(), 1);
    ASSERT_NE(Asset->FindExtension<SInteropTestExtension>(), nullptr);
    EXPECT_EQ(Asset->FindExtension<SInteropTestExtension>()->Level, 4);
}

TEST(AssetExtensions, ABaseTypeFindsAndRemovesDerivedExtensions)
{
    const TStrongObjectPtr<CDataAsset> Asset = NewAsset();
    SInteropTestDerivedExtension& Derived = Asset->FindOrAddExtension<SInteropTestDerivedExtension>();
    Derived.Level = 9;
    Derived.Scale = 2.5f;

    const SInteropTestExtension* AsBase = Asset->FindExtension<SInteropTestExtension>();
    ASSERT_NE(AsBase, nullptr);
    EXPECT_EQ(AsBase->Level, 9);

    EXPECT_EQ(Asset->RemoveExtensions<SInteropTestExtension>(), 1);

    // A derived request never matches a plain base instance.
    Asset->FindOrAddExtension<SInteropTestExtension>();
    EXPECT_EQ(Asset->FindExtension<SInteropTestDerivedExtension>(), nullptr);

    EXPECT_EQ(Asset->RemoveExtensions<SInteropTestExtension>(), 1);
    EXPECT_EQ(Asset->GetExtensionCount(), 0);
}

TEST(AssetExtensions, ExtensionsRoundTripThroughSerialization)
{
    const TStrongObjectPtr<CDataAsset> Written = NewAsset();
    SInteropTestDerivedExtension& Derived = Written->FindOrAddExtension<SInteropTestDerivedExtension>();
    Derived.Level = 7;
    Derived.Scale = 0.5f;
    Written->FindOrAddExtension<SInteropTestExtension>().Level = 2;

    TVector<uint8> Bytes;
    FMemoryWriter Writer(Bytes);
    Written->Serialize(Writer);

    const TStrongObjectPtr<CDataAsset> Read = NewAsset();
    FMemoryReader Reader(Bytes);
    Read->Serialize(Reader);

    ASSERT_EQ(Read->GetExtensionCount(), 2);
    const SInteropTestDerivedExtension* ReadDerived = Read->FindExtension<SInteropTestDerivedExtension>();
    ASSERT_NE(ReadDerived, nullptr);
    EXPECT_EQ(ReadDerived->Level, 7);
    EXPECT_FLOAT_EQ(ReadDerived->Scale, 0.5f);
    EXPECT_EQ(Read->GetExtensions()[1].GetPtr<SInteropTestExtension>()->Level, 2);
}

TEST(AssetExtensions, DataSavedBeforeExtensionsLoadsWithNone)
{
    const TStrongObjectPtr<CDataAsset> Written = NewAsset();
    TVector<uint8> Bytes;
    FMemoryWriter Writer(Bytes);
    CObject::StaticClass()->SerializeProperties(Writer, Written.Get());

    const TStrongObjectPtr<CDataAsset> Read = NewAsset();
    FMemoryReader Reader(Bytes);
    Read->Serialize(Reader);

    EXPECT_EQ(Read->GetExtensionCount(), 0);
    EXPECT_EQ(Reader.Tell(), (int64)Bytes.Num());
}

TEST(AssetExtensions, ScriptAddsOnlyExtensionTypesByName)
{
    const TStrongObjectPtr<CDataAsset> Asset = NewAsset();
    EXPECT_EQ(Asset->FindOrAddExtensionNamed(FName("SInteropOpaqueStruct")), nullptr);
    EXPECT_EQ(Asset->FindOrAddExtensionNamed(FName("NoSuchStruct")), nullptr);
    EXPECT_NE(Asset->FindOrAddExtensionNamed(FName("SInteropTestExtension")), nullptr);
    EXPECT_EQ(Asset->GetExtensionAt(0), Asset->FindExtension(SInteropTestExtension::StaticStruct()));
    EXPECT_EQ(Asset->GetExtensionAt(1), nullptr);

    Asset->RemoveExtensionAt(0);
    EXPECT_EQ(Asset->GetExtensionCount(), 0);
}

TEST(AssetExtensions, EveryAssetTypeDerivesFromTheAssetBase)
{
    RegisterPendingTypes();
    EXPECT_TRUE(CDataTable::StaticClass()->IsChildOf(CAsset::StaticClass()));
    EXPECT_TRUE(CTexture::StaticClass()->IsChildOf(CAsset::StaticClass()));
    EXPECT_TRUE(CWorld::StaticClass()->IsChildOf(CAsset::StaticClass()));

    const TStrongObjectPtr<CDataTable> Table(NewObject<CDataTable>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    EXPECT_TRUE(Table->IsAsset());
}

TEST(AssetExtensions, AddingOrRemovingLeavesThePackageUnsaved)
{
    RegisterPendingTypes();
    CPackage* Package = CPackage::CreatePackage("/AssetExtensionTests/Dirty");
    CDataAsset* Asset = NewObjectUnowned<CDataAsset>(Package, "Dirty");
    Package->ClearDirty();

    Asset->FindOrAddExtension<SInteropTestExtension>();
    EXPECT_TRUE(Package->IsDirty());

    Package->ClearDirty();
    Asset->FindOrAddExtension<SInteropTestExtension>();
    EXPECT_EQ(Asset->RemoveExtensions<SInteropTestDerivedExtension>(), 0);
    EXPECT_FALSE(Package->IsDirty()) << "finding an existing extension or removing nothing changes no data";

    EXPECT_EQ(Asset->RemoveExtensions<SInteropTestExtension>(), 1);
    EXPECT_TRUE(Package->IsDirty());
}
