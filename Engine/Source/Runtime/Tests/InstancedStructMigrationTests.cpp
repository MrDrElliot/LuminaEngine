#include <gtest/gtest.h>

#include "Core/Object/Class.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Object/InstancedStruct.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Versioning/CoreVersion.h"
#include "Scripting/ScriptTypeRegistry.h"
#include "Scripting/ScriptStruct.h"
#include "ScriptTestUtil.h"

using namespace Lumina;
using namespace Lumina::Scripting;

namespace
{
    // A standalone layout, which is what a script reload mints fresh for every live type.
    CScriptStruct* BuildLayout(const FScriptExportSchema& Schema)
    {
        CScriptStruct* Layout = NewObjectUnowned<CScriptStruct>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        if (Layout == nullptr || !Layout->BuildFromSchema(Schema))
        {
            return nullptr;
        }
        return Layout;
    }
}

// The old blob has the old layout, so reading it at the new layout's offsets silently shifts every field.
TEST(InstancedStructMigration, ReorderedFieldsMigrateByNameNotByOffset)
{
    FScriptExportSchema Before;
    Before.Fields.Add(ScriptTest::ScalarField("Alpha", EPropertyTypeFlags::Int32));
    Before.Fields.Add(ScriptTest::ScalarField("Beta", EPropertyTypeFlags::Float));
    Before.Fields.Add(ScriptTest::ScalarField("Gamma", EPropertyTypeFlags::Int32));

    // Same names, deliberately different order, which is what inserting a field upstream produces.
    FScriptExportSchema After;
    After.Fields.Add(ScriptTest::ScalarField("Gamma", EPropertyTypeFlags::Int32));
    After.Fields.Add(ScriptTest::ScalarField("Alpha", EPropertyTypeFlags::Int32));
    After.Fields.Add(ScriptTest::ScalarField("Beta", EPropertyTypeFlags::Float));

    CScriptStruct* Old = BuildLayout(Before);
    CScriptStruct* New = BuildLayout(After);
    ASSERT_NE(Old, nullptr);
    ASSERT_NE(New, nullptr);

    TVector<uint8> OldBytes(Old->GetAlignedSize(), 0);
    TVector<uint8> NewBytes(New->GetAlignedSize(), 0);
    Old->InitializeStruct(OldBytes.GetData());
    New->InitializeStruct(NewBytes.GetData());

    *Old->GetProperty(FName("Alpha"))->GetValuePtr<int32>(OldBytes.GetData()) = 11;
    *Old->GetProperty(FName("Beta"))->GetValuePtr<float>(OldBytes.GetData())  = 2.5f;
    *Old->GetProperty(FName("Gamma"))->GetValuePtr<int32>(OldBytes.GetData()) = 33;

    MigrateStructByFieldName(Old, OldBytes.GetData(), New, NewBytes.GetData());

    EXPECT_EQ(*New->GetProperty(FName("Alpha"))->GetValuePtr<int32>(NewBytes.GetData()), 11)
        << "Alpha must follow its name across the reorder";
    EXPECT_FLOAT_EQ(*New->GetProperty(FName("Beta"))->GetValuePtr<float>(NewBytes.GetData()), 2.5f);
    EXPECT_EQ(*New->GetProperty(FName("Gamma"))->GetValuePtr<int32>(NewBytes.GetData()), 33);

    Old->DestroyStruct(OldBytes.GetData());
    New->DestroyStruct(NewBytes.GetData());
}

