#include "EditorPCH.h"
#include "AssetPickerFilter.h"

#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Paths/Paths.h"
#include "Session/SessionOps.h"
#include "Thumbnails/ThumbnailManager.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/EditorToolContext.h"
#include "ValueFields.h"

namespace Lumina::AssetPickerFilter
{
    namespace
    {
        // The boundary test stops a plugin path like /GameplayAbilities from reading as /Game content.
        bool HasRoot(FStringView Path, FStringView Root)
        {
            if (Path.Len() < Root.Len())
            {
                return false;
            }

            for (int32 i = 0; i < Root.Len(); ++i)
            {
                char A = Path[i];
                char B = Root[i];
                if (A >= 'A' && A <= 'Z') { A += 32; }
                if (B >= 'A' && B <= 'Z') { B += 32; }
                if (A != B)
                {
                    return false;
                }
            }

            return Path.Len() == Root.Len() || Path[Root.Len()] == '/';
        }
    }

    EAssetSource ClassifyAssetPath(FStringView AssetPath)
    {
        if (HasRoot(AssetPath, "/Game"))
        {
            return EAssetSource::Project;
        }

        if (HasRoot(AssetPath, "/Engine") || HasRoot(AssetPath, "/Editor"))
        {
            return EAssetSource::Engine;
        }

        return EAssetSource::Plugin;
    }

    FState& GetState()
    {
        static FState State;
        return State;
    }

    bool PassesSourceFilter(FStringView AssetPath)
    {
        const FState& State = GetState();
        if (!State.IsAnyActive())
        {
            return true;
        }

        switch (ClassifyAssetPath(AssetPath))
        {
        case EAssetSource::Project: return !State.bHideProjectContent;
        case EAssetSource::Engine:  return !State.bHideEngineContent;
        case EAssetSource::Plugin:  return !State.bHidePluginContent;
        }

        return true;
    }

