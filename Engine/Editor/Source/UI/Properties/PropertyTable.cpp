#include "PropertyTable.h"

#include "Config/Config.h"
#include "Containers/Algorithm.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Object/Class.h"
#include "Core/Object/InstancedStruct.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Memory/Memory.h"
#include "Customizations/ValueFields.h"
#include "PropertyRows.h"
#include "Settings/EditorFavorites.h"
#include "Settings/EditorSettings.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina::PropertyTableInternal
{
    // The button's text, which is the function's name unless FUNCTION(Button = "...") gives one.
    FString ButtonLabel(const FFunction& Button)
    {
        const FCStringView Label = Button.GetMetadata("Button");
        return Label.IsEmpty() ? Button.GetFunctionName().ToString() : FString(Label.GetData(), Label.Len());
    }

    // The type's default instance to diff against, unless the object is that default itself.
    void* DefaultInstanceFor(void* InObject, CStruct* InType)
    {
        void* Default = InType != nullptr && InObject != nullptr ? InType->GetDefaultInstance() : nullptr;
        return Default != InObject ? Default : nullptr;
    }
}

namespace Lumina
{
    FPropertyTable::FPropertyTable()
        : FPropertyTable(nullptr, nullptr, nullptr)
    {
    }

    FPropertyTable::FPropertyTable(void* InObject, CStruct* InType)
        : FPropertyTable(InObject, InType, PropertyTableInternal::DefaultInstanceFor(InObject, InType))
    {
    }

    FPropertyTable::FPropertyTable(void* InObject, CStruct* InType, void* InDefaultObject)
    {
        Bind(InObject, InType, InDefaultObject);

        // The rows reach into script types, so they go while those types are still alive.
        ScriptsWillReloadHandle = FCoreDelegates::OnScriptsWillReload.AddLambda([this] { DropRows(); });
    }

    FPropertyTable::FPropertyTable(CObject* InObject)
        : FPropertyTable(InObject, InObject != nullptr ? InObject->GetClass() : nullptr)
    {
    }

    FPropertyTable::~FPropertyTable()
    {
        FCoreDelegates::OnScriptsWillReload.Remove(ScriptsWillReloadHandle);
    }

    void FPropertyTable::DrawTree(bool bReadOnly)
    {
        DrawTree(FPropertyDrawArgs{ bReadOnly });
    }

    void FPropertyTable::DrawTree(const FPropertyDrawArgs& InArgs)
    {
        // A table with no context of its own inherits the caller's, which is what nests a struct row.
        const FPropertyDrawArgs Args{ InArgs.bReadOnly, Context != nullptr ? *Context : InArgs.Context };

        EnsureTreeBuilt();
        if (Customization)
        {
            DrawCustomization(Args);
        }
        else
        {
            DrawProperties(Args);
        }

        // Last, since a button may change anything the rows above were drawn from.
        DrawButtons(Args);
    }

    void FPropertyTable::DrawButtons(const FPropertyDrawArgs& Args)
    {
        if (Buttons.IsEmpty())
        {
            return;
        }

        ImGui::PushID(this);
        ImGui::BeginDisabled(Args.bReadOnly);
        ImGui::Spacing();

        const FFunction* Pressed = nullptr;
        bool bDrewOne = false;
        const float Right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        for (const FFunction* Button : Buttons)
        {
            const FString Label = PropertyTableInternal::ButtonLabel(*Button);
            if (bOnlyChanged || (PropertyFilter.IsActive() && !PropertyFilter.PassFilter(*Label)))
            {
                continue;
            }

            // Wrapped by hand, since a row of actions should use the width it has and then break.
            const FString Text = Format("{} {}##{}", LE_ICON_PLAY_CIRCLE, Label, Button->GetFunctionName());
            const float Width = ImGui::CalcTextSize(*Text, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
            if (bDrewOne)
            {
                ImGui::SameLine();
                if (ImGui::GetCursorPosX() + Width > Right)
                {
                    ImGui::NewLine();
                }
            }
            bDrewOne = true;

            if (ImGui::Button(*Text))
            {
                Pressed = Button;
            }
            if (const FCStringView Tooltip = Button->GetMetadata("ToolTip"); !Tooltip.IsEmpty())
            {
                ImGuiX::TextTooltip("{}", Tooltip);
            }
        }

        ImGui::Spacing();
        ImGui::EndDisabled();
        ImGui::PopID();

        if (Pressed != nullptr)
        {
            PressButton(*Pressed, Args);
        }
    }

    void FPropertyTable::PressButton(const FFunction& Button, const FPropertyDrawArgs& Args)
    {
        if (ButtonHandler)
        {
            ButtonHandler(Button, Args);
            return;
        }

        const FPropertyChangedEvent Event{ Callbacks.Type, nullptr, FName(*PropertyTableInternal::ButtonLabel(Button)), true, -1 };
        PropertyTableInternal::OpenPropertyEdit(Callbacks, Event);
        FFunctionFrame(Button).Invoke(Object);
        PropertyTableInternal::ReportPropertyEdit(Callbacks, Event);
    }

    void FPropertyTable::DrawProperties(const FPropertyDrawArgs& Args)
    {
        ImGui::PushID(this);

        // Search runs first, so a filtered-out row cannot size the header column.
        constexpr const char* SearchHint = LE_ICON_MAGNIFY " Search properties...";
        if (bShowSearchBar && DefaultObject != nullptr)
        {
            DrawPropertySearchBar("##PropertySearch", SearchHint, PropertyFilter, bOnlyChanged);
        }
        else if (bShowSearchBar)
        {
            ImGuiX::SearchBar("##PropertySearch", PropertyFilter, SearchHint);
        }
        ApplyFilterState();

        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4, 3));
        const float LabelColumnWidth = UpdateLabelColumn();
        const float RowsTop = ImGui::GetCursorScreenPos().y;