// A number that changed kind converts by value, the way loading a saved file does, rather than having its bits reinterpreted.
TEST(InstancedStructMigration, ARetypedNumberConvertsRatherThanReinterpreting)
{
    FScriptExportSchema Before;
    Before.Fields.Add(ScriptTest::ScalarField("Value", EPropertyTypeFlags::Int32));
    Before.Fields.Add(ScriptTest::ScalarField("Kept", EPropertyTypeFlags::Int32));

    FScriptExportSchema After;
    After.Fields.Add(ScriptTest::ScalarField("Value", EPropertyTypeFlags::Float));
    After.Fields.Add(ScriptTest::ScalarField("Kept", EPropertyTypeFlags::Int32));

    CScriptStruct* Old = BuildLayout(Before);
    CScriptStruct* New = BuildLayout(After);
    ASSERT_NE(Old, nullptr);
    ASSERT_NE(New, nullptr);

    TVector<uint8> OldBytes(Old->GetAlignedSize(), 0);
    TVector<uint8> NewBytes(New->GetAlignedSize(), 0);
    Old->InitializeStruct(OldBytes.GetData());
    New->InitializeStruct(NewBytes.GetData());

    *Old->GetProperty(FName("Value"))->GetValuePtr<int32>(OldBytes.GetData()) = 1078530011;
    *Old->GetProperty(FName("Kept"))->GetValuePtr<int32>(OldBytes.GetData())  = 7;
    *New->GetProperty(FName("Value"))->GetValuePtr<float>(NewBytes.GetData()) = 0.0f;

    MigrateStructByFieldName(Old, OldBytes.GetData(), New, NewBytes.GetData());

    EXPECT_FLOAT_EQ(*New->GetProperty(FName("Value"))->GetValuePtr<float>(NewBytes.GetData()), 1078530011.0f)
        << "the int's value must arrive as a float, not its bits";
    EXPECT_EQ(*New->GetProperty(FName("Kept"))->GetValuePtr<int32>(NewBytes.GetData()), 7)
        << "a field that did not change still migrates";

    Old->DestroyStruct(OldBytes.GetData());
    New->DestroyStruct(NewBytes.GetData());
}

// A field the new layout dropped, and one it added, must both be handled without disturbing the other.
TEST(InstancedStructMigration, AddedAndRemovedFieldsAreHandled)
{
    FScriptExportSchema Before;
    Before.Fields.Add(ScriptTest::ScalarField("Survives", EPropertyTypeFlags::Int32));
    Before.Fields.Add(ScriptTest::ScalarField("Removed", EPropertyTypeFlags::Int32));

    FScriptExportSchema After;
    After.Fields.Add(ScriptTest::ScalarField("Added", EPropertyTypeFlags::Int32));
    After.Fields.Add(ScriptTest::ScalarField("Survives", EPropertyTypeFlags::Int32));

    CScriptStruct* Old = BuildLayout(Before);
    CScriptStruct* New = BuildLayout(After);
    ASSERT_NE(Old, nullptr);
    ASSERT_NE(New, nullptr);

    TVector<uint8> OldBytes(Old->GetAlignedSize(), 0);
    TVector<uint8> NewBytes(New->GetAlignedSize(), 0);
    Old->InitializeStruct(OldBytes.GetData());
    New->InitializeStruct(NewBytes.GetData());

    *Old->GetProperty(FName("Survives"))->GetValuePtr<int32>(OldBytes.GetData()) = 42;
    *Old->GetProperty(FName("Removed"))->GetValuePtr<int32>(OldBytes.GetData())  = 99;
    *New->GetProperty(FName("Added"))->GetValuePtr<int32>(NewBytes.GetData())    = 5;

    MigrateStructByFieldName(Old, OldBytes.GetData(), New, NewBytes.GetData());

    EXPECT_EQ(*New->GetProperty(FName("Survives"))->GetValuePtr<int32>(NewBytes.GetData()), 42);
    EXPECT_EQ(*New->GetProperty(FName("Added"))->GetValuePtr<int32>(NewBytes.GetData()), 5)
        << "a field the old layout never had keeps whatever the new layout initialized it to";
    EXPECT_EQ(New->GetProperty(FName("Removed")), nullptr);

    Old->DestroyStruct(OldBytes.GetData());
    New->DestroyStruct(NewBytes.GetData());
}

