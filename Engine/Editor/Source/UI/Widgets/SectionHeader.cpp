#include "SectionHeader.h"

#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina::EditorWidgets
{
    bool SectionHeader(const char* Label, ImGuiTreeNodeFlags Flags)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 6.0f));
        ImGui::PushStyleColor(ImGuiCol_Header, EditorColors::ComponentHeader());
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorColors::Lighten(EditorColors::ComponentHeader(), 0.05f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, EditorColors::Lighten(EditorColors::ComponentHeader(), 0.08f));
        const bool bOpen = ImGui::CollapsingHeader(Label, Flags | ImGuiTreeNodeFlags_AllowOverlap);
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
        return bOpen;
    }

    ESectionAction SectionActions(const ImVec2& BarMin, const ImVec2& BarMax, const char* RemoveTooltip)
    {
        ESectionAction Result = ESectionAction::None;
        const ImVec2 Size(ImGui::GetFrameHeight() * 1.25f, 0.0f);
        const auto Button = [&Size](const char* Icon, const ImVec4& Tint, const char* Tooltip)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorColors::WithAlpha(Tint, 0.16f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorColors::WithAlpha(Tint, 0.26f));
            ImGui::PushStyleColor(ImGuiCol_Text, Tint);
            const bool bClicked = ImGui::Button(Icon, Size);
            ImGui::PopStyleColor(4);
            ImGuiX::TextTooltip("{}", Tooltip);
            return bClicked;
        };

        ImGui::SameLine();
        const float Right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        const bool bHovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(BarMin, BarMax);
        if (RemoveTooltip != nullptr && bHovered)
        {
            ImGui::SetCursorPosX(Right - Size.x * 2.0f - ImGui::GetStyle().ItemSpacing.x);
            if (Button(LE_ICON_CLOSE_CIRCLE "##RemoveSection", EditorColors::Danger(), RemoveTooltip))
            {
                Result = ESectionAction::Remove;
            }
            ImGui::SameLine();
        }
        ImGui::SetCursorPosX(Right - Size.x);
        if (Button(LE_ICON_DOTS_VERTICAL "##SectionOptions", EditorColors::TextPrimary(), "Options"))
        {
            Result = ESectionAction::Options;
        }
        return Result;
    }
}
