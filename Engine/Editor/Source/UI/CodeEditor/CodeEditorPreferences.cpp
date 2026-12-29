#include "CodeEditorPreferences.h"

#include <imgui.h>
#include "CodeEditorThemes.h"
#include "Config/Config.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Settings/EditorSettings.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "UI/Tools/EditorToolContext.h"

namespace Lumina::CodeEditorPreferences
{
    void DrawQuickSettings(IEditorToolContext* Tools)
    {
        CCodeEditorSettings* Settings = GetMutableDefault<CCodeEditorSettings>();
        bool bSave = false;

        if (ImGui::BeginCombo("Theme", *Settings->Theme.Name))
        {
            for (const FString& Theme : CodeEditorThemes::List())
            {
                if (ImGui::Selectable(*Theme, Theme == Settings->Theme.Name))
                {
                    Settings->Theme.Name = Theme;
                    bSave = true;
                }
            }
            ImGui::EndCombo();
        }

        ImGuiX::SliderFloat("Font scale", &Settings->FontScale, 0.75f, 3.0f, "%.2fx");
        bSave |= ImGui::IsItemDeactivatedAfterEdit();
        bSave |= ImGui::Checkbox("Suggest while typing", &Settings->bSuggestWhileTyping);
        bSave |= ImGui::Checkbox("Line numbers", &Settings->bShowLineNumbers);
        bSave |= ImGui::Checkbox("Minimap", &Settings->bShowMiniMap);
        bSave |= ImGui::Checkbox("Indent guides", &Settings->bShowIndentGuides);
        bSave |= ImGui::Checkbox("Whitespace", &Settings->bShowWhitespace);
        bSave |= ImGui::Checkbox("Highlight occurrences", &Settings->bHighlightOccurrences);

        if (Tools != nullptr)
        {
            ImGui::Separator();
            if (ImGui::MenuItem(LE_ICON_COG " All Code Editor Settings"))
            {
                Tools->OpenSettings(CCodeEditorSettings::StaticClass());
            }
            if (ImGui::MenuItem(LE_ICON_KEYBOARD " Keyboard Shortcuts"))
            {
                Tools->OpenSettings(CCodeEditorShortcuts::StaticClass());
            }
        }

        if (bSave)
        {
            Global::GConfig->SaveSettings(CCodeEditorSettings::StaticClass());
        }
    }

    void DrawShortcutReference()
    {
        if (!ImGui::BeginTable("##CodeShortcuts", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
        {
            return;
        }

        const CCodeEditorShortcuts* Keys = GetDefault<CCodeEditorShortcuts>();
        FString Category;
        for (FProperty* Property : CCodeEditorShortcuts::StaticClass()->GetOwnProperties())
        {
            const FCStringView PropertyCategory = Property->GetMetadata("Category");
            if (Category != *PropertyCategory)
            {
                Category = *PropertyCategory;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextColored(EditorColors::SectionHeader(), "%s", *Category);
            }

            const SShortcut* Shortcut = Property->GetValuePtr<SShortcut>(Keys);
            FString Bound = Shortcut->Primary.IsValid() ? Shortcut->Primary.GetDisplayName() : FString();
            if (Shortcut->Alternate.IsValid())
            {
                Bound += (Bound.IsEmpty() ? FString() : FString(", ")) + Shortcut->Alternate.GetDisplayName();
            }

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(*Property->GetPropertyDisplayName());
            ImGui::TableNextColumn();
            if (Bound.IsEmpty())
            {
                ImGui::TextColored(EditorColors::TextMuted(), "Unbound");
            }
            else
            {
                ImGui::TextColored(EditorColors::Accent(), "%s", *Bound);
            }
        }
        ImGui::EndTable();
    }
}