// A storage-owning field has to deep copy, or the two layouts would end up sharing one buffer.
TEST(InstancedStructMigration, StorageOwningFieldsDeepCopy)
{
    FScriptExportSchema Schema;
    Schema.Fields.Add(ScriptTest::ScalarField("Pad", EPropertyTypeFlags::Int32));
    Schema.Fields.Add(ScriptTest::ScalarField("Text", EPropertyTypeFlags::String));

    FScriptExportSchema Reordered;
    Reordered.Fields.Add(ScriptTest::ScalarField("Text", EPropertyTypeFlags::String));
    Reordered.Fields.Add(ScriptTest::ScalarField("Pad", EPropertyTypeFlags::Int32));

    CScriptStruct* Old = BuildLayout(Schema);
    CScriptStruct* New = BuildLayout(Reordered);
    ASSERT_NE(Old, nullptr);
    ASSERT_NE(New, nullptr);

    TVector<uint8> OldBytes(Old->GetAlignedSize(), 0);
    TVector<uint8> NewBytes(New->GetAlignedSize(), 0);
    Old->InitializeStruct(OldBytes.GetData());
    New->InitializeStruct(NewBytes.GetData());

    *Old->GetProperty(FName("Text"))->GetValuePtr<FString>(OldBytes.GetData()) = "carried across";

    MigrateStructByFieldName(Old, OldBytes.GetData(), New, NewBytes.GetData());

    EXPECT_EQ(*New->GetProperty(FName("Text"))->GetValuePtr<FString>(NewBytes.GetData()), FString("carried across"));

    // Destroying the source must leave the destination's own copy intact.
    Old->DestroyStruct(OldBytes.GetData());
    EXPECT_EQ(*New->GetProperty(FName("Text"))->GetValuePtr<FString>(NewBytes.GetData()), FString("carried across"))
        << "the migrated string must be its own allocation, not a shared buffer";

    New->DestroyStruct(NewBytes.GetData());
}

// A reload drops the registry's ref first, so a value nobody touched since still has to destroy through its old type.
TEST(InstancedStructMigration, ValueOutlivesItsTypesRegistryRef)
{
    FScriptExportSchema Schema;
    Schema.Fields.Add(ScriptTest::ScalarField("Text", EPropertyTypeFlags::String));

    TStrongObjectPtr<CScriptStruct> RegistryRef = BuildLayout(Schema);
    ASSERT_TRUE(RegistryRef.IsValid());
    RegistryRef->Metadata.AddValue("ScriptTypeName", "ReloadProbeRow");

    {
        FInstancedStruct Value;
        Value.InitializeAs(RegistryRef.Get());
        *RegistryRef->GetProperty(FName("Text"))->GetValuePtr<FString>(Value.GetMutableMemory()) =
            "long enough to live on the heap rather than inline";

        RegistryRef = nullptr;
    }

    ScriptTest::PublishStructs({ ScriptTest::StructDefinition("ReloadProbeRow", Schema) });
    CScriptStruct* Published = FScriptStructRegistry::Get().Find(FName("ReloadProbeRow"));
    ASSERT_NE(Published, nullptr);

    FInstancedStruct Value;
    Value.InitializeAs(Published);
    ScriptTest::PublishStructs({});

    // The type is gone from the registry, so the value migrates to nothing, destroying its old contents on the way.
    EXPECT_FALSE(Value.IsValid());
}

// A reload mints a new type for the same name; a value nobody touched since still holds the old one.
TEST(InstancedStructMigration, IdenticalRefreshesBothSidesBeforeComparing)
{
    FScriptExportSchema Before;
    Before.Fields.Add(ScriptTest::ScalarField("Value", EPropertyTypeFlags::Int32));
    ScriptTest::PublishStructs({ ScriptTest::StructDefinition("IdenticalReloadProbeRow", Before) });
    CScriptStruct* Original = FScriptStructRegistry::Get().Find(FName("IdenticalReloadProbeRow"));
    ASSERT_NE(Original, nullptr);

    FInstancedStruct A;
    FInstancedStruct B;
    A.InitializeAs(Original);
    B.InitializeAs(Original);
    *Original->GetProperty(FName("Value"))->GetValuePtr<int32>(A.GetMutableMemory()) = 7;
    *Original->GetProperty(FName("Value"))->GetValuePtr<int32>(B.GetMutableMemory()) = 7;

    // A field is added, so the layout changes and the reload must mint a new type for this name.
    FScriptExportSchema After;
    After.Fields.Add(ScriptTest::ScalarField("Value", EPropertyTypeFlags::Int32));
    After.Fields.Add(ScriptTest::ScalarField("Extra", EPropertyTypeFlags::Int32));
    ScriptTest::PublishStructs({ ScriptTest::StructDefinition("IdenticalReloadProbeRow", After) });
    CScriptStruct* Reloaded = FScriptStructRegistry::Get().Find(FName("IdenticalReloadProbeRow"));
    ASSERT_NE(Reloaded, nullptr);
    ASSERT_NE(Reloaded, Original) << "the reshape must have minted a new type for this to test anything";

    // Only B is touched, so it refreshes to the reloaded type while A still holds the stale one.
    B.GetMemory();

    EXPECT_TRUE(A.Identical(B)) << "Identical must refresh both sides before comparing, not compare a stale type against a fresh one";
}