        if (ImGui::BeginTable("GridTable", 2, ImGuiTableFlags_NoBordersInBody | ImGuiTableFlags_SizingStretchSame))
        {
            ImGui::TableSetupColumn("##Header", ImGuiTableColumnFlags_WidthFixed, LabelColumnWidth);
            ImGui::TableSetupColumn("##Editor", ImGuiTableColumnFlags_WidthStretch);

            const bool bFoldSoleCategory = Categories.Num() == 1 && !Callbacks.Heading.IsNone();
            bool bDrewCategory = false;
            for (const TUniquePtr<PropertyTableInternal::FCategoryPropertyRow>& Row : Categories)
            {
                // UpdateRow drains queued array mutations, so skipping it strands an edit made before the search.
                Row->UpdateRow();
                if (!Row->PassesFilter())
                {
                    continue;
                }

                if (bFoldSoleCategory)
                {
                    Row->DrawChildren(0.0f, Args);
                }
                else
                {
                    if (bDrewCategory)
                    {
                        PropertyTableInternal::DrawCategoryGap();
                    }
                    Row->DrawRow(0.0f, Args);
                    bDrewCategory = true;
                }
            }

            ImGui::EndTable();
        }
        LastRowsHeight = ImGui::GetCursorScreenPos().y - RowsTop;

