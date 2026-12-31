#include <gtest/gtest.h>

#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "Assets/AssetTypes/DataTable/DataTableCSV.h"
#include "Core/Object/ObjectCore.h"
#include "GUID/GUID.h"
#include "Scripting/InteropTestLibrary.h"

using namespace Lumina;

namespace
{
    TStrongObjectPtr<CDataTable> NewTable(CStruct* RowStruct, const char* RowName)
    {
        TStrongObjectPtr<CDataTable> Table(NewObject<CDataTable>(nullptr, NAME_None, FGuid::New(), OF_Transient));
        Table->SetRowStruct(RowStruct);
        Table->AddRow(FName(RowName));
        return Table;
    }

    SDataTableRowHandle MakeHandle(const TStrongObjectPtr<CDataTable>& Table, const char* RowName)
    {
        SDataTableRowHandle Handle;
        Handle.DataTable = Table;
        Handle.RowName = FName(RowName);
        return Handle;
    }
}

TEST(DataTableRows, DerivedRowsReadAsTheirBase)
{
    const TStrongObjectPtr<CDataTable> Table = NewTable(SInteropTestDerivedRow::StaticStruct(), "Sword");
    const SDataTableRowHandle Handle = MakeHandle(Table, "Sword");

    const SInteropTestDerivedRow* AsDerived = FindDataTableRow<SInteropTestDerivedRow>(Handle);
    const SInteropTestRow* AsBase = FindDataTableRow<SInteropTestRow>(Handle);
    ASSERT_NE(AsDerived, nullptr);
    ASSERT_NE(AsBase, nullptr);

    // A field read back through the base proves the base view starts where the row does.
    const_cast<SInteropTestDerivedRow*>(AsDerived)->BaseValue = 7;
    EXPECT_EQ(AsBase->BaseValue, 7);
    EXPECT_EQ(FindDataTableRow<SInteropTestRow>(Table.Get(), FName("Sword")), AsBase);
    EXPECT_TRUE(Table->RowsAre(SInteropTestRow::StaticStruct()));
    EXPECT_TRUE(Table->RowsAreNamed(StructIdentity(SInteropTestRow::StaticStruct())));
}

TEST(DataTableRows, BaseRowsDoNotReadAsDerived)
{
    const TStrongObjectPtr<CDataTable> Table = NewTable(SInteropTestRow::StaticStruct(), "Rock");
    const SDataTableRowHandle Handle = MakeHandle(Table, "Rock");

    EXPECT_NE(FindDataTableRow<SInteropTestRow>(Handle), nullptr);
    EXPECT_EQ(FindDataTableRow<SInteropTestDerivedRow>(Handle), nullptr);
    EXPECT_EQ(FindDataTableRow<SInteropTestDerivedRow>(Table.Get(), FName("Rock")), nullptr);
    EXPECT_FALSE(Table->RowsAre(SInteropTestDerivedRow::StaticStruct()));
}

TEST(DataTableRows, EmptyOrMissingHandlesReadNothing)
{
    const TStrongObjectPtr<CDataTable> Table = NewTable(SInteropTestRow::StaticStruct(), "Rock");

    EXPECT_EQ(FindDataTableRow<SInteropTestRow>(SDataTableRowHandle()), nullptr);
    EXPECT_EQ(FindDataTableRow<SInteropTestRow>(MakeHandle(Table, "Missing")), nullptr);
    EXPECT_EQ(FindDataTableRow<SInteropTestRow>(static_cast<const CDataTable*>(nullptr), FName("Rock")), nullptr);
    EXPECT_FALSE(Table->RowsAre(nullptr));
    EXPECT_FALSE(Table->RowsAreNamed(FName()));
}

TEST(DataTableRows, MergedTextAddsRowsAndChangesOnlyFilledCells)
{
    const TStrongObjectPtr<CDataTable> Table = NewTable(SInteropTestDerivedRow::StaticStruct(), "Sword");
    SInteropTestDerivedRow* Sword = const_cast<SInteropTestDerivedRow*>(FindDataTableRow<SInteropTestDerivedRow>(Table.Get(), FName("Sword")));
    Sword->BaseValue = 7;
    Sword->DerivedValue = 3;

    const FDataTableCSVResult Merged = DataTableCSV::MergeText(Table.Get(), "Name,BaseValue,DerivedValue,Nonsense\nSword,,9,1\nAxe,4\n");
    ASSERT_TRUE(Merged.bSucceeded);
    EXPECT_EQ(Merged.UnknownColumns.Num(), 1);
    EXPECT_TRUE(Merged.Errors.IsEmpty());
    ASSERT_EQ(Table->GetRowCount(), 2);

    const SInteropTestDerivedRow* Changed = FindDataTableRow<SInteropTestDerivedRow>(Table.Get(), FName("Sword"));
    const SInteropTestDerivedRow* Added = FindDataTableRow<SInteropTestDerivedRow>(Table.Get(), FName("Axe"));
    ASSERT_NE(Changed, nullptr);
    ASSERT_NE(Added, nullptr);
    EXPECT_EQ(Changed->BaseValue, 7);
    EXPECT_EQ(Changed->DerivedValue, 9);
    EXPECT_EQ(Added->BaseValue, 4);

    const FDataTableCSVResult Copied = DataTableCSV::MergeText(Table.Get(), "Name,Like,BaseValue\nSaber,Sword,8\nClub,Nothing,2\n");
    ASSERT_TRUE(Copied.bSucceeded);
    EXPECT_TRUE(Copied.UnknownColumns.IsEmpty());
    EXPECT_EQ(Copied.Errors.Num(), 1);
    const SInteropTestDerivedRow* Saber = FindDataTableRow<SInteropTestDerivedRow>(Table.Get(), FName("Saber"));
    ASSERT_NE(Saber, nullptr);
    EXPECT_EQ(Saber->BaseValue, 8);
    EXPECT_EQ(Saber->DerivedValue, 9);

    EXPECT_FALSE(DataTableCSV::MergeText(Table.Get(), "Name,BaseValue\n").bSucceeded);
    EXPECT_EQ(Table->GetRowCount(), 4);
}