namespace InstancedStructMigrationTestsInternal
{
    TSharedPtr<FScriptExportType> MakeType(EPropertyTypeFlags Kind)
    {
        TSharedPtr<FScriptExportType> Type = MakeShared<FScriptExportType>();
        Type->Kind = Kind;
        return Type;
    }

    FScriptExportField MakeField(const char* Name, TSharedPtr<FScriptExportType> Type)
    {
        FScriptExportField Field;
        Field.Name = FName(Name);
        Field.Type = std::move(Type);
        return Field;
    }

    FScriptExportField ListField(const char* Name, TSharedPtr<FScriptExportType> Element)
    {
        TSharedPtr<FScriptExportType> List = MakeType(EPropertyTypeFlags::Vector);
        List->ElementType = std::move(Element);
        return MakeField(Name, std::move(List));
    }

    TSharedPtr<FScriptExportType> StructType(const char* StructName)
    {
        TSharedPtr<FScriptExportType> Type = MakeType(EPropertyTypeFlags::Struct);
        Type->NativeName = FName(StructName);
        return Type;
    }

    struct FMigratedPair
    {
        CScriptStruct*  Old = nullptr;
        CScriptStruct*  New = nullptr;
        TVector<uint8>  OldBytes;
        TVector<uint8>  NewBytes;

        ~FMigratedPair()
        {
            if (Old != nullptr) { Old->DestroyStruct(OldBytes.GetData()); }
            if (New != nullptr) { New->DestroyStruct(NewBytes.GetData()); }
        }
    };
}

TEST(InstancedStructMigration, AWidenedNumberKeepsItsValueAndANarrowedOneThatDoesNotFitIsLeftAlone)
{
    FScriptExportSchema Before;
    Before.Fields.Add(ScriptTest::ScalarField("Small", EPropertyTypeFlags::Int32));
    Before.Fields.Add(ScriptTest::ScalarField("Huge", EPropertyTypeFlags::Int64));
    Before.Fields.Add(ScriptTest::ScalarField("Exact", EPropertyTypeFlags::Int64));

    FScriptExportSchema After;
    After.Fields.Add(ScriptTest::ScalarField("Small", EPropertyTypeFlags::Int64));
    After.Fields.Add(ScriptTest::ScalarField("Huge", EPropertyTypeFlags::Int32));
    After.Fields.Add(ScriptTest::ScalarField("Exact", EPropertyTypeFlags::UInt64));

    InstancedStructMigrationTestsInternal::FMigratedPair Pair;
    Pair.Old = BuildLayout(Before);
    Pair.New = BuildLayout(After);
    ASSERT_NE(Pair.Old, nullptr);
    ASSERT_NE(Pair.New, nullptr);
    Pair.OldBytes.SetNum(Pair.Old->GetAlignedSize());
    Pair.NewBytes.SetNum(Pair.New->GetAlignedSize());
    Pair.Old->InitializeStruct(Pair.OldBytes.GetData());
    Pair.New->InitializeStruct(Pair.NewBytes.GetData());

    *Pair.Old->GetProperty(FName("Small"))->GetValuePtr<int32>(Pair.OldBytes.GetData()) = 42;
    *Pair.Old->GetProperty(FName("Huge"))->GetValuePtr<int64>(Pair.OldBytes.GetData()) = 3948752093457239045ll;
    *Pair.Old->GetProperty(FName("Exact"))->GetValuePtr<int64>(Pair.OldBytes.GetData()) = 9007199254740993ll;

    MigrateStructByFieldName(Pair.Old, Pair.OldBytes.GetData(), Pair.New, Pair.NewBytes.GetData());

    EXPECT_EQ(*Pair.New->GetProperty(FName("Small"))->GetValuePtr<int64>(Pair.NewBytes.GetData()), 42);
    EXPECT_EQ(*Pair.New->GetProperty(FName("Huge"))->GetValuePtr<int32>(Pair.NewBytes.GetData()), 0) << "a value that does not fit must not wrap";
    EXPECT_EQ(*Pair.New->GetProperty(FName("Exact"))->GetValuePtr<uint64>(Pair.NewBytes.GetData()), 9007199254740993ull) << "an integer must not round through a double";
}

