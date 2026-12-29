#include "PropertyRows.h"

#include "Containers/Algorithm.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Engine/Engine.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/ClassProperty.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Core/Reflection/Type/Properties/MapProperty.h"
#include "Core/Reflection/Type/Properties/ObjectProperty.h"
#include "Core/Reflection/Type/Properties/OptionalProperty.h"
#include "Core/Reflection/Type/Properties/SoftObjectProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Core/Reflection/Type/Properties/SubStructProperty.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/ObjectArchiver.h"
#include "Customizations/CoreTypeCustomization.h"
#include "Customizations/EntityPropertyCustomization.h"
#include "Settings/EditorFavorites.h"
#include "Tools/UI/DevelopmentToolUI.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina::PropertyTableInternal
{
    ImU32 ModifiedMarkerColor() { return EditorColors::U32(EditorColors::Warning()); }

    void OpenPropertyEdit(const FPropertyChangedEventCallbacks& Callbacks, const FPropertyChangedEvent& Event)
    {
        if (Callbacks.StartChangeCallback)
        {
            Callbacks.StartChangeCallback(Event);
        }

        FStructOps* Ops = Callbacks.Type != nullptr && Callbacks.Instance != nullptr ? Callbacks.Type->GetStructOps() : nullptr;
        if (Ops != nullptr && Ops->HasPreEdit())
        {
            Ops->PreEdit(Callbacks.Instance, Event);
        }
    }

    void ReportPropertyEdit(const FPropertyChangedEventCallbacks& Callbacks, const FPropertyChangedEvent& Event)
    {
        FStructOps* Ops = Callbacks.Type != nullptr && Callbacks.Instance != nullptr ? Callbacks.Type->GetStructOps() : nullptr;
        if (Event.bIsCommit && Ops != nullptr && Ops->HasPostEdit())
        {
            Ops->PostEdit(Callbacks.Instance, Event);
        }
        if (Callbacks.PostChangeCallback)
        {
            Callbacks.PostChangeCallback(Event);
        }
        if (Event.bIsCommit && Callbacks.FinishChangeCallback)
        {
            Callbacks.FinishChangeCallback(Event);
        }
    }

    // Space above a category, which is all that ends the one before it.
    void DrawCategoryGap()
    {
        ImGui::TableNextRow(ImGuiTableRowFlags_None, CategoryGap);
        // A row with no open cell leaves CurrentColumn at -1, which TablePopBackgroundChannel indexes.
        ImGui::TableNextColumn();
    }

    // Caller passes explicit Y bounds; the table row's bottom isn't queryable until after row finalization.
    void DrawModifiedMarker(float RowTopY, float RowBottomY)
    {
        ImGuiTable* Table = ImGui::GetCurrentTable();
        if (Table == nullptr)
        {
            return;
        }
        const float X = Table->Columns[0].MinX;
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(X, RowTopY), ImVec2(X + 2.5f, RowBottomY), ModifiedMarkerColor());
    }

    // Null where no editor UI runs, such as in a test, and every value there is drawn the plain way.
    const FPropertyCustomizationRegistry* FindCustomizationRegistry()
    {
        const IDevelopmentToolUI* UI = Global::GEngine != nullptr ? Global::GEngine->GetDevelopmentToolsUI() : nullptr;
        return UI != nullptr ? UI->GetPropertyCustomizationRegistry() : nullptr;
    }

    TSharedPtr<IPropertyTypeCustomization> FindCustomization(const FProperty& Property)
    {
        const FPropertyCustomizationRegistry* Registry = FindCustomizationRegistry();
        return Registry != nullptr ? Registry->FindForProperty(Property) : nullptr;
    }

    TSharedPtr<IPropertyTypeCustomization> FindCustomization(const CStruct& Type)
    {
        const FPropertyCustomizationRegistry* Registry = FindCustomizationRegistry();
        return Registry != nullptr ? Registry->FindForType(Type) : nullptr;
    }

    TUniquePtr<FPropertyRow> CreatePropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks)
    {
        // A container drawn as one value has no element rows, and a struct row draws its own customization.
        const EPropertyTypeFlags Type = InPropHandle->Property->GetType();
        if (Type != EPropertyTypeFlags::Struct && FindCustomization(*InPropHandle->Property) != nullptr)
        {
            return MakeUnique<FLeafPropertyRow>(InPropHandle, InParentRow, InCallbacks);
        }

        switch (Type)
        {
        case EPropertyTypeFlags::Vector:
            return MakeUnique<FArrayPropertyRow>(InPropHandle, InParentRow, InCallbacks);
        case EPropertyTypeFlags::Map:
            return MakeUnique<FMapPropertyRow>(InPropHandle, InParentRow, InCallbacks);
        case EPropertyTypeFlags::Struct:
            return MakeUnique<FStructPropertyRow>(InPropHandle, InParentRow, InCallbacks);
        case EPropertyTypeFlags::Optional:
            return MakeUnique<FOptionalPropertyRow>(InPropHandle, InParentRow, InCallbacks);
        case EPropertyTypeFlags::InstancedStruct:
            return MakeUnique<FInstancedStructPropertyRow>(InPropHandle, InParentRow, InCallbacks);
        default:
            return MakeUnique<FLeafPropertyRow>(InPropHandle, InParentRow, InCallbacks);
        }
    }

    // "Outer|Inner" as one name per nesting level, skipping empty segments.
    TVector<FName> SplitCategoryPath(FStringView Path)
    {
        TVector<FName> Segments;
        int32 Start = 0;
        while (Start <= Path.Len())
        {
            int32 Sep = Path.Find('|', Start);
            if (Sep == Constants::kIndexNone)
            {
                Sep = Path.Len();
            }
            if (Sep > Start)
            {
                // Through FStringView, since FName(const char*, uint32) is a base plus a number, not a length.
                Segments.Emplace(Path.Mid(Start, Sep - Start));
            }
            Start = Sep + 1;
        }
        return Segments;
    }

    // One buffer for the whole editor, so a value can move between panels, not just within one table.
    TVector<uint8> GPropertyClipboardBytes;
    FProperty*     GPropertyClipboardSource = nullptr;

    // Two different structs agree on flags and size, so a paste between them reinterprets raw bytes.
    bool ArePropertiesCompatible(FProperty* A, FProperty* B)
    {
        if (A == nullptr || B == nullptr)
        {
            return false;
        }

        if (A->GetType() != B->GetType() || A->GetElementSize() != B->GetElementSize())
        {
            return false;
        }

        if (A->IsA(EPropertyTypeFlags::Vector) || A->IsA(EPropertyTypeFlags::Map))
        {
            return false;
        }

        if (A->IsA(EPropertyTypeFlags::Struct))
        {
            return static_cast<FStructProperty*>(A)->GetStruct() == static_cast<FStructProperty*>(B)->GetStruct();
        }

        if (A->IsA(EPropertyTypeFlags::Object))
        {
            return static_cast<FObjectProperty*>(A)->GetPropertyClass() == static_cast<FObjectProperty*>(B)->GetPropertyClass();
        }

        if (A->IsA(EPropertyTypeFlags::SoftObject))
        {
            return static_cast<FSoftObjectProperty*>(A)->GetPropertyClass() == static_cast<FSoftObjectProperty*>(B)->GetPropertyClass();
        }

        if (A->IsA(EPropertyTypeFlags::Class))
        {
            return static_cast<FClassProperty*>(A)->GetMetaClass() == static_cast<FClassProperty*>(B)->GetMetaClass();
        }

        if (A->IsA(EPropertyTypeFlags::SubStruct))
        {
            return static_cast<FSubStructProperty*>(A)->GetMetaStruct() == static_cast<FSubStructProperty*>(B)->GetMetaStruct();
        }

        if (A->IsA(EPropertyTypeFlags::Enum))
        {
            return static_cast<FEnumProperty*>(A)->GetEnum() == static_cast<FEnumProperty*>(B)->GetEnum();
        }

        if (A->IsA(EPropertyTypeFlags::Optional))
        {
            return ArePropertiesCompatible(static_cast<FOptionalProperty*>(A)->GetInternalProperty(), static_cast<FOptionalProperty*>(B)->GetInternalProperty());
        }

        return true;
    }

    bool IsCopyableProperty(FProperty* Property)
    {
        return ArePropertiesCompatible(Property, Property);
    }

    void ClearPropertyClipboard()
    {
        GPropertyClipboardBytes.Reset();
        GPropertyClipboardSource = nullptr;
    }

    // Rows are drawn whole while anything in the window is being edited or a keyboard move is looking for its target.
    bool IsRowOutsideView(const ImGuiTable& Table, float Height)
    {
        if (FPropertyTable::IsDetailsRemeasureFrame())
        {
            return false;
        }
        const ImGuiContext& Context = *GImGui;
        if (Context.NavMoveScoringItems || (Context.ActiveId != 0 && Context.ActiveIdWindow == Context.CurrentWindow))
        {
            return false;
        }
        return Table.RowPosY1 > Table.InnerClipRect.Max.y || Table.RowPosY1 + Height < Table.InnerClipRect.Min.y;
    }

    // A clipped label leads its tooltip with the full name, since the cell no longer shows it. A disabled row leads with how to enable it.
    void DrawPropertyTooltip(const FProperty* Property, bool bLabelClipped, FStringView DisabledReason)
    {
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            return;
        }

        if (!DisabledReason.IsEmpty())
        {
            const FStringView Own = Property->GetMetadata("ToolTip");
            const FString Text = Own.IsEmpty() ? FString(DisabledReason.GetData(), DisabledReason.Len())
                                               : FString(DisabledReason.GetData(), DisabledReason.Len()) + "\n\n" + FString(Own.GetData(), Own.Len());
            ImGuiX::WrappedTooltip_Internal(FStringView(*Text, Text.Len()));
            return;
        }

        const FCStringView Name = Property->GetPropertyDisplayName();
        const FStringView Tooltip = Property->GetMetadata("ToolTip");
        if (Tooltip.IsEmpty())
        {
            ImGuiX::WrappedTooltip_Internal(FStringView(*Name, Name.Len()));
            return;
        }
        if (bLabelClipped)
        {
            const FString Both = FString(*Name) + "\n\n" + FString(Tooltip.GetData(), Tooltip.Len());
            ImGuiX::WrappedTooltip_Internal(FStringView(*Both, Both.Len()));
            return;
        }
        ImGuiX::WrappedTooltip_Internal(Tooltip);
    }

    // An element's inner property has no name or tooltip, so the element reads as its place in the array plus the array's own tooltip.
    void DrawRowTooltip(const FPropertyHandle* Handle, const FProperty* Property, bool bLabelClipped, FStringView Label, FStringView DisabledReason)
    {
        if (Handle == nullptr || Handle->OwnerArray == nullptr)
        {
            DrawPropertyTooltip(Property, bLabelClipped, DisabledReason);
            return;
        }
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            return;
        }

        const FArrayProperty* Array = Handle->OwnerArray;
        const FString TypeName = Property->GetType() == EPropertyTypeFlags::Struct
            ? static_cast<const FStructProperty*>(Property)->GetStruct()->GetName().ToString()
            : FString(PropertyTypePlainNames[(size_t)Property->GetType()]);

        FString Text;
        if (bLabelClipped && !Label.IsEmpty())
        {
            Text += FString(Label.GetData(), Label.Len()) + "\n\n";
        }
        Text += Lumina::Format("Element {} of {} ({})", Handle->Index, *Array->GetPropertyDisplayName(), *TypeName);

        const FStringView ArrayTooltip = Array->GetMetadata("ToolTip");
        if (!ArrayTooltip.IsEmpty())
        {
            Text += "\n\n" + FString(ArrayTooltip.GetData(), ArrayTooltip.Len());
        }
        ImGuiX::WrappedTooltip_Internal(FStringView(*Text, Text.Len()));
    }

    // A label too long for its cell ends in an ellipsis rather than being cut mid-letter, and reports that it did.
    bool DrawHeaderLabel(const char* Label)
    {
        const bool bClipped = ImGui::CalcTextSize(Label).x > ImGui::GetContentRegionAvail().x;
        ImGui::TextAligned(0.0f, -FLT_MIN, "%s", Label);
        return bClipped;
    }

    // The foldout version of DrawHeaderLabel, drawing the text itself over a header whose own label is hidden.
    bool CollapsingHeaderEllipsis(const char* Label, ImGuiTreeNodeFlags Flags, bool& bOutClipped, const void* StableId = nullptr)
    {
        if (StableId != nullptr)
        {
            ImGui::PushID(StableId);
        }
        else
        {
            ImGui::PushID(Label);
        }
        const float RowLeft = ImGui::GetCursorScreenPos().x;
        const bool bOpen = ImGui::CollapsingHeader("##Header", Flags);
        ImGui::PopID();

        const ImGuiStyle& Style = ImGui::GetStyle();
        const ImVec2 Min = ImGui::GetItemRectMin();
        const ImVec2 Max = ImGui::GetItemRectMax();
        const bool bLeaf = (Flags & ImGuiTreeNodeFlags_Leaf) != 0;
        const float TextLeft = bLeaf ? RowLeft : Min.x + ImGui::GetFontSize() + Style.FramePadding.x * 3.0f;
        const ImVec2 TextSize = ImGui::CalcTextSize(Label);
        const ImVec2 TextMin(TextLeft, Min.y + Style.FramePadding.y);
        const ImVec2 TextMax(Max.x - Style.FramePadding.x, Max.y);

        bOutClipped = TextMin.x + TextSize.x > TextMax.x;
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), TextMin, TextMax, TextMax.x, Label, nullptr, &TextSize);
        return bOpen;
    }

    // A transparent foldout whose open state the row keeps, rather than ImGui's storage.
    bool DrawRowFoldout(const char* Label, bool bOpen, ImGuiTreeNodeFlags Flags, bool& bOutClipped, const void* StableId)
    {
        ImGui::SetNextItemOpen(bOpen);
        ImGui::PushStyleColor(ImGuiCol_Header, 0);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, 0);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, 0);
        const bool bResult = CollapsingHeaderEllipsis(Label, Flags, bOutClipped, StableId);
        ImGui::PopStyleColor(3);
        return bResult;
    }

    float GetTableRowBottom()
    {
        const ImGuiTable& Table = *ImGui::GetCurrentTable();
        return ImMax(Table.RowPosY2, ImGui::GetCurrentWindow()->DC.CursorMaxPos.y + Table.RowCellPaddingY);
    }

    // Disabled rather than hidden when it cannot act, so every element row keeps the same columns.
    bool ElementButton(const char* Icon, bool bEnabled, const char* Tooltip)
    {
        ImGui::BeginDisabled(!bEnabled);
        const bool bClicked = ValueFields::RowButton(Icon, ElementButtonWidth);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGuiX::TextTooltip_Internal(Tooltip);
        }
        return bClicked;
    }

    FPropertyRow::FPropertyRow(const FPropertyChangedEventCallbacks& InCallbacks)
        : Callbacks(InCallbacks)
    {
    }

    FPropertyRow::FPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks)
        : Callbacks(InCallbacks)
        , PropertyHandle(InPropHandle)
        , ParentRow(InParentRow)
    {
        if (GetEditConditionContainer() != nullptr)
        {
            EditCondition.Parse(PropertyHandle->Property);
        }
    }

    void* FPropertyRow::GetEditConditionContainer() const
    {
        if (PropertyHandle == nullptr || PropertyHandle->Property == nullptr)
        {
            return nullptr;
        }
        if (PropertyHandle->OwnerArray != nullptr || PropertyHandle->OwnerMap != nullptr)
        {
            return nullptr;
        }
        return PropertyHandle->ContainerPtr;
    }

    FString FPropertyRow::GetMemberPath() const
    {
        FString Path;
        for (const FPropertyRow* Row = this; Row != nullptr; Row = Row->ParentRow)
        {
            if (Row->IsCategory())
            {
                continue;
            }

            const FProperty* Property = Row->PropertyHandle != nullptr ? Row->PropertyHandle->Property : nullptr;
            if (Property == nullptr || (Row != this && !Property->IsA(EPropertyTypeFlags::Struct)))
            {
                return FString();
            }
            Path = Path.IsEmpty() ? Property->GetPropertyName().ToString() : Format("{}.{}", Property->GetPropertyName(), Path);
        }
        return Path;
    }

    bool FPropertyRow::IsTopLevel() const
    {
        if (ParentRow == nullptr || !ParentRow->IsCategory())
        {
            return false;
        }
        for (const FPropertyRow* Row = ParentRow; Row != nullptr; Row = Row->ParentRow)
        {
            if (!Row->IsCategory())
            {
                return false;
            }
        }
        return true;
    }

    FPropertyRow* FPropertyRow::FindOrCreateCategoryChild(const FName& InCategory)
    {
        for (const TUniquePtr<FPropertyRow>& Child : Children)
        {
            if (Child->IsCategory() && static_cast<FCategoryPropertyRow*>(Child.get())->GetCategoryName() == InCategory)
            {
                return Child.get();
            }
        }

        TUniquePtr<FCategoryPropertyRow> NewRow = MakeUnique<FCategoryPropertyRow>(InCategory, Callbacks);
        NewRow->ParentRow = this;
        FPropertyRow* Row = NewRow.get();
        Children.Add(Move(NewRow));
        return Row;
    }

    void FPropertyRow::AddPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle)
    {
        Children.Add(CreatePropertyRow(InPropHandle, this, Callbacks));
    }

    void FPropertyRow::BuildMemberRows(CStruct* Type, void* Instance, void* DefaultInstance)
    {
        DestroyChildren();
        if (Type == nullptr || Instance == nullptr)
        {
            return;
        }

        bool bSingleCategory = true;
        FCStringView FirstCategory;
        bool bFirst = true;
        for (FProperty* Member : Type->GetProperties())
        {
            if (!Member->IsVisible())
            {
                continue;
            }
            const FCStringView Category = Member->HasMetadata("Category") ? Member->GetMetadata("Category") : FCStringView();
            if (bFirst)
            {
                FirstCategory = Category;
                bFirst = false;
            }
            else if (FStringView(*Category, Category.Len()) != FStringView(*FirstCategory, FirstCategory.Len()))
            {
                bSingleCategory = false;
                break;
            }
        }

        for (FProperty* Member : Type->GetProperties())
        {
            if (!Member->IsVisible())
            {
                continue;
            }

            FPropertyRow* Target = this;
            if (!bSingleCategory && Member->HasMetadata("Category"))
            {
                const FCStringView Path = Member->GetMetadata("Category");
                for (const FName& Segment : SplitCategoryPath(FStringView(*Path, Path.Len())))
                {
                    Target = Target->FindOrCreateCategoryChild(Segment);
                }
            }

            TSharedPtr<FPropertyHandle> Handle = MakeShared<FPropertyHandle>(Instance, DefaultInstance, Member);
            Handle->ContainerStruct = Type;
            Target->AddPropertyRow(Handle);
        }
    }

    bool FPropertyRow::IsVisible() const
    {
        if (!EditCondition.IsBound() || !EditCondition.ShouldHide())
        {
            return true;
        }
        return EditCondition.Evaluate(GetEditConditionContainer());
    }

    void FPropertyRow::SetExpandedRecursive(bool bExpand)
    {
        // The saved state too, so a filter that is active right now does not undo the choice when it clears.
        bExpanded = bExpand;
        bExpandedSaved = bExpand;
        for (const TUniquePtr<FPropertyRow>& Child : Children)
        {
            Child->SetExpandedRecursive(bExpand);
        }
    }

    FString FPropertyRow::GetExpansionKey() const
    {
        if (PropertyHandle == nullptr || PropertyHandle->Property == nullptr)
        {
            return FString();
        }
        if (IsArrayElement())
        {
            return Lumina::Format("[{}]", PropertyHandle->Index);
        }
        return PropertyHandle->Property->GetPropertyName().ToString();
    }

    void FPropertyRow::CaptureExpansion(FRowExpansionState& Out, const FString& Path) const
    {
        Out[Path] = bExpanded;
        for (const TUniquePtr<FPropertyRow>& Child : Children)
        {
            Child->CaptureExpansion(Out, Path + "/" + Child->GetExpansionKey());
        }
    }

    void FPropertyRow::RestoreExpansion(const FRowExpansionState& In, const FString& Path)
    {
        if (auto Found = In.Find(Path); Found != nullptr)
        {
            bExpanded = (*Found);
            bExpandedSaved = (*Found);
        }
        for (const TUniquePtr<FPropertyRow>& Child : Children)
        {
            Child->RestoreExpansion(In, Path + "/" + Child->GetExpansionKey());
        }
    }

    void FPropertyRow::DestroyChildren()
    {
        Children.Reset();
    }

    void FPropertyRow::Update()
    {
        DispatchChange(ChangeOp);
        ChangeOp = EPropertyChangeOp::None;
    }

    void FPropertyRow::UpdateRow()
    {
        SyncChildren();
        Update();

        // Children only accumulate ChangeOp when drawn, and a huge array gets expensive.
        if (bExpanded)
        {
            for (const TUniquePtr<FPropertyRow>& Child : Children)
            {
                Child->UpdateRow();
            }
        }
    }

    void FPropertyRow::CopyPropertyValue()
    {
        void* Value = PropertyHandle != nullptr ? PropertyHandle->GetValuePtr() : nullptr;
        if (Value == nullptr || PropertyHandle->Property == nullptr)
        {
            return;
        }

        if (!IsCopyableProperty(PropertyHandle->Property))
        {
            ImGuiX::Notifications::NotifyWarning("'{0}' is not a copyable property type.", PropertyHandle->Property->Name);
            return;
        }

        // The source can be a property of a script type, which a reload frees.
        static const FDelegateHandle ClearOnReload = FCoreDelegates::OnScriptsWillReload.AddLambda([] { ClearPropertyClipboard(); });
        (void)ClearOnReload;

        GPropertyClipboardBytes.Reset();

        // The same serialization CopyPropertiesTo uses, so object references survive as GUIDs.
        FMemoryWriter Writer(GPropertyClipboardBytes);
        FObjectProxyArchiver Proxy(Writer, true);
        PropertyHandle->Property->Serialize(Proxy, Value);

        GPropertyClipboardSource = PropertyHandle->Property;
        ImGuiX::Notifications::NotifySuccess("Copied '{0}'.", PropertyHandle->Property->Name);
    }

    bool FPropertyRow::CanPastePropertyValue() const
    {
        return GPropertyClipboardSource != nullptr && ArePropertiesCompatible(GPropertyClipboardSource, PropertyHandle->Property);
    }

    void FPropertyRow::PastePropertyValue()
    {
        void* Value = PropertyHandle != nullptr ? PropertyHandle->GetValuePtr() : nullptr;
        if (Value == nullptr || PropertyHandle->Property == nullptr || GPropertyClipboardSource == nullptr)
        {
            return;
        }

        if (!ArePropertiesCompatible(GPropertyClipboardSource, PropertyHandle->Property))
        {
            ImGuiX::Notifications::NotifyWarning("Clipboard holds a '{0}'; cannot paste into '{1}'.",
                GPropertyClipboardSource->Name, PropertyHandle->Property->Name);
            return;
        }

        DispatchChange(EPropertyChangeOp::Started);

        FMemoryReader Reader(GPropertyClipboardBytes);
        FObjectProxyArchiver Proxy(Reader, true);
        PropertyHandle->Property->Serialize(Proxy, Value);
        if (Customization)
        {
            Customization->HandleExternalUpdate(PropertyHandle);
        }

        DispatchChange(EPropertyChangeOp::Finished);

        ImGuiX::Notifications::NotifySuccess("Pasted into '{0}'.", PropertyHandle->Property->Name);
    }

    void FPropertyRow::PerformResetToDefault(int32 Line)
    {
        if (PropertyHandle == nullptr || !PropertyHandle->HasDefault())
        {
            return;
        }

        DispatchChange(EPropertyChangeOp::Started);

        if (Line != Constants::kIndexNone)
        {
            Customization->ResetLine(*PropertyHandle, Line);
        }
        else
        {
            PropertyHandle->ResetToDefault();
        }
        if (Customization)
        {
            Customization->HandleExternalUpdate(PropertyHandle);
        }
        OnValueResetToDefault();

        DispatchChange(EPropertyChangeOp::Finished);
    }

    void FPropertyRow::DispatchChange(EPropertyChangeOp Op)
    {
        if (Op == EPropertyChangeOp::None || PropertyHandle == nullptr || PropertyHandle->Property == nullptr)
        {
            return;
        }

        DispatchPropertyChange(Op, bEditSessionActive, Callbacks, PropertyHandle->Property, PropertyHandle->GetValuePtr(), [this]
        {
            if (Customization)
            {
                Customization->UpdatePropertyValue(PropertyHandle);
            }
        });
    }

    void FPropertyRow::DrawRow(float Offset, const FPropertyDrawArgs& Args)
    {
        // First, since HasExtraControls reads it through AllowResize.
        bDrawReadOnly = Args.bReadOnly;

        FRowDrawState State;
        State.bHasProperty = !IsCategory() && PropertyHandle != nullptr && PropertyHandle->Property != nullptr;
        State.bTopLevel = State.bHasProperty && IsTopLevel();
        State.bMultipleValues = State.bTopLevel && HasMultipleValues();
        State.bValuesLocked = State.bMultipleValues && !Callbacks.bEditMultipleValues;

        ImGui::PushID(this);
        ImGui::TableNextRow();

        // An offscreen row holds its measured height, so the scroll range and every row below stay where drawing would put them.
        ImGuiTable* Table = ImGui::GetCurrentTable();
        DrawnTop = Table != nullptr ? Table->RowPosY1 : 0.0f;
        if (Table != nullptr && LastDrawnHeight > 0.0f && IsRowOutsideView(*Table, LastDrawnHeight))
        {
            Table->RowPosY2 = ImMax(Table->RowPosY2, Table->RowPosY1 + LastDrawnHeight);
        }
        else
        {
            DrawCells(Offset, Args, State);
        }

        ImGui::PopID();

        // The aggregate stands in for the subtree, which would otherwise show the focus object's values.
        if (bExpanded && !State.bValuesLocked)
        {
            // Synced here as well as in UpdateRow, since a paste or a hook earlier this frame can move the value.
            SyncChildren();
            if (!Children.IsEmpty())
            {
                ImGui::BeginDisabled(IsReadOnly());
                DrawChildren(IsCategory() ? Offset : Offset + ChildIndentStep, Args);
                ImGui::EndDisabled();
            }
        }
    }

    void FPropertyRow::DrawCells(float Offset, const FPropertyDrawArgs& Args, FRowDrawState& State)
    {
        State.bEditable = !Args.bReadOnly && !State.bValuesLocked && !IsReadOnly();
        State.bDiffers = State.bHasProperty && PropertyHandle->HasDefault() && PropertyHandle->DiffersFromDefault();

        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::Dummy(ImVec2(Offset, 0));
        ImGui::SameLine();
        ImVec4 NameColor = ImGui::GetStyleColorVec4(ImGuiCol_Text);
        const ImRect RowRect(ImGui::GetCurrentTable()->OuterRect.Min.x, DrawnTop, ImGui::GetCurrentTable()->OuterRect.Max.x, DrawnTop + LastDrawnHeight);
        if (!ImGui::IsWindowHovered() || !ImGui::IsMouseHoveringRect(RowRect.Min, RowRect.Max, false))
        {
            NameColor.w *= RestingNameAlpha;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, NameColor);
        DrawHeader(Args);
        ImGui::PopStyleColor();
        DrawNameCellActions(State);
        // From the name cell, since a table cuts off what a cell draws outside its own column.
        if (State.bDiffers)
        {
            DrawModifiedMarkers(DrawnTop);
        }

        // A category header spans the row by itself, so it has no value cell.
        if (!IsCategory())
        {
            ImGui::TableNextColumn();
            DrawValueCell(Args, State);
        }

        // Fetched again, since a table first seen inside this row can grow ImGui's table pool and move the one above.
        LastDrawnHeight = GetTableRowBottom() - ImGui::GetCurrentTable()->RowPosY1;
    }

    void FPropertyRow::DrawNameCellActions(const FRowDrawState& State)
    {
        // Hung off the name cell, the row's only stable click target, since the value cell is the widget's.
        const bool bShiftHeld = ImGui::GetIO().KeyShift;
        if (State.bHasProperty && bShiftHeld && ImGui::IsItemHovered())
        {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            {
                CopyPropertyValue();
            }
            else if (State.bEditable && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                PastePropertyValue();
            }
        }

        // Skipped while Shift is held, so the copy chord does not also open the menu.
        const bool bCanExpand = !Children.IsEmpty();
        if (bShiftHeld || (!State.bHasProperty && !bCanExpand) || !ImGui::BeginPopupContextItem("##PropCtx"))
        {
            return;
        }

        if (State.bHasProperty)
        {
            if (ImGui::MenuItem(LE_ICON_CONTENT_COPY " Copy Value", "Shift+Right Click", false, IsCopyableProperty(PropertyHandle->Property)))
            {
                CopyPropertyValue();
            }
            if (ImGui::MenuItem(LE_ICON_CONTENT_PASTE " Paste Value", "Shift+Click", false, State.bEditable && CanPastePropertyValue()))
            {
                PastePropertyValue();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(LE_ICON_REFRESH " Reset to Default", nullptr, false, State.bDiffers && State.bEditable))
            {
                PerformResetToDefault();
            }
        }
        if (State.bTopLevel)
        {
            const bool bFavorite = EditorFavorites::HasProperty(*PropertyHandle->Property);
            if (ImGui::MenuItem(bFavorite ? LE_ICON_STAR_OFF " Remove from Favorites" : LE_ICON_STAR " Add to Favorites"))
            {
                EditorFavorites::ToggleProperty(*PropertyHandle->Property);
            }
        }
        if (State.bHasProperty && bCanExpand)
        {
            ImGui::Separator();
        }
        if (bCanExpand && ImGui::MenuItem(LE_ICON_EXPAND_ALL " Expand All"))
        {
            SetExpandedRecursive(true);
        }
        if (bCanExpand && ImGui::MenuItem(LE_ICON_COLLAPSE_ALL " Collapse All"))
        {
            SetExpandedRecursive(false);
        }
        ImGui::EndPopup();
    }

    void FPropertyRow::DrawValueCell(const FPropertyDrawArgs& Args, const FRowDrawState& State)
    {
        const bool bHasExtras = HasExtraControls();
        const FString TrailingPath = Callbacks.TrailingControlFn && (State.bTopLevel || Callbacks.bTrailingOnMembers) ? GetMemberPath() : FString();
        const bool bHasTrailing = !TrailingPath.IsEmpty();

        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(2, 0));
        const float SideColumnsWidth = (bHasExtras ? GetExtraControlsSectionWidth() : 0.0f) + (bHasTrailing ? Callbacks.TrailingControlWidth : 0.0f)
            + ResetColumnWidth + ImGui::GetStyle().CellPadding.x * 8.0f;
        const float CappedEditorWidth = MaxValueEditorWidth * ImGuiX::GetUIScale();
        const bool bCapped = !FillsRow() && ImGui::GetContentRegionAvail().x - SideColumnsWidth > CappedEditorWidth;
        const int32 ColumnCount = 2 + (bHasExtras ? 1 : 0) + (bHasTrailing ? 1 : 0) + (bCapped ? 1 : 0);
        if (!ImGui::BeginTable("EditorRow", ColumnCount, ImGuiTableFlags_NoBordersInBody | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::PopStyleVar();
            return;
        }

        if (bCapped)
        {
            ImGui::TableSetupColumn("##Editor", ImGuiTableColumnFlags_WidthFixed, CappedEditorWidth);
        }
        else
        {
            ImGui::TableSetupColumn("##Editor", ImGuiTableColumnFlags_WidthStretch);
        }
        if (bHasExtras)
        {
            ImGui::TableSetupColumn("##Extra", ImGuiTableColumnFlags_WidthFixed, GetExtraControlsSectionWidth());
        }
        if (bHasTrailing)
        {
            ImGui::TableSetupColumn("##Trailing", ImGuiTableColumnFlags_WidthFixed, Callbacks.TrailingControlWidth);
        }
        ImGui::TableSetupColumn("##Reset", ImGuiTableColumnFlags_WidthFixed, ResetColumnWidth);
        if (bCapped)
        {
            ImGui::TableSetupColumn("##Rest", ImGuiTableColumnFlags_WidthStretch);
        }

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        if (State.bValuesLocked)
        {
            ImGui::TextDisabled("(Multiple Values)");
        }
        else
        {
            const ImVec2 CellMin = ImGui::GetCursorScreenPos();
            const float CellWidth = ImGui::GetContentRegionAvail().x;
            DrawEditor(Args);
            if (State.bMultipleValues)
            {
                // Shaded over rather than drawn with lowered alpha, which a combo's popup would inherit.
                ImGui::GetWindowDrawList()->AddRectFilled(CellMin, ImVec2(CellMin.x + CellWidth, ImGui::GetItemRectMax().y),
                    ImGui::GetColorU32(ImGuiCol_WindowBg, 0.55f));
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGuiX::TextTooltip_Internal("The selected objects differ here. Editing sets them all.");
                }
            }
        }

        if (bHasExtras)
        {
            ImGui::TableNextColumn();
            DrawExtraControlsSection();
        }

        if (bHasTrailing)
        {
            ImGui::TableNextColumn();
            Callbacks.TrailingControlFn(PropertyHandle->Property, TrailingPath);
        }

        ImGui::TableNextColumn();
        if (State.bDiffers && State.bEditable)
        {
            DrawResetButtons();
        }

        ImGui::EndTable();
        ImGui::PopStyleVar();
    }

    TSpan<const FCStringView> FPropertyRow::GetLineNames() const
    {
        return Customization ? Customization->GetLineNames() : TSpan<const FCStringView>();
    }

    void FPropertyRow::DrawResetButtons()
    {
        const auto Button = [](FStringView Tooltip)
        {
            const bool bClicked = ValueFields::RowButton(LE_ICON_REFRESH "##Reset", ResetColumnWidth - 2.0f);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGuiX::TextTooltip_Internal(Tooltip);
            }
            return bClicked;
        };

        const TSpan<const FCStringView> Lines = GetLineNames();
        if (Lines.IsEmpty() && Button("Reset to default"))
        {
            PerformResetToDefault();
        }
        for (int32 Line = 0; Line < Lines.Num(); ++Line)
        {
            if (!Customization->LineDiffers(*PropertyHandle, Line))
            {
                ImGui::Dummy(ImVec2(ResetColumnWidth - 2.0f, ImGui::GetFrameHeight()));
                continue;
            }
            ImGui::PushID(Line);
            if (Button(Format("Reset {} to default", Lines[Line])))
            {
                PerformResetToDefault(Line);
            }
            ImGui::PopID();
        }
    }

    void FPropertyRow::DrawModifiedMarkers(float RowTopY) const
    {
        const float Padding = ImGui::GetCurrentTable()->RowCellPaddingY;
        const TSpan<const FCStringView> Lines = GetLineNames();
        if (Lines.IsEmpty() && LastDrawnHeight > 0.0f)
        {
            DrawModifiedMarker(RowTopY + Padding, RowTopY + LastDrawnHeight - Padding);
        }
        for (int32 Line = 0; Line < Lines.Num(); ++Line)
        {
            if (Customization->LineDiffers(*PropertyHandle, Line))
            {
                const float Top = RowTopY + Padding + Line * ImGui::GetFrameHeightWithSpacing();
                DrawModifiedMarker(Top, Top + ImGui::GetFrameHeight());
            }
        }
    }

    void FPropertyRow::DrawValueName(const char* Label)
    {
        const TSpan<const FCStringView> Lines = GetLineNames();
        const bool bNameLines = !Lines.IsEmpty() && IsTopLevel() && Callbacks.Heading == FName(*PropertyHandle->Property->GetPropertyDisplayName());
        if (Customization)
        {
            Customization->bLinesNamed = bNameLines;
        }

        // One item however many lines it has, so the tooltip and the menu cover all of them.
        const FCStringView Name(Label);
        bool bClipped = false;
        ImGui::BeginGroup();
        for (const FCStringView& Line : bNameLines ? Lines : TSpan<const FCStringView>(&Name, 1))
        {
            ImGui::AlignTextToFramePadding();
            bClipped |= DrawHeaderLabel(*Line);
        }
        ImGui::EndGroup();

        DrawRowTooltip(PropertyHandle.get(), PropertyHandle->Property, bClipped, FStringView(*Name, Name.Len()), GetDisabledReason());
    }

    void FPropertyRow::DrawCustomizedValue(const FPropertyDrawArgs& Args)
    {
        ImGui::BeginDisabled(IsReadOnly());
        ImGui::BeginGroup();
        ChangeOp = Customization->UpdateAndDraw(PropertyHandle, Args);
        ImGui::EndGroup();
        ImGui::EndDisabled();

        // A disabled widget reports no hover of its own, so the reason shows over the whole value instead.
        const FStringView Reason = GetDisabledReason();
        if (!Reason.IsEmpty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort))
        {
            ImGuiX::WrappedTooltip_Internal(Reason);
        }

        // Shown under the value rather than in a tooltip, since a refused value is something to fix, not something to discover.
        const FString Error = PropertyHandle->CheckCurrentValue();
        if (!Error.IsEmpty())
        {
            DrawPropertyError(FStringView(*Error, Error.Len()));
        }
    }

    void FPropertyRow::DrawChildren(float ChildOffset, const FPropertyDrawArgs& Args)
    {
        // Nested categories come last, since nothing but the next heading marks where one ends.
        bool bDrewRow = false;
        for (const bool bCategories : { false, true })
        {
            for (const TUniquePtr<FPropertyRow>& Row : Children)
            {
                if (Row->IsCategory() != bCategories || !Row->PassesFilter() || !Row->IsVisible())
                {
                    continue;
                }
                if (bDrewRow && bCategories)
                {
                    DrawCategoryGap();
                }
                Row->DrawRow(bCategories && IsCategory() ? ChildOffset + ChildIndentStep : ChildOffset, Args);
                bDrewRow = true;
            }
        }
    }

    FStringView FPropertyRow::GetFilterLabel() const
    {
        // Elements are labeled by index, which nobody searches.
        if (IsArrayElement() || PropertyHandle == nullptr || PropertyHandle->Property == nullptr)
        {
            return FStringView();
        }
        const FCStringView Display = PropertyHandle->Property->GetPropertyDisplayName();
        return FStringView(*Display, Display.Len());
    }

    bool FPropertyRow::HasMultipleValues() const
    {
        return Callbacks.IsMultiValueFn && IsTopLevel() && Callbacks.IsMultiValueFn(PropertyHandle->Property);
    }

    bool FPropertyRow::IsChanged() const
    {
        return PropertyHandle != nullptr && PropertyHandle->Property != nullptr && (PropertyHandle->DiffersFromDefault() || HasMultipleValues());
    }

    bool FPropertyRow::ApplyFilter(const FRowSearch& Search, bool bAncestorMatched, bool bAncestorChanged)
    {
        // Without this a search would silently expand the whole tree and leave it that way.
        if (Search.bJustActivated)
        {
            bExpandedSaved = bExpanded;
        }

        // Comparing reads the values, and one that moved since the last draw leaves its member rows pointing at freed memory.
        if (Search.bOnlyChanged)
        {
            SyncChildren();
        }

        const FStringView Label = GetFilterLabel();
        const bool bNamed   = Search.Text.IsActive() && !Label.IsEmpty() && ImGuiX::PassSearchFilter(Search.Text, Label);
        const bool bMatches = bNamed || bAncestorMatched || !Search.Text.IsActive();
        const bool bChanged = bAncestorChanged || (Search.bOnlyChanged && IsChanged());

        // Not short-circuited, since every descendant needs its own flag updated.
        bool bDescendantMatches = false;
        for (const TUniquePtr<FPropertyRow>& Child : Children)
        {
            bDescendantMatches |= Child->ApplyFilter(Search, bAncestorMatched || bNamed, bAncestorChanged || (bChanged && ChangesWhole()));
        }

        if (!Search.IsActive())
        {
            bPassesFilter = true;
            if (Search.bJustCleared)
            {
                bExpanded = bExpandedSaved;
            }
            return false;
        }

        // A matching row keeps its whole subtree, and only a match further down opens the rows on the way to it.
        const bool bShown = bMatches && (bChanged || !Search.bOnlyChanged);
        bPassesFilter = bShown || bDescendantMatches;
        if (bDescendantMatches)
        {
            bExpanded = true;
        }
        return bDescendantMatches || (bShown && (bNamed || (Search.bOnlyChanged && !bAncestorChanged)));
    }

    bool FPropertyRow::IsReadOnly() const
    {
        if (PropertyHandle == nullptr)
        {
            return false;
        }
        if (EditCondition.IsBound() && !EditCondition.Evaluate(GetEditConditionContainer()))
        {
            return true;
        }
        return PropertyHandle->Property->IsReadOnly();
    }

    FStringView FPropertyRow::GetDisabledReason() const
    {
        if (PropertyHandle == nullptr || !EditCondition.IsBound() || EditCondition.Evaluate(GetEditConditionContainer()))
        {
            return FStringView();
        }
        return PropertyHandle->Property->GetMetadata("EditConditionReason");
    }

    bool FPropertyRow::HasExtraControls() const
    {
        if (!bArrayElement)
        {
            return false;
        }

        // No menu for arrays locked against both resize and reorder.
        const FArrayPropertyRow* ArrayRow = static_cast<const FArrayPropertyRow*>(ParentRow);
        return ArrayRow->AllowResize() || ArrayRow->AllowReorder();
    }

    float FPropertyRow::GetExtraControlsSectionWidth() const
    {
        if (!bArrayElement)
        {
            return 0.0f;
        }

        // A grip for a reorderable array, delete for a resizable one, then the options menu.
        const FArrayPropertyRow* ArrayRow = static_cast<const FArrayPropertyRow*>(ParentRow);
        const int32 Buttons = 1 + (ArrayRow->AllowReorder() ? 1 : 0) + (ArrayRow->AllowResize() ? 1 : 0);
        return Buttons * ElementButtonWidth + (Buttons - 1) * ImGui::GetStyle().ItemSpacing.x + 4.0f;
    }

    void FPropertyRow::DrawExtraControlsSection()
    {
        FArrayPropertyRow* ArrayRow = static_cast<FArrayPropertyRow*>(ParentRow);
        const int32 Index = PropertyHandle->Index;
        const bool bAllowResize = ArrayRow->AllowResize();
        const bool bAllowReorder = ArrayRow->AllowReorder();
        const bool bCanMoveUp = bAllowReorder && Index > 0;
        const bool bCanMoveDown = bAllowReorder && Index + 1 < ArrayRow->GetElementCount();

        if (bAllowReorder)
        {
            ElementButton(LE_ICON_DRAG_VERTICAL "##Grip", ArrayRow->GetElementCount() > 1, "Drag to reorder");
            if (ImGui::IsItemActivated())
            {
                ArrayRow->BeginElementDrag(Index);
            }
            ImGui::SameLine();
        }
        if (bAllowResize)
        {
            if (ElementButton(LE_ICON_TRASH_CAN, true, "Remove element"))
            {
                ArrayRow->QueueRemoveElement(Index);
            }
            ImGui::SameLine();
        }

        ValueFields::RowButton(LE_ICON_DOTS_HORIZONTAL, ElementButtonWidth);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGuiX::TextTooltip_Internal("Array Element Options");
        }

        if (!ImGui::BeginPopupContextItem(nullptr, ImGuiPopupFlags_MouseButtonLeft))
        {
            return;
        }
        if (bAllowResize && ImGui::MenuItem(LE_ICON_PLUS " Insert New Element"))
        {
            ArrayRow->QueueInsertElement(Index);
        }
        if (bCanMoveUp && ImGui::MenuItem(LE_ICON_ARROW_UP " Move Element Up"))
        {
            ArrayRow->QueueMoveElement(Index, Index - 1);
        }
        if (bCanMoveDown && ImGui::MenuItem(LE_ICON_ARROW_DOWN " Move Element Down"))
        {
            ArrayRow->QueueMoveElement(Index, Index + 1);
        }
        if (bAllowResize && ImGui::MenuItem(LE_ICON_TRASH_CAN " Remove Element"))
        {
            ArrayRow->QueueRemoveElement(Index);
        }
        ImGui::EndPopup();
    }

    FLeafPropertyRow::FLeafPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks)
        : FPropertyRow(InPropHandle, InParentRow, InCallbacks)
    {
        Customization = MakeInlinePropertyCustomization(PropertyHandle->Property);
    }

    void FLeafPropertyRow::DrawHeader(const FPropertyDrawArgs& Args)
    {
        const FString Label = IsArrayElement() ? Lumina::Format("{}", PropertyHandle->Index) : FString(*PropertyHandle->Property->GetPropertyDisplayName());
        DrawValueName(*Label);
    }

    void FLeafPropertyRow::DrawEditor(const FPropertyDrawArgs& Args)
    {
        if (Customization)
        {
            DrawCustomizedValue(Args);
        }
        else
        {
            ImGui::TextUnformatted(LE_ICON_EXCLAMATION " Missing Property Customization");
        }
    }

    FCategoryPropertyRow::FCategoryPropertyRow(const FName& InCategory, const FPropertyChangedEventCallbacks& InCallbacks)
        : FPropertyRow(InCallbacks)
        , Category(InCategory)
    {
    }

    FStringView FCategoryPropertyRow::GetFilterLabel() const
    {
        return FStringView(*Category);
    }

    void FCategoryPropertyRow::DrawHeader(const FPropertyDrawArgs& Args)
    {
        const ImGuiStyle& Style = ImGui::GetStyle();
        const float TitleLeft = ImGui::GetCursorScreenPos().x;

        // Its own arrow and label stay hidden, since the title runs past the first column and the chevron sits at the far edge.
        ImGui::SetNextItemOpen(bExpanded);
        ImGui::PushStyleColor(ImGuiCol_Header, 0);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, EditorColors::RowBgActive());
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorColors::RowBgHovered());
        ImGui::PushStyleColor(ImGuiCol_Text, 0);
        bExpanded = ImGui::CollapsingHeader("##Category", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAllColumns);
        ImGui::PopStyleColor(4);

        const ImGuiTable& Table = *ImGui::GetCurrentTable();
        const ImVec2 Min = ImGui::GetItemRectMin();
        const ImVec2 Max = ImGui::GetItemRectMax();
        const ImVec2 ChevronMin(Max.x - (Max.y - Min.y), Min.y);
        const ImU32 Color = EditorColors::U32(bExpanded || ImGui::IsItemHovered() ? EditorColors::TextPrimary() : EditorColors::TextMuted());
        ImDrawList* DrawList = ImGui::GetWindowDrawList();

        ImRect Clip(Min, Max);
        Clip.ClipWith(Table.BgClipRect);
        ImGui::PushClipRect(Clip.Min, Clip.Max, false);
        const char* Chevron = bExpanded ? LE_ICON_CHEVRON_DOWN : LE_ICON_CHEVRON_RIGHT;
        DrawList->AddText(ImGuiX::CenteredIconPos(Chevron, ChevronMin, Max), Color, Chevron);

        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::SmallBold);
        const ImVec2 TitleSize = ImGui::CalcTextSize(*Category);
        const ImVec2 TitleMin(TitleLeft, ImFloor((Min.y + Max.y - TitleSize.y) * 0.5f));
        const ImVec2 TitleMax(ChevronMin.x, Max.y);
        ImGui::PushStyleColor(ImGuiCol_Text, Color);
        ImGui::RenderTextEllipsis(DrawList, TitleMin, TitleMax, TitleMax.x, *Category, nullptr, &TitleSize);
        ImGui::PopStyleColor();
        ImGuiX::Font::PopFont();

        const float LineLeft = ImMax(TitleMin.x + TitleSize.x + Style.ItemSpacing.x, Table.Columns[0].MaxX);
        if (LineLeft < ChevronMin.x)
        {
            const float LineY = ImFloor((Min.y + Max.y) * 0.5f);
            DrawList->AddRectFilled(ImVec2(LineLeft, LineY), ImVec2(ChevronMin.x, LineY + 1.0f), EditorColors::U32(EditorColors::PropertyCategoryBorder()));
        }
        ImGui::PopClipRect();

        if (TitleMin.x + TitleSize.x > TitleMax.x && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGuiX::WrappedTooltip_Internal(FStringView(*Category));
        }
    }
}

