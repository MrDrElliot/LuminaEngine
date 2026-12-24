#include "DialogWidgets.h"

#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"

namespace Lumina::DialogWidgets
{
    void Title(const char* Text, const ImVec4& Color)
    {
        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::MediumBold);
        ImGui::TextColored(Color, "%s", Text);
        ImGuiX::Font::PopFont();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }

    void SectionHeader(const char* Label)
    {
        ImGui::Spacing();
        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::TinyBold);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4.0f);
        ImGui::TextColored(EditorColors::SectionHeader(), "%s", Label);
        ImGuiX::Font::PopFont();
        ImGui::Spacing();
    }

    void DimText(const char* Text)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
        ImGui::TextWrapped("%s", Text);
        ImGui::PopStyleColor();
    }

    void AlignToBottom(float RowHeight)
    {
        const float Remaining = ImGui::GetContentRegionAvail().y - RowHeight;
        if (Remaining > 0.0f)
        {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + Remaining);
        }
    }

    float ConfirmRowHeight()
    {
        return 34.0f * ImGuiX::GetUIScale();
    }

    EConfirm ConfirmRow(const char* ActionLabel, ImGuiX::EButtonTone Tone)
    {
        AlignToBottom(ConfirmRowHeight());

        const float Gap = ImGui::GetStyle().ItemSpacing.x;
        const ImVec2 Size((ImGui::GetContentRegionAvail().x - Gap) * 0.5f, ConfirmRowHeight());

        const bool bCancel = ImGui::Button("Cancel", Size);
        ImGui::SameLine(0.0f, Gap);
        const bool bConfirm = ImGuiX::ToneButton(ActionLabel, Tone, Size);
        return bConfirm ? EConfirm::Confirm : bCancel ? EConfirm::Cancel : EConfirm::None;
    }

    ESaveChoice SaveChoiceRow(const char* SaveLabel, bool bCanSave)
    {
        constexpr const char* DiscardLabel = "Don't Save";
        constexpr const char* CancelLabel  = "Cancel";
        constexpr float MinButtonWidth = 96.0f;

        const float Gap          = ImGui::GetStyle().ItemSpacing.x;
        const float SaveWidth    = ImGuiX::ButtonWidth(SaveLabel, MinButtonWidth);
        const float DiscardWidth = ImGuiX::ButtonWidth(DiscardLabel, MinButtonWidth);
        const float CancelWidth  = ImGuiX::ButtonWidth(CancelLabel, MinButtonWidth);
        ImGuiX::AlignRight(SaveWidth + DiscardWidth + CancelWidth + Gap * 2.0f);

        ESaveChoice Choice = ESaveChoice::None;

        ImGui::BeginDisabled(!bCanSave);
        if (ImGuiX::ToneButton(SaveLabel, ImGuiX::EButtonTone::Primary, ImVec2(SaveWidth, 0.0f)) || (bCanSave && ImGui::IsKeyPressed(ImGuiKey_Enter, false)))
        {
            Choice = ESaveChoice::Save;
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, Gap);
        if (ImGuiX::ToneButton(DiscardLabel, ImGuiX::EButtonTone::Danger, ImVec2(DiscardWidth, 0.0f)))
        {
            Choice = ESaveChoice::Discard;
        }

        ImGui::SameLine(0.0f, Gap);
        if (ImGui::Button(CancelLabel, ImVec2(CancelWidth, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            Choice = ESaveChoice::Cancel;
        }
        return Choice;
    }
}