TEST(InstancedStructMigration, AListWhoseElementWidenedConvertsEachElement)
{
    using namespace InstancedStructMigrationTestsInternal;

    FScriptExportSchema Before;
    Before.Fields.Add(ListField("Numbers", MakeType(EPropertyTypeFlags::Int32)));
    FScriptExportSchema After;
    After.Fields.Add(ListField("Numbers", MakeType(EPropertyTypeFlags::Int64)));

    FMigratedPair Pair;
    Pair.Old = BuildLayout(Before);
    Pair.New = BuildLayout(After);
    ASSERT_NE(Pair.Old, nullptr);
    ASSERT_NE(Pair.New, nullptr);
    Pair.OldBytes.SetNum(Pair.Old->GetAlignedSize());
    Pair.NewBytes.SetNum(Pair.New->GetAlignedSize());
    Pair.Old->InitializeStruct(Pair.OldBytes.GetData());
    Pair.New->InitializeStruct(Pair.NewBytes.GetData());

    const FArrayProperty* OldList = static_cast<const FArrayProperty*>(Pair.Old->GetProperty(FName("Numbers")));
    const FArrayProperty* NewList = static_cast<const FArrayProperty*>(Pair.New->GetProperty(FName("Numbers")));
    void* OldValue = OldList->GetValuePtr<void>(Pair.OldBytes.GetData());
    void* NewValue = NewList->GetValuePtr<void>(Pair.NewBytes.GetData());
    for (int32 Value : { 1, 2, -3, 4, 5 })
    {
        OldList->Add(OldValue, &Value);
    }

    MigrateStructByFieldName(Pair.Old, Pair.OldBytes.GetData(), Pair.New, Pair.NewBytes.GetData());

    ASSERT_EQ(NewList->Num(NewValue), 5) << "the count must come from the old list, not from its bytes read at the new stride";
    const int64 Expected[] = { 1, 2, -3, 4, 5 };
    for (int32 Index = 0; Index < 5; ++Index)
    {
        EXPECT_EQ(*static_cast<int64*>(NewList->GetAt(NewValue, Index)), Expected[Index]) << "element " << Index;
    }
}

