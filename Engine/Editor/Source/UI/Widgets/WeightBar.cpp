#include "EditorPCH.h"
#include "WeightBar.h"

#include "Core/Math/Math.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "imgui_internal.h"

namespace Lumina::EditorWidgets
{
    bool WeightBar(const char* Id, float& Weight, ImU32 Fill, const char* Name, ImU32 NameColor)
    {
        const ImVec2 Min = ImGui::GetCursorScreenPos();
        const ImVec2 Max(Min.x + ImGui::CalcItemWidth(), Min.y + ImGui::GetFrameHeight());
        const float  Rounding = ImGui::GetStyle().FrameRounding;
        const float  Reach    = Math::Saturate(Math::Abs(Weight)) * (Max.x - Min.x);

        ImDrawList* Draw = ImGui::GetWindowDrawList();
        Draw->AddRectFilled(Min, Max, ImGui::GetColorU32(ImGuiCol_FrameBg), Rounding);
        if (Reach > 0.0f)
        {
            Draw->AddRectFilled(Min, ImVec2(Min.x + Reach, Max.y), Weight < 0.0f ? EditorColors::U32(EditorColors::WithAlpha(EditorColors::Warning(), 0.55f)) : Fill, Rounding);
        }

        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32_BLACK_TRANS);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(255, 255, 255, 14));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(255, 255, 255, 22));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, IM_COL32_BLACK_TRANS);
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32_BLACK_TRANS);
        // The weight moves out of the name's way, and typing shows no name to be in the way of.
        const bool bNamed   = Name != nullptr && !ImGui::TempInputIsActive(ImGui::GetID(Id));
        const bool bChanged = ImGui::SliderFloat(Id, &Weight, 0.0f, 1.0f, bNamed ? "" : "%.2f");
        ImGui::PopStyleColor(5);
        if (bNamed)
        {
            char Value[16];
            ImFormatString(Value, IM_ARRAYSIZE(Value), "%.2f", Weight);
            const ImVec2 Padding = ImGui::GetStyle().FramePadding;
            const float  ValueX  = Max.x - Padding.x - ImGui::CalcTextSize(Value).x;
            Draw->AddText(ImVec2(ValueX, Min.y + Padding.y), ImGui::GetColorU32(ImGuiCol_Text, Weight != 0.0f ? 1.0f : 0.5f), Value);
            Draw->PushClipRect(Min, ImVec2(ValueX - Padding.x, Max.y), true);
            Draw->AddText(ImVec2(Min.x + Padding.x, Min.y + Padding.y), NameColor != 0 ? NameColor : ImGui::GetColorU32(ImGuiCol_Text), Name);
            Draw->PopClipRect();
        }
        if (bChanged)
        {
            Weight = Math::Clamp(Weight, -1.0f, 1.0f);
        }
        return bChanged;
    }
}
