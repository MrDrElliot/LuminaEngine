#include "MCPDataTableTools.h"

#include "Agent/AgentObjectEdit.h"
#include "Agent/AgentReflectionUtils.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolRegistry.h"
#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "Assets/AssetTypes/DataTable/DataTableCSV.h"
#include "Containers/Algorithm.h"
#include "Core/Object/InstancedStruct.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "MCPServer.h"

namespace Lumina::MCP
{
    namespace MCPDataTableToolsInternal
    {
        constexpr const char* GDataTableSaveHint = " Save with assets.save to persist.";

        struct FDataTableRowTarget
        {
            CDataTable* Table    = nullptr;
            CStruct*    RowType  = nullptr;
            int32       Index    = Constants::kIndexNone;
            void*       Memory   = nullptr;
        };

        // The first twenty names are enough for a model to spot a typo without flooding the reply.
        FString DataTableRowNameHint(const CDataTable* Table)
        {
            FString Names;
            for (int32 Index = 0; Index < Table->GetRowCount() && Index < 20; ++Index)
            {
                Names.Append(Index == 0 ? "" : ", ");
                Names.Append(Table->GetRowNameAt(Index).ToString());
            }
            return Names;
        }

        // bRequireMemory is false for Remove/Rename, which only touch the row's name and never read its memory.
        bool ResolveDataTableRow(const FString& Guid, const FString& RowName, FDataTableRowTarget& Out, FString& OutError,
            bool bRequireMemory = true)
        {
            if (!ResolveEditableAsset(FStringView(Guid), Out.Table, OutError))
            {
                return false;
            }

            Out.RowType = Out.Table->GetRowStruct();
            if (Out.RowType == nullptr)
            {
                OutError = Lumina::Format("'{}' has no row struct yet; set RowStructName with assets.set_property.",
                    Out.Table->GetName());
                return false;
            }

            Out.Index = Out.Table->FindRowIndex(FName(RowName));
            if (Out.Index == Constants::kIndexNone)
            {
                OutError = Lumina::Format("No row named '{}'. Rows: {}.", RowName, DataTableRowNameHint(Out.Table));
                return false;
            }

            if (bRequireMemory)
            {
                Out.Memory = const_cast<void*>(Out.Table->GetRowMemoryAt(Out.Index));
                if (Out.Memory == nullptr)
                {
                    OutError = Lumina::Format(
                        "'{}' no longer matches {}'s row struct; re-set RowStructName or re-import.", RowName, Out.Table->GetName());
                    return false;
                }
            }

            return true;
        }

        FString AddDataTableRow(const SDataTableRowParams& In, SDataTableRowResult& Out)
        {
            CDataTable* Table = nullptr;
            FString Error;
            if (!ResolveEditableAsset(FStringView(In.Asset), Table, Error))
            {
                return Error;
            }

            CStruct* RowType = Table->GetRowStruct();
            if (RowType == nullptr)
            {
                return Lumina::Format(
                    "'{}' has no row struct yet; set RowStructName with assets.set_property.", Table->GetName());
            }

            // Checked before the row exists, so a bad copy source leaves the table untouched.
            const int32 SourceIndex = In.CopyFrom.IsEmpty() ? Constants::kIndexNone : Table->FindRowIndex(FName(In.CopyFrom));
            if (!In.CopyFrom.IsEmpty() && SourceIndex == Constants::kIndexNone)
            {
                return Lumina::Format("No row named '{}' to copy from. Rows: {}.",
                    In.CopyFrom, DataTableRowNameHint(Table));
            }

            if (SourceIndex != Constants::kIndexNone && Table->GetRowMemoryAt(SourceIndex) == nullptr)
            {
                return Lumina::Format(
                    "'{}' no longer matches {}'s row struct; re-set RowStructName or re-import.", In.CopyFrom, Table->GetName());
            }

            FJsonValue Value = FJsonValue::MakeObject();
            if (!In.Value.IsEmpty())
            {
                if (!FJsonValue::Parse(In.Value, Value) || !Value.IsObject())
                {
                    return "Value has to be a JSON object of row fields.";
                }
            }

            const FName Name = Table->MakeUniqueRowName(In.Name.IsEmpty() ? FName("NewRow") : FName(In.Name));
            Out.Index = Table->AddRow(Name);
            if (Out.Index == Constants::kIndexNone)
            {
                return Lumina::Format(
                    "The row could not be added, since {} does not derive from SDataTableRowBase.", RowType->GetName().ToString());
            }

            Out.Row = FString(*Name.ToString());
            void* Memory = Table->Rows[Out.Index].Value.GetMutableMemory();

            if (SourceIndex != Constants::kIndexNone)
            {
                RowType->CopyStruct(Memory, Table->GetRowMemoryAt(SourceIndex));
            }

            FString Applied;
            if (!Value.IsEmpty())
            {
                if (const Agent::FMarshalResult Read = Agent::ReadStruct(Value, RowType, Memory); !Read.IsValid())
                {
                    Applied = Lumina::Format(" Row values could not be applied: {}", Read.Error);
                }
            }

            MarkAssetDirty(Table);

            return {};
        }

        FString RemoveDataTableRow(const SDataTableRowParams& In, SDataTableRowResult& Out)
        {
            FDataTableRowTarget Target;
            FString Error;
            if (!ResolveDataTableRow(In.Asset, In.Row, Target, Error, /*bRequireMemory*/ false))
            {
                return Error;
            }

            Target.Table->RemoveRow(Target.Index);
            MarkAssetDirty(Target.Table);

            Out.RemainingCount = Target.Table->GetRowCount();

            return {};
        }