TEST(InstancedStructMigration, AReshapedStructInAListAndInAFieldMigratesByName)
{
    using namespace InstancedStructMigrationTestsInternal;

    FScriptExportSchema ItemBefore;
    ItemBefore.Fields.Add(ScriptTest::ScalarField("Count", EPropertyTypeFlags::Int32));
    ItemBefore.Fields.Add(ScriptTest::ScalarField("Label", EPropertyTypeFlags::String));
    ScriptTest::PublishStructs({ ScriptTest::StructDefinition("MigrationTest_Item", std::move(ItemBefore)) });

    FScriptExportSchema OuterSchema;
    OuterSchema.Fields.Add(ListField("Items", StructType("MigrationTest_Item")));
    OuterSchema.Fields.Add(MakeField("Nested", StructType("MigrationTest_Item")));

    FMigratedPair Pair;
    Pair.Old = BuildLayout(OuterSchema);
    ASSERT_NE(Pair.Old, nullptr);
    Pair.OldBytes.SetNum(Pair.Old->GetAlignedSize());
    Pair.Old->InitializeStruct(Pair.OldBytes.GetData());

    const CStruct* OldItem = FScriptStructRegistry::Get().Find(FName("MigrationTest_Item"));
    ASSERT_NE(OldItem, nullptr);
    const FArrayProperty* OldItems = static_cast<const FArrayProperty*>(Pair.Old->GetProperty(FName("Items")));
    void* OldItemsValue = OldItems->GetValuePtr<void>(Pair.OldBytes.GetData());
    OldItems->SetNum(OldItemsValue, 2);
    for (int32 Index = 0; Index < 2; ++Index)
    {
        void* Element = OldItems->GetAt(OldItemsValue, Index);
        *OldItem->GetProperty(FName("Count"))->GetValuePtr<int32>(Element) = Index + 7;
        *OldItem->GetProperty(FName("Label"))->GetValuePtr<FString>(Element) = Index == 0 ? "first label long enough for the heap" : "second";
    }
    void* OldNested = Pair.Old->GetProperty(FName("Nested"))->GetValuePtr<void>(Pair.OldBytes.GetData());
    *OldItem->GetProperty(FName("Count"))->GetValuePtr<int32>(OldNested) = 9;
    *OldItem->GetProperty(FName("Label"))->GetValuePtr<FString>(OldNested) = "nested";

    // A field is prepended, so every old offset is wrong under the new layout.
    FScriptExportSchema ItemAfter;
    ItemAfter.Fields.Add(ScriptTest::ScalarField("Extra", EPropertyTypeFlags::Int64));
    ItemAfter.Fields.Add(ScriptTest::ScalarField("Count", EPropertyTypeFlags::Int32));
    ItemAfter.Fields.Add(ScriptTest::ScalarField("Label", EPropertyTypeFlags::String));
    ItemAfter.Fields.Add(ScriptTest::ScalarField("Weight", EPropertyTypeFlags::Double));
    ScriptTest::PublishStructs({ ScriptTest::StructDefinition("MigrationTest_Item", std::move(ItemAfter)) });

    Pair.New = BuildLayout(OuterSchema);
    ASSERT_NE(Pair.New, nullptr);
    Pair.NewBytes.SetNum(Pair.New->GetAlignedSize());
    Pair.New->InitializeStruct(Pair.NewBytes.GetData());

    const CStruct* NewItem = FScriptStructRegistry::Get().Find(FName("MigrationTest_Item"));
    ASSERT_NE(NewItem, nullptr);
    ASSERT_NE(NewItem, OldItem) << "the reshape must have minted a new layout for this to test anything";

    MigrateStructByFieldName(Pair.Old, Pair.OldBytes.GetData(), Pair.New, Pair.NewBytes.GetData());

    const FArrayProperty* NewItems = static_cast<const FArrayProperty*>(Pair.New->GetProperty(FName("Items")));
    void* NewItemsValue = NewItems->GetValuePtr<void>(Pair.NewBytes.GetData());
    ASSERT_EQ(NewItems->Num(NewItemsValue), 2);
    for (int32 Index = 0; Index < 2; ++Index)
    {
        void* Element = NewItems->GetAt(NewItemsValue, Index);
        EXPECT_EQ(*NewItem->GetProperty(FName("Count"))->GetValuePtr<int32>(Element), Index + 7);
        EXPECT_EQ(*NewItem->GetProperty(FName("Label"))->GetValuePtr<FString>(Element), Index == 0 ? FString("first label long enough for the heap") : FString("second"));
        EXPECT_EQ(*NewItem->GetProperty(FName("Extra"))->GetValuePtr<int64>(Element), 0);
    }

    void* NewNested = Pair.New->GetProperty(FName("Nested"))->GetValuePtr<void>(Pair.NewBytes.GetData());
    EXPECT_EQ(*NewItem->GetProperty(FName("Count"))->GetValuePtr<int32>(NewNested), 9);
    EXPECT_EQ(*NewItem->GetProperty(FName("Label"))->GetValuePtr<FString>(NewNested), FString("nested"));
}

namespace InstancedStructMigrationTestsInternal
{
    // Saves a list of ints under one layout and loads it into a layout whose list holds another kind.
    TVector<uint8> SaveIntList(CScriptStruct* Layout, std::initializer_list<int32> Values, int32 FileVersion)
    {
        TVector<uint8> Memory(Layout->GetAlignedSize());
        Layout->InitializeStruct(Memory.GetData());
        const FArrayProperty* List = static_cast<const FArrayProperty*>(Layout->GetProperty(FName("Numbers")));
        void* ListValue = List->GetValuePtr<void>(Memory.GetData());
        for (int32 Value : Values)
        {
            List->Add(ListValue, &Value);
        }

        TVector<uint8> Bytes;
        FMemoryWriter Writer(Bytes);
        Writer.SetFileVersion(FileVersion);
        Layout->SerializeProperties(Writer, Memory.GetData());
        Layout->DestroyStruct(Memory.GetData());
        return Bytes;
    }
}