    void DrawFilterButton(float ButtonWidth)
    {
        FState& State = GetState();
        const bool bActive = State.IsAnyActive();

        if (bActive)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, EditorColors::Accent());
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
        }

        if (ImGui::Button(LE_ICON_FILTER, ImVec2(ButtonWidth, 0.0f)))
        {
            ImGui::OpenPopup("##AssetSourceFilter");
        }

        if (bActive)
        {
            ImGui::PopStyleColor(2);
        }

        ImGuiX::TextTooltip("{}", bActive
            ? "Filter by source. Some assets are hidden."
            : "Filter by source (engine, plugin, project content).");

        if (ImGui::BeginPopup("##AssetSourceFilter"))
        {
            ImGui::TextColored(EditorColors::TextMuted(), "SOURCES");
            ImGui::Separator();

            ImGui::Checkbox("Hide Project Content", &State.bHideProjectContent);
            ImGui::Checkbox("Hide Engine Content",  &State.bHideEngineContent);
            ImGui::Checkbox("Hide Plugin Content",  &State.bHidePluginContent);

            ImGui::Separator();

            ImGui::BeginDisabled(!State.IsAnyActive());
            if (ImGui::MenuItem(LE_ICON_CLOSE_CIRCLE " Clear Filters"))
            {
                State = FState();
            }
            ImGui::EndDisabled();

            ImGui::EndPopup();
        }
    }

    FAssetDataPtr GetSelectedAssetOfClass(const CClass* Class)
    {
        const IEditorToolContext* Tools = SessionOps::GetToolContext();
        FAssetDataPtr Selected = Tools != nullptr ? Tools->GetContentBrowserSelectedAsset() : nullptr;
        if (Selected == nullptr || Class == nullptr)
        {
            return nullptr;
        }

        // Null when the asset's class is not registered, e.g. it belongs to an unloaded plugin.
        const CClass* SelectedClass = FindObject<CClass>(Selected->AssetClass);
        return SelectedClass != nullptr && SelectedClass->IsChildOf(Class) ? Selected : nullptr;
    }

    bool DrawClearButton(const char* Tooltip)
    {
        const bool bPressed = ImGuiX::ToneButton(LE_ICON_CLOSE_CIRCLE "##Clear", ImGuiX::EButtonTone::Danger, kButtonSize);
        ImGuiX::TextTooltip("{}", Tooltip);
        return bPressed;
    }

    namespace
    {
        constexpr int32 kSlotActions = 3;

        float SlotActionWidth()
        {
            return ImFloor(ImGui::GetFrameHeight() * 0.75f);
        }

        const FPackageThumbnail* FindThumbnail(FStringView PackagePath)
        {
            return PackagePath.IsEmpty() ? nullptr : FThumbnailManager::Get().GetThumbnailForPackage(FName(PackagePath));
        }

        ImTextureRef ThumbnailOf(FStringView PackagePath)
        {
            const FPackageThumbnail* Thumbnail = FindThumbnail(PackagePath);
            return Thumbnail != nullptr ? ImGuiX::ToImTextureRef(Thumbnail->LoadedImage)
                                        : ImGuiX::ToImTextureRef(Paths::GetEngineResourceDirectory() + "/Textures/File.png");
        }

        void OpenAsset(FStringView Path)
        {
            const FAssetDataPtr Asset = FAssetRegistry::Get().GetAssetByPath(Path);
            IEditorToolContext* Tools = SessionOps::GetToolContext();
            if (Asset != nullptr && Tools != nullptr)
            {
                Tools->OpenAssetEditor(Asset->AssetGUID);
            }
        }

        void BrowseTo(FStringView Path)
        {
            if (IEditorToolContext* Tools = SessionOps::GetToolContext())
            {
                Tools->BrowseToAsset(Path);
            }
        }

        void AcceptDrop(CClass* Class, FAssetSlot::FEdit& Edit)
        {
            if (ImGui::BeginDragDropTarget())
            {
                if (CObject* Dropped = DragDrop::AcceptAssetOfClass(Class))
                {
                    Edit.Dropped = Dropped;
                }
                ImGui::EndDragDropTarget();
            }
        }
    }

    float GetSlotActionsWidth()
    {
        return kSlotActions * (SlotActionWidth() + ImGui::GetStyle().ItemInnerSpacing.x);
    }

    ESlotAction DrawSlotActions(bool bSelectionFits, const char* SelectHint, FStringView AssetPath, bool bHasValue)
    {
        ESlotAction Result = ESlotAction::None;
        const auto Action = [](const char* Icon, bool bEnabled, const char* Tooltip)
        {
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::BeginDisabled(!bEnabled);
            const bool bClicked = ValueFields::RowButton(Icon, SlotActionWidth());
            ImGui::EndDisabled();
            ImGuiX::TextTooltip("{}", Tooltip);
            return bClicked;
        };

        // First, since it is most useful exactly when the slot is empty.
        if (Action(LE_ICON_ARROW_LEFT_CIRCLE "##UseSelected", bSelectionFits, bSelectionFits ? "Use the asset selected in the Content Browser." : SelectHint))
        {
            Result = ESlotAction::UseSelected;
        }
        if (Action(LE_ICON_MAGNIFY "##Browse", !AssetPath.IsEmpty(), "Show in the Content Browser."))
        {
            BrowseTo(AssetPath);
        }
        if (Action(LE_ICON_CLOSE "##Clear", bHasValue, "Clear"))
        {
            Result = ESlotAction::Clear;
        }
        return Result;
    }

    bool IsSlotRequired(const FProperty* Property)
    {
        return Property != nullptr && Property->HasEditorFlag(EPropertyEditorFlags::Required);
    }

    bool BeginSlotCombo(FStringView Name, bool bRequired, bool bMissing, ImGuiComboFlags HeightFlag)
    {
        const bool bFilled = !Name.IsEmpty();
        const ImVec4 Color = bMissing || (!bFilled && bRequired) ? EditorColors::Danger()
            : bFilled ? EditorColors::TextPrimary() : EditorColors::TextMuted();
        const FString Text = !bFilled ? FString("None") : bMissing ? FString(LE_ICON_ALERT " ") + FString(Name) : FString(Name);

        const float Height = ImGui::GetFrameHeight();
        const float Width = Math::Max(ImGui::GetContentRegionAvail().x - GetSlotActionsWidth(), Height * 2.0f);
        const ImVec2 Min = ImGui::GetCursorScreenPos();
        const ImVec2 Padding = ImGui::GetStyle().FramePadding;
        ImDrawList* DrawList = ImGui::GetWindowDrawList();

        // Drawn over an empty combo, which would otherwise tint its arrow along with the name.
        ImGui::SetNextItemWidth(Width);
        const bool bOpen = ImGui::BeginCombo("##Pick", "", HeightFlag | ImGuiComboFlags_PopupAlignLeft);
        DrawList->PushClipRect(Min, ImVec2(Min.x + Width - Height, Min.y + Height), true);
        DrawList->AddText(ImVec2(Min.x + Padding.x, Min.y + Padding.y), ImGui::GetColorU32(Color), *Text);
        DrawList->PopClipRect();
        return bOpen;
    }

    FAssetSlot::FEdit FAssetSlot::Draw(CClass* Class, const FValue& Value)
    {
        FEdit Edit;
        const bool bFilled = !Value.Name.IsEmpty();

        ImGui::PushID(this);
        ImGui::BeginGroup();
        DrawThumbnail(Class, Value, Edit);

        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
        if (BeginSlotCombo(Value.Name, Value.bRequired, Value.bMissing, ImGuiComboFlags_HeightLargest))
        {
            DrawPicker(Class, Value, Edit);
            ImGui::EndCombo();
        }
        else
        {
            AcceptDrop(Class, Edit);
            ImGuiX::TextTooltip("{}", Value.bMissing ? FString("Missing ") + FString(Value.Path)
                : !Value.Path.IsEmpty() ? FString(Value.Path) : FString("Pick an asset, or drop one here."));
            DrawMenu(Value, Edit);
        }

        const FAssetDataPtr Selected = GetSelectedAssetOfClass(Class);
        switch (DrawSlotActions(Selected != nullptr, "Select a compatible asset in the Content Browser to use it here.", Value.Path, bFilled))
        {
        case ESlotAction::UseSelected: Edit.Picked = Selected; break;
        case ESlotAction::Clear:       Edit.bCleared = true;   break;
        case ESlotAction::None:        break;
        }

        ImGui::EndGroup();
        ImGui::PopID();
        return Edit;
    }

    void FAssetSlot::DrawThumbnail(CClass* Class, const FValue& Value, FEdit& Edit)
    {
        constexpr float PreviewSize = 160.0f;

        const float Side = ImGui::GetFrameHeight();
        const ImVec2 Min = ImGui::GetCursorScreenPos();
        const ImTextureRef Picture = ThumbnailOf(Value.Path);
        ImGui::InvisibleButton("##Thumbnail", ImVec2(Side, Side));
        AcceptDrop(Class, Edit);
        ImGui::GetWindowDrawList()->AddImage(Picture, Min, ImVec2(Min.x + Side, Min.y + Side), ImVec2(0, 0), ImVec2(1, 1),
            ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, Value.Name.IsEmpty() ? 0.35f : 1.0f)));

        if (Value.Path.IsEmpty() || !ImGui::IsItemHovered())
        {
            return;
        }
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            OpenAsset(Value.Path);
        }
        else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort) && ImGui::BeginTooltip())
        {
            if (FindThumbnail(Value.Path) != nullptr)
            {
                const float Size = PreviewSize * ImGuiX::GetUIScale();
                ImGui::Image(Picture, ImVec2(Size, Size));
            }
            ImGui::TextUnformatted(Value.Name.GetData(), Value.Name.GetData() + Value.Name.Len());
            ImGui::TextDisabled("Double-click to open");
            ImGui::EndTooltip();
        }
    }

    void FAssetSlot::DrawMenu(const FValue& Value, FEdit& Edit)
    {
        if (Value.Name.IsEmpty() || !ImGui::BeginPopupContextItem("##SlotMenu"))
        {
            return;
        }

        const bool bHasPath = !Value.Path.IsEmpty();
        if (ImGui::MenuItem(LE_ICON_OPEN_IN_NEW " Open", nullptr, false, bHasPath && !Value.bMissing))
        {
            OpenAsset(Value.Path);
        }
        if (ImGui::MenuItem(LE_ICON_MAGNIFY " Show in Content Browser", nullptr, false, bHasPath))
        {
            BrowseTo(Value.Path);
        }
        if (ImGui::MenuItem(LE_ICON_CONTENT_COPY " Copy Path", nullptr, false, bHasPath))
        {
            ImGui::SetClipboardText(*FString(Value.Path));
        }
        ImGui::Separator();
        if (ImGui::MenuItem(LE_ICON_CLOSE " Clear"))
        {
            Edit.bCleared = true;
        }
        ImGui::EndPopup();
    }

    void FAssetSlot::DrawPicker(const CClass* Class, const FValue& Value, FEdit& Edit)
    {
        const float Scale = ImGuiX::GetUIScale();
        const float ListWidth = Math::Max(ImGui::GetContentRegionAvail().x, 260.0f * Scale);
        const float FilterWidth = ImGui::GetFrameHeight();

        if (ImGui::IsWindowAppearing())
        {
            SearchFilter.Clear();
            ImGui::SetKeyboardFocusHere();
        }
        ImGuiX::SearchBar("##Search", SearchFilter, LE_ICON_FILE_SEARCH " Search assets...", ListWidth - FilterWidth - ImGui::GetStyle().ItemSpacing.x);
        ImGui::SameLine();
        DrawFilterButton(FilterWidth);

        TVector<FAssetDataPtr> Shown;
        for (const FAssetDataPtr& Asset : Assets.Get(Class))
        {
            if (ImGuiX::PassSearchFilter(SearchFilter, *Asset->AssetName) && PassesSourceFilter(Asset->Path))
            {
                Shown.Add(Asset);
            }
        }

        // Typing a name and pressing Enter takes the first match, without reaching for the mouse.
        if (SearchFilter.IsActive() && !Shown.IsEmpty() && ImGui::IsKeyPressed(ImGuiKey_Enter, false))
        {
            Edit.Picked = Shown[0];
            ImGui::CloseCurrentPopup();
        }

        constexpr int32 MaxRowsShown = 9;
        const float RowHeight = 32.0f * Scale;
        const float ListHeight = Math::Min(static_cast<int32>(Shown.Num()), MaxRowsShown) * (RowHeight + ImGui::GetStyle().CellPadding.y * 2.0f) + 2.0f;
        if (Shown.IsEmpty())
        {
            const bool bNoneExist = Assets.Get(Class).IsEmpty() && Class != nullptr;
            ImGui::TextDisabled("%s", bNoneExist ? *(FString("The project has no ") + *Class->MakeDisplayName() + " assets.") : "Nothing matches.");
        }
        else if (ImGui::BeginTable("##Assets", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH, ImVec2(ListWidth, ListHeight)))
        {
            ImGui::TableSetupColumn("##Thumbnail", ImGuiTableColumnFlags_WidthFixed, RowHeight);
            ImGui::TableSetupColumn("##Name", ImGuiTableColumnFlags_WidthStretch);

            // Only the rows in view, since a project can hold thousands and each one drawn asks for its thumbnail.
            ImGuiListClipper Clipper;
            Clipper.Begin(Shown.Num());
            while (Clipper.Step())
            {
                for (int32 Index = Clipper.DisplayStart; Index < Clipper.DisplayEnd; ++Index)
                {
                    const FAssetDataPtr& Asset = Shown[Index];
                    ImGui::PushID(Asset.Get());
                    ImGui::TableNextRow(ImGuiTableRowFlags_None, RowHeight);
                    ImGui::TableNextColumn();
                    if (ImGui::Selectable("##Asset", FStringView(Asset->Path) == Value.Path, ImGuiSelectableFlags_SpanAllColumns, ImVec2(0.0f, RowHeight)))
                    {
                        Edit.Picked = Asset;
                    }
                    ImGuiX::TextTooltip("{}", Asset->Path);
                    ImGui::SameLine(0.0f, 0.0f);
                    ImGui::Image(ThumbnailOf(Asset->Path), ImVec2(RowHeight, RowHeight));

                    ImGui::TableNextColumn();
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImFloor((RowHeight - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextUnformatted(*Asset->AssetName);
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
    }

    const TVector<FAssetDataPtr>& FAssetsOfClassCache::Get(const CClass* Class)
    {
        if (!StaleLatch.Refresh(Class, CachedClass))
        {
            return Assets;
        }

        if (Class == nullptr)
        {
            Assets.Reset();
            return Assets;
        }

        Assets = FAssetRegistry::Get().FindByPredicate([Class](const FAssetData& Data)
        {
            // Null when the asset's class is not registered, e.g. it belongs to an unloaded plugin.
            const CClass* DataClass = FindObject<CClass>(Data.AssetClass);
            return DataClass != nullptr && DataClass->IsChildOf(Class);
        });

        Algo::Sort(Assets, [](const FAssetDataPtr& A, const FAssetDataPtr& B)
        {
            return strcmp(*A->AssetName, *B->AssetName) < 0;
        });

        return Assets;
    }
}