        FString RenameDataTableRow(const SDataTableRowParams& In, SDataTableRowResult& Out)
        {
            FDataTableRowTarget Target;
            FString Error;
            if (!ResolveDataTableRow(In.Asset, In.Row, Target, Error, /*bRequireMemory*/ false))
            {
                return Error;
            }

            if (In.NewName.IsEmpty())
            {
                return "A row needs a name.";
            }

            const FName NewName(In.NewName);
            const bool bSameName = Target.Table->Rows[Target.Index].Name == NewName;

            if (!bSameName && Target.Table->HasRow(NewName))
            {
                return Lumina::Format("A row named '{}' already exists.", In.NewName);
            }

            if (!bSameName)
            {
                Target.Table->Rows[Target.Index].Name = NewName;
                MarkAssetDirty(Target.Table);
            }

            Out.Row = In.NewName;
            return {};
        }

        FString ImportDataTableCsv(CDataTable* Table, const SDataTableCsvParams& In, SDataTableCsvResult& Out)
        {
            const FDataTableCSVResult Imported = DataTableCSV::ImportText(Table, FStringView(In.Text));

            Out.RowCount       = Imported.RowsImported;
            Out.Skipped        = Imported.RowsSkipped;
            Out.Errors         = Imported.Errors;
            Out.UnknownColumns = Imported.UnknownColumns;

            if (!Imported.bSucceeded)
            {
                return Imported.FailureReason.IsEmpty()
                    ? FString("The CSV could not be imported.") : Imported.FailureReason;
            }

            MarkAssetDirty(Table);

            return {};
        }
    }
}

namespace Lumina
{
    FString CDataTableToolset::Describe(const SDescribeDataTableParams& In, SDescribeDataTableResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPDataTableToolsInternal;
        CDataTable* Table = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Asset), Table, Error))
        {
            return Error;
        }

        for (CStruct* Candidate : GatherInstancableStructSubtypes(SDataTableRowBase::StaticStruct()))
        {
            Out.RowStructs.Emplace(*Candidate->GetName().ToString());
        }

        Out.RowCount = Table->GetRowCount();
        for (int32 Index = 0; Index < Out.RowCount; ++Index)
        {
            Out.RowNames.Emplace(*Table->GetRowNameAt(Index).ToString());
        }

        CStruct* RowType = Table->GetRowStruct();
        if (RowType == nullptr)
        {
            return {};
        }

        Out.RowStruct = FString(*RowType->GetName().ToString());

        TVector<FString> Unwritable;
        Agent::CollectUnwritableFields(RowType, FStringView(), Unwritable);

        for (CStruct* Current : Agent::Detail::CollectStructChain(RowType))
        {
            Current->ForEachProperty<FProperty>([&](FProperty* Property)
            {
                if (Property == nullptr)
                {
                    return;
                }

                SDataTableColumnInfo Column;
                Column.Name      = FString(*Property->GetPropertyName().ToString());
                Column.Type      = FString(*Property->GetTypeName().ToString());
                Column.bWritable = !Algo::Contains(Unwritable.begin(), Unwritable.end(), Column.Name);
                Out.Columns.Add(Move(Column));
            });
        }

        return {};
    }

    FString CDataTableToolset::GetRow(const SGetRowParams& In, SGetRowResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPDataTableToolsInternal;
        FDataTableRowTarget Target;
        FString Error;
        if (!ResolveDataTableRow(In.Asset, In.Row, Target, Error))
        {
            return Error;
        }

        FJsonValue Value;
        if (const Agent::FMarshalResult Written = Agent::WriteStruct(Target.RowType, Target.Memory, Value);
            !Written.IsValid())
        {
            return Written.Error;
        }

        Out.Row   = In.Row;
        Out.Value = Value.ToString();
        Agent::CollectUnwritableFields(Target.RowType, FStringView(), Out.UnwritableFields);

        return {};
    }

    FString CDataTableToolset::SetRowProperty(const SSetRowPropertyParams& In, SRowPropertyResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPDataTableToolsInternal;
        FDataTableRowTarget Target;
        FString Error;
        if (!ResolveDataTableRow(In.Asset, In.Row, Target, Error))
        {
            return Error;
        }

        FJsonValue Value;
        if (!FJsonValue::Parse(In.Value, Value))
        {
            return "Value is not JSON. Strings need quotes, so \"Torch\" rather than Torch.";
        }

        const Agent::FObjectEditResult Edit = Agent::SetObjectProperty(
            Target.RowType, Target.Memory, Target.Table, FStringView(In.Path), Value, "Set Row Property (agent)");

        if (!Edit.IsValid())
        {
            return Edit.Error;
        }

        Out.Previous  = Edit.Previous;
        Out.Current   = Edit.Current;
        Out.bUndoable = Edit.bUndoable;

        return {};
    }

    FString CDataTableToolset::Row(const SDataTableRowParams& In, SDataTableRowResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPDataTableToolsInternal;
        switch (In.Action)
        {
            case EDataTableRowAction::Remove: return RemoveDataTableRow(In, Out);
            case EDataTableRowAction::Rename: return RenameDataTableRow(In, Out);
            default:                          return AddDataTableRow(In, Out);
        }
    }

    FString CDataTableToolset::Csv(const SDataTableCsvParams& In, SDataTableCsvResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPDataTableToolsInternal;
        CDataTable* Table = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Asset), Table, Error))
        {
            return Error;
        }

        if (In.Action == EDataTableCsvAction::Import)
        {
            return ImportDataTableCsv(Table, In, Out);
        }

        Out.Text = DataTableCSV::ExportText(Table);
        return {};
    }
}