TEST(ArrayElementKind, AListSavedAsIntsLoadsIntoLongsAndFloatsByValue)
{
    using namespace InstancedStructMigrationTestsInternal;

    FScriptExportSchema Ints;
    Ints.Fields.Add(ListField("Numbers", MakeType(EPropertyTypeFlags::Int32)));
    CScriptStruct* Saved = BuildLayout(Ints);
    ASSERT_NE(Saved, nullptr);
    const TVector<uint8> Bytes = SaveIntList(Saved, { 1, -2, 300000 }, Global::GPackageFileLuminaVersion.FileVersion);

    for (EPropertyTypeFlags Kind : { EPropertyTypeFlags::Int64, EPropertyTypeFlags::Float })
    {
        FScriptExportSchema Retyped;
        Retyped.Fields.Add(ListField("Numbers", MakeType(Kind)));
        CScriptStruct* Loaded = BuildLayout(Retyped);
        ASSERT_NE(Loaded, nullptr);

        TVector<uint8> Memory(Loaded->GetAlignedSize());
        Loaded->InitializeStruct(Memory.GetData());
        FMemoryReader Reader(Bytes);
        Loaded->SerializeProperties(Reader, Memory.GetData());

        const FArrayProperty* List = static_cast<const FArrayProperty*>(Loaded->GetProperty(FName("Numbers")));
        void* ListValue = List->GetValuePtr<void>(Memory.GetData());
        ASSERT_EQ(List->Num(ListValue), 3);
        const double Expected[] = { 1.0, -2.0, 300000.0 };
        for (int32 Index = 0; Index < 3; ++Index)
        {
            const double Read = Kind == EPropertyTypeFlags::Int64 ? static_cast<double>(*static_cast<int64*>(List->GetAt(ListValue, Index)))
                                                                    : static_cast<double>(*static_cast<float*>(List->GetAt(ListValue, Index)));
            EXPECT_EQ(Read, Expected[Index]) << PropertyTypeToString(Kind) << " element " << Index;
        }
        Loaded->DestroyStruct(Memory.GetData());
    }
}

TEST(ArrayElementKind, AnOlderFileWithoutTheKindStillWidensWithinItsFamily)
{
    using namespace InstancedStructMigrationTestsInternal;

    const int32 OlderVersion = static_cast<int32>(ELuminaEngineVersion::ARRAY_ELEMENT_KIND) - 1;

    FScriptExportSchema Ints;
    Ints.Fields.Add(ListField("Numbers", MakeType(EPropertyTypeFlags::Int32)));
    CScriptStruct* Saved = BuildLayout(Ints);
    ASSERT_NE(Saved, nullptr);
    const TVector<uint8> Bytes = SaveIntList(Saved, { 5, 6, -7, 8 }, OlderVersion);

    FScriptExportSchema Longs;
    Longs.Fields.Add(ListField("Numbers", MakeType(EPropertyTypeFlags::Int64)));
    CScriptStruct* Loaded = BuildLayout(Longs);
    ASSERT_NE(Loaded, nullptr);

    TVector<uint8> Memory(Loaded->GetAlignedSize());
    Loaded->InitializeStruct(Memory.GetData());
    FMemoryReader Reader(Bytes);
    Reader.SetFileVersion(OlderVersion);
    Loaded->SerializeProperties(Reader, Memory.GetData());

    const FArrayProperty* List = static_cast<const FArrayProperty*>(Loaded->GetProperty(FName("Numbers")));
    void* ListValue = List->GetValuePtr<void>(Memory.GetData());
    ASSERT_EQ(List->Num(ListValue), 4);
    const int64 Expected[] = { 5, 6, -7, 8 };
    for (int32 Index = 0; Index < 4; ++Index)
    {
        EXPECT_EQ(*static_cast<int64*>(List->GetAt(ListValue, Index)), Expected[Index]) << "element " << Index;
    }
    Loaded->DestroyStruct(Memory.GetData());
}