        ImGui::PopStyleVar();
        ImGui::PopID();
    }

    // Measured from the panel's edge, so tables at different indents share one line, and dragging it in any of them moves them all.
    float FPropertyTable::UpdateLabelColumn()
    {
        constexpr float DefaultWidth = 200.0f;
        constexpr float DefaultShare = 0.36f;
        constexpr float MinWidth = 60.0f;
        constexpr float MaxShare = 0.75f;
        constexpr float GripReach = 4.0f;

        CDetailsPanelSettings* Settings = GetMutableDefault<CDetailsPanelSettings>();
        const float Scale = ImGuiX::GetUIScale();
        const ImRect Panel = ImGui::GetCurrentWindow()->WorkRect;
        const ImVec2 Cursor = ImGui::GetCursorScreenPos();
        const auto Fit = [&]
        {
            const float Wanted = Settings->LabelWidth > 0.0f ? Settings->LabelWidth * Scale : Math::Min(DefaultWidth * Scale, Panel.GetWidth() * DefaultShare);
            return Math::Max(Math::Min(Wanted, Panel.GetWidth() * MaxShare), MinWidth);
        };

        const float Divider = Panel.Min.x + Fit();
        const float Reach = GripReach * Scale;
        const ImRect Grip(Divider - Reach, Cursor.y, Divider + Reach, Cursor.y + LastRowsHeight);
        const ImGuiID GripId = ImGui::GetID("##LabelDivider");
        ImGui::KeepAliveID(GripId);

        bool bHovered = false;
        bool bHeld = false;
        const bool bPressed = ImGui::ButtonBehavior(Grip, GripId, &bHovered, &bHeld,
            ImGuiButtonFlags_FlattenChildren | ImGuiButtonFlags_PressedOnClick | ImGuiButtonFlags_PressedOnDoubleClick | ImGuiButtonFlags_NoNavFocus);
        if (bHovered || bHeld)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(Divider, Grip.Min.y), ImVec2(Divider, Grip.Max.y), ImGui::GetColorU32(bHeld ? ImGuiCol_SeparatorActive : ImGuiCol_SeparatorHovered), 2.0f);
        }

        // The grip stays held through a double click, or the value that slides under the mouse would take it too.
        const bool bFitAgain = bPressed && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        if (bFitAgain)
        {
            Settings->LabelWidth = 0.0f;
        }
        else if (bPressed)
        {
            bDraggingLabels = true;
        }
        else if (bHeld && bDraggingLabels && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f))
        {
            Settings->LabelWidth = Math::Clamp(ImGui::GetIO().MousePos.x - Panel.Min.x, MinWidth, Panel.GetWidth() * MaxShare) / Scale;
        }

        if ((bFitAgain || (bDraggingLabels && !bHeld)) && Global::GConfig != nullptr)
        {
            Global::GConfig->SaveSettings(CDetailsPanelSettings::StaticClass());
        }
        bDraggingLabels &= bHeld;

        // A column is as wide as it asks for plus the padding at both of its sides.
        return Math::Max(Panel.Min.x + Fit() - Cursor.x - ImGui::GetStyle().CellPadding.x * 2.0f, 1.0f);
    }

    bool FPropertyTable::IsEmpty()
    {
        EnsureTreeBuilt();
        return Customization == nullptr && Categories.IsEmpty() && Buttons.IsEmpty();
    }

    void FPropertyTable::UpdateRows()
    {
        if (bDirty || Customization)
        {
            return;
        }
        for (const TUniquePtr<PropertyTableInternal::FCategoryPropertyRow>& Row : Categories)
        {
            Row->UpdateRow();
        }
    }

    void FPropertyTable::MarkDirty()
    {
        bDirty = true;
    }

    void FPropertyTable::SetObject(void* InObject, CStruct* StructType)
    {
        if (Object != InObject || Struct != StructType)
        {
            SetObject(InObject, StructType, PropertyTableInternal::DefaultInstanceFor(InObject, StructType));
        }
    }

    void FPropertyTable::SetObject(void* InObject, CStruct* StructType, void* InDefaultObject)
    {
        // Rebinding drops every row and its expansion state, so pointing at what the table already holds is skipped.
        if (Object == InObject && Struct == StructType && DefaultObject == InDefaultObject)
        {
            return;
        }
        Bind(InObject, StructType, InDefaultObject);
        DropRows();
    }

    void FPropertyTable::SetPostEditCallback(FPropertyChangedEventFn Callback)
    {
        Callbacks.PostChangeCallback = Move(Callback);
    }

    void FPropertyTable::SetStartEditCallback(FPropertyChangedEventFn Callback)
    {
        Callbacks.StartChangeCallback = Move(Callback);
    }

    void FPropertyTable::SetFinishEditCallback(FPropertyChangedEventFn Callback)
    {
        Callbacks.FinishChangeCallback = Move(Callback);
    }

    void FPropertyTable::SetMultiValueFn(FPropertyMultiValueFn Fn)
    {
        Callbacks.IsMultiValueFn = Move(Fn);
    }

    void FPropertyTable::SetEditMultipleValues(bool bEdit)
    {
        Callbacks.bEditMultipleValues = bEdit;
    }

    void FPropertyTable::SetTrailingControl(FPropertyTrailingControlFn Fn, float Width, bool bOnMembers)
    {
        Callbacks.TrailingControlFn = Move(Fn);
        Callbacks.TrailingControlWidth = Width;
        Callbacks.bTrailingOnMembers = bOnMembers;
    }

    void DrawPropertySearchBar(const char* Id, const char* Hint, ImGuiTextFilter& Filter, bool& bOnlyChanged, float TrailingWidth)
    {
        const float ButtonWidth = ImGui::GetFrameHeight();
        ImGuiX::SearchBar(Id, Filter, Hint, ImGui::GetContentRegionAvail().x - ButtonWidth - ImGui::GetStyle().ItemSpacing.x * 2.0f - TrailingWidth);
        ImGui::SameLine();
        ImGui::PushID(Id);
        ImGui::PushStyleColor(ImGuiCol_Text, bOnlyChanged ? EditorColors::Accent() : EditorColors::TextMuted());
        if (ValueFields::RowButton(LE_ICON_PENCIL "##OnlyChanged", ButtonWidth))
        {
            bOnlyChanged = !bOnlyChanged;
        }
        ImGui::PopStyleColor();
        ImGui::PopID();
        ImGuiX::TextTooltip("{}", bOnlyChanged ? "Showing only what differs from its default. Click to show everything." : "Show only what differs from its default.");
    }

    void FPropertyTable::SetSearch(const FPropertySearch& Search)
    {
        bOnlyChanged = Search.bOnlyChanged;
        const FStringView Text = Search.Text;
        const int32 Count = Math::Min(Text.Len(), static_cast<int32>(sizeof(PropertyFilter.InputBuf) - 1));
        if (Count > 0)
        {
            Memory::Memcpy(PropertyFilter.InputBuf, Text.GetData(), Count);
        }
        PropertyFilter.InputBuf[Count] = 0;
        PropertyFilter.Build();
    }

    bool FPropertyTable::PrepareAndTestFilter()
    {
        EnsureTreeBuilt();

        if (!bOnlyChanged && PropertyFilter.IsActive() && Algo::AnyOf(Buttons, [this](const FFunction* Button) { return PropertyFilter.PassFilter(*PropertyTableInternal::ButtonLabel(*Button)); }))
        {
            ApplyFilterState();
            return true;
        }

        if (Customization != nullptr)
        {
            return Customization->ApplySearch(GetCustomizationHandle(), { FStringView(PropertyFilter.InputBuf), bOnlyChanged });
        }

        ApplyFilterState();
        if (!IsFiltering())
        {
            return true;
        }

        for (const TUniquePtr<PropertyTableInternal::FCategoryPropertyRow>& Row : Categories)
        {
            if (Row->PassesFilter())
            {
                return true;
            }
        }
        return false;
    }

    bool FPropertyTable::MatchesSearch(const FPropertySearch& Search, FStringView Title)
    {
        // A title match shows the table in full, since that is what searching for it means.
        const bool bTitleMatches = ImGuiX::PassSearchFilter(Search.Text, Title);
        SetSearch({ bTitleMatches ? FStringView() : Search.Text, Search.bOnlyChanged });
        return (bTitleMatches && !Search.bOnlyChanged) || PrepareAndTestFilter();
    }

    void FPropertyTable::OnScriptsReloaded(const Scripting::FScriptReload& Reload)
    {
        // A replaced type may already be freed, so it is only compared and its replacement is what gets read.
        CStruct* ReplacedType = static_cast<CStruct*>(Reload.FindReplacement(Struct));
        CStruct* LiveType = ReplacedType != nullptr ? ReplacedType : Struct;

        // Only an object table can be reinstanced, so a struct table's value pointer is never looked up as one.
        const bool bObjectTable = LiveType != nullptr && LiveType->IsA<CClass>();
        if (CObject* Replacement = bObjectTable ? Reload.FindReplacement(Object) : nullptr)
        {
            Bind(Replacement, Replacement->GetClass(), PropertyTableInternal::DefaultInstanceFor(Replacement, Replacement->GetClass()));
        }
        else if (ReplacedType != nullptr)
        {
            Bind(Object, ReplacedType, DefaultObject);
        }

        DropRows();
    }

    void FPropertyTable::Bind(void* InObject, CStruct* StructType, void* InDefaultObject)
    {
        Object = InObject;
        Struct = StructType;
        DefaultObject = InDefaultObject;
        Callbacks.Type = StructType;
        Callbacks.Instance = InObject;
    }

    void FPropertyTable::DropRows()
    {
        Categories.Reset();
        Buttons.Reset();
        Customization = nullptr;
        CustomizationHandle = nullptr;
        bCustomizationEditActive = false;
        bDirty = true;
    }

    void FPropertyTable::EnsureTreeBuilt()
    {
        const uint64 Favorites = EditorFavorites::HashProperties();
        if (!bDirty && Favorites == BuiltFavorites)
        {
            return;
        }

        Customization = Struct != nullptr ? PropertyTableInternal::FindCustomization(*Struct) : nullptr;
        if (Customization != nullptr)
        {
            Customization->OpenEdit = [this]
            {
                PropertyTableInternal::OpenPropertyEdit(Callbacks, FPropertyChangedEvent{ Callbacks.Type, nullptr, FName(), false, -1 });
                bCustomizationEditActive = true;
            };
        }
        if (Customization == nullptr)
        {
            RebuildTree();
        }

        Buttons.Reset();
        for (const FFunction* Function : Struct != nullptr && Object != nullptr ? Struct->GetFunctions() : TSpan<FFunction* const>())
        {
            if (Function->HasMetadata("Button") && Function->GetArguments().IsEmpty())
            {
                Buttons.Add(Function);
            }
        }
        BuiltFavorites = Favorites;
        bDirty = false;
    }

    void FPropertyTable::RebuildTree()
    {
        Categories.Reset();
        if (Struct == nullptr || Object == nullptr)
        {
            return;
        }

        TVector<FProperty*> Ordered;
        for (FProperty* Property : Struct->GetProperties())
        {
            if (Property->IsVisible())
            {
                Ordered.Add(Property);
            }
        }
        const auto FirstOther = Algo::StablePartition(Ordered, [](const FProperty* Property) { return EditorFavorites::HasProperty(*Property); });
        const int32 NumFavorites = (int32)(FirstOther - Ordered.begin());

        for (int32 Index = 0; Index < Ordered.Num(); ++Index)
        {
            FProperty* Property = Ordered[Index];
            const FCStringView Category = Property->HasMetadata("Category") ? Property->GetMetadata("Category") : FCStringView("General");
            const FCStringView Path = Index < NumFavorites ? PropertyTableInternal::kFavoritesCategory : Category;
            PropertyTableInternal::FPropertyRow* Target = nullptr;
            for (const FName& Segment : PropertyTableInternal::SplitCategoryPath(FStringView(*Path, Path.Len())))
            {
                Target = Target == nullptr ? FindOrCreateCategoryRow(Segment) : Target->FindOrCreateCategoryChild(Segment);
            }
            if (Target == nullptr)
            {
                Target = FindOrCreateCategoryRow(FName("General"));
            }
            TSharedPtr<FPropertyHandle> Handle = MakeShared<FPropertyHandle>(Object, DefaultObject, Property);
            Handle->ContainerStruct = Struct;
            Target->AddPropertyRow(Handle);
        }
    }

    void FPropertyTable::ApplyFilterState()
    {
        const bool bFiltering   = IsFiltering();
        const bool bJustActive  = bFiltering && !bWasFiltering;
        const bool bJustCleared = !bFiltering && bWasFiltering;
        bWasFiltering = bFiltering;

        // The tree is rebuilt underneath by array edits and object swaps, so a stale flag would hide a row.
        if (!bFiltering && !bJustCleared)
        {
            return;
        }
        const PropertyTableInternal::FRowSearch Search{ PropertyFilter, bOnlyChanged, bJustActive, bJustCleared };
        for (const TUniquePtr<PropertyTableInternal::FCategoryPropertyRow>& Row : Categories)
        {
            Row->ApplyFilter(Search);
        }
    }

    const TSharedPtr<FPropertyHandle>& FPropertyTable::GetCustomizationHandle()
    {
        if (CustomizationHandle == nullptr)
        {
            CustomizationHandle = MakeShared<FPropertyHandle>(Object, nullptr);
        }
        return CustomizationHandle;
    }

    void FPropertyTable::DrawCustomization(const FPropertyDrawArgs& Args)
    {
        // Applied every draw, since a cleared or title-matched search never reaches PrepareAndTestFilter.
        Customization->ApplySearch(GetCustomizationHandle(), { FStringView(PropertyFilter.InputBuf), bOnlyChanged });

        const EPropertyChangeOp Op = Customization->UpdateAndDraw(CustomizationHandle, Args);
        PropertyTableInternal::DispatchPropertyChange(Op, bCustomizationEditActive, Callbacks, nullptr, nullptr, [this]
        {
            Customization->UpdatePropertyValue(CustomizationHandle);
        });
    }

    PropertyTableInternal::FCategoryPropertyRow* FPropertyTable::FindOrCreateCategoryRow(const FName& CategoryName)
    {
        for (const TUniquePtr<PropertyTableInternal::FCategoryPropertyRow>& Row : Categories)
        {
            if (Row->GetCategoryName() == CategoryName)
            {
                return Row.get();
            }
        }

        Categories.Add(MakeUnique<PropertyTableInternal::FCategoryPropertyRow>(CategoryName, Callbacks));
        return Categories.Last().get();
    }

    bool DrawInstancedStructEditor(const char* StrId, FInstancedStruct& Value, CStruct* BaseStruct, FPropertyTable& Table)
    {
        CStruct* Chosen = Value.GetScriptStruct();
        bool bChanged = false;
        if (ImGuiX::StructCombo(StrId, BaseStruct, Chosen))
        {
            Value.InitializeAs(Chosen);
            bChanged = true;
        }

        if (CStruct* Current = Value.GetScriptStruct())
        {
            // Rebinding drops the rows, so only a real change of memory or type does it.
            void* Memory = Value.GetMutableMemory();
            if (Table.GetObject() != Memory || Table.GetType() != Current)
            {
                Table.SetObject(Memory, Current);
            }

            Table.SetShowSearchBar(false);
            Table.DrawTree();
        }
        return bChanged;
    }
}