namespace Lumina
{
    void DrawPropertyError(FStringView Message)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.36f, 0.36f, 1.0f));
        ImGui::PushTextWrapPos(0.0f);
        const FString Line = FString(LE_ICON_ALERT_CIRCLE " ") + FString(Message.GetData(), Message.Len());
        ImGui::TextUnformatted(*Line, *Line + Line.Len());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    TSharedPtr<IPropertyTypeCustomization> MakeInlinePropertyCustomization(FProperty* Prop)
    {
        if (TSharedPtr<IPropertyTypeCustomization> Custom = PropertyTableInternal::FindCustomization(*Prop))
        {
            return Custom;
        }

        switch (Prop->GetType())
        {
        case EPropertyTypeFlags::Int8:   return FNumericPropertyCustomization<int8,   ImGuiDataType_S8>::MakeInstance();
        case EPropertyTypeFlags::Int16:  return FNumericPropertyCustomization<int16,  ImGuiDataType_S16>::MakeInstance();
        case EPropertyTypeFlags::Int32:  return FNumericPropertyCustomization<int32,  ImGuiDataType_S32>::MakeInstance();
        case EPropertyTypeFlags::Int64:  return FNumericPropertyCustomization<int64,  ImGuiDataType_S64>::MakeInstance();
        case EPropertyTypeFlags::UInt8:  return FNumericPropertyCustomization<uint8,  ImGuiDataType_U8>::MakeInstance();
        case EPropertyTypeFlags::UInt16: return FNumericPropertyCustomization<uint16, ImGuiDataType_U16>::MakeInstance();
        case EPropertyTypeFlags::UInt32: return FNumericPropertyCustomization<uint32, ImGuiDataType_U32>::MakeInstance();
        case EPropertyTypeFlags::Entity: return FEntityPropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::UInt64: return FNumericPropertyCustomization<uint64, ImGuiDataType_U64>::MakeInstance();
        case EPropertyTypeFlags::Float:  return FNumericPropertyCustomization<float,  ImGuiDataType_Float>::MakeInstance();
        case EPropertyTypeFlags::Double: return FNumericPropertyCustomization<double, ImGuiDataType_Double>::MakeInstance();
        case EPropertyTypeFlags::Bool:   return FBoolPropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::Object: return FCObjectPropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::SoftObject: return FSoftObjectPropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::Class:  return FClassPropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::SubStruct: return FSubStructPropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::Name:   return FNamePropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::String: return FStringPropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::Enum:   return FEnumPropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::Delegate: return FDelegatePropertyCustomization::MakeInstance();
        case EPropertyTypeFlags::ComponentRef: return FComponentRefPropertyCustomization::MakeInstance();
        default: return nullptr;
        }
    }
}
