#include "DataTableRowHandleCustomization.h"
#include "Core/Object/Package/Package.h"
#include "UI/Properties/Customizations/AssetPickerFilter.h"

#include "Assets/AssetRegistry/AssetData.h"
#include "Containers/Vector.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Scripting/ScriptTypeRegistry.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    namespace
    {
        const ImVec4 GWarnText(1.0f, 0.55f, 0.45f, 1.0f);

        // The row type the owning field demands, from PROPERTY(Editable, RowType = "SMyRow").
        CStruct* ResolveRequiredRowStruct(const FProperty* Property)
        {
            if (Property == nullptr || !Property->HasMetadata("RowType"))
            {
                return nullptr;
            }
            return ResolveStructByName(FName(Property->GetMetadata("RowType")));
        }
    }

    TSharedPtr<FDataTableRowHandlePropertyCustomization> FDataTableRowHandlePropertyCustomization::MakeInstance()
    {
        return MakeShared<FDataTableRowHandlePropertyCustomization>();
    }

    EPropertyChangeOp FDataTableRowHandlePropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        bool bWasChanged = false;

        CStruct* RequiredRowStruct = ResolveRequiredRowStruct(Property->Property);
        CDataTable* Table = DisplayValue.DataTable.Get();

        // A row name only means anything against the table it came from.
        const auto SetTable = [this, &bWasChanged](CDataTable* NewTable)
        {
            if (NewTable == DisplayValue.DataTable.Get())
            {
                return;
            }

            DisplayValue.DataTable = NewTable;
            if (NewTable == nullptr || NewTable->FindRowIndex(DisplayValue.RowName) == Constants::kIndexNone)
            {
                DisplayValue.RowName = FName();
            }
            bWasChanged = true;
        };

        ImGui::PushID(this);
        ImGui::BeginGroup();

        const CPackage* Package = Table != nullptr ? Table->GetPackage() : nullptr;
        const FString TableName = Table != nullptr ? Table->GetName().ToString() : FString();
        const FString TablePath = Package != nullptr ? Package->GetName().ToString() : FString();
        if (const AssetPickerFilter::FAssetSlot::FEdit Edit = TableSlot.Draw(CDataTable::StaticClass(), { TableName, TablePath }))
        {
            if (Edit.bCleared)
            {
                DisplayValue.Clear();
                bWasChanged = true;
            }
            else
            {
                SetTable(Edit.Dropped != nullptr ? static_cast<CDataTable*>(Edit.Dropped) : LoadObject<CDataTable>(Edit.Picked->AssetGUID));
            }
        }

        // Row picker. Index 0 is "None" so a row can be unset without clearing the table too.
        ImGui::BeginDisabled(Table == nullptr);

        const int32 RowCount = Table != nullptr ? Table->GetRowCount() : 0;
        int32 CurrentIndex = 0;
        for (int32 i = 0; i < RowCount; ++i)
        {
            if (Table->Rows[i].Name == DisplayValue.RowName)
            {
                CurrentIndex = i + 1;
                break;
            }
        }

        const char* RowPreview = DisplayValue.RowName.IsNone() ? "None" : *DisplayValue.RowName;

        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        const int32 Picked = ImGuiX::SearchableCombo("##Row", RowPreview, RowCount + 1, CurrentIndex,
            [Table](int32 Index) -> FFixedString
            {
                return Index == 0 ? FFixedString("None") : FFixedString(*Table->Rows[Index - 1].Name);
            }, LE_ICON_TABLE_ROW);

        if (Picked != Constants::kIndexNone && Picked != CurrentIndex)
        {
            DisplayValue.RowName = Picked == 0 ? FName() : Table->Rows[Picked - 1].Name;
            bWasChanged = true;
        }

        ImGui::EndDisabled();

        if (Table != nullptr)
        {
            CStruct* RowStruct = Table->GetRowStruct();

            if (RequiredRowStruct != nullptr && RowStruct != RequiredRowStruct)
            {
                ImGui::TextColored(GWarnText, LE_ICON_ALERT_CIRCLE_OUTLINE " Needs rows of %s, table holds %s.",
                    *RequiredRowStruct->GetName(), RowStruct != nullptr ? *RowStruct->GetName() : "nothing");
            }
            else if (!DisplayValue.RowName.IsNone() && Table->FindRowIndex(DisplayValue.RowName) == Constants::kIndexNone)
            {
                ImGui::TextColored(GWarnText, LE_ICON_ALERT_CIRCLE_OUTLINE " '%s' is not a row in this table.",
                    *DisplayValue.RowName);
            }
        }

        ImGui::EndGroup();
        ImGui::PopID();

        return EditSession.Advance(bWasChanged);
    }

    void FDataTableRowHandlePropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        CachedValue = DisplayValue;
        Property->SetValue(CachedValue);
    }

    void FDataTableRowHandlePropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        SDataTableRowHandle ActualValue;
        Property->GetValue(&ActualValue);

        if (!(CachedValue == ActualValue))
        {
            CachedValue = DisplayValue = ActualValue;
        }
    }
}
