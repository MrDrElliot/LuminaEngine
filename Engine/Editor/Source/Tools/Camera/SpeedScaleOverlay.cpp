#include "SpeedScaleOverlay.h"

#include "EditorCamera.h"
#include "Tools/Gizmo/ViewGizmo.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/ViewportPanel.h"

namespace Lumina
{
    void FSpeedScaleOverlay::Draw(const FEditorCamera& Camera, const FViewportPanel& Panel)
    {
        constexpr double HoldSeconds    = 1.5;
        constexpr float  FadeInSeconds  = 0.1f;
        constexpr float  FadeOutSeconds = 1.0f;

        // Watching the value rather than the wheel code catches every way the scale can change.
        const double Now = ImGui::GetTime();
        if (LastSeenScale >= 0.0f && Camera.SpeedScale != LastSeenScale)
        {
            LastChangeTime = Now;
        }
        LastSeenScale = Camera.SpeedScale;

        // Stepped from the current alpha, so a change mid-fade climbs back from there instead of popping.
        const float Step = ImGui::GetIO().DeltaTime / (Now - LastChangeTime < HoldSeconds ? FadeInSeconds : -FadeOutSeconds);
        Alpha = Math::Clamp(Alpha + Step, 0.0f, 1.0f);
        if (Alpha <= 0.0f)
        {
            return;
        }

        const float UIScale   = ImGuiX::GetUIScale();
        const float Gap       = 8.0f * UIScale;
        const ImVec2 Size(88.0f * UIScale, ImGui::GetTextLineHeight());

        // Centered, but nudged right of a toolbar wide enough to reach the middle, and in its row or where that would be.
        float Left = Panel.Min.x + (Panel.Size.x - Size.x) * 0.5f;
        float CenterY = Panel.Min.y + 28.0f * UIScale;
        if (Panel.HasToolbar())
        {
            Left    = Math::Max(Left, Panel.ToolbarMax.x + Gap);
            CenterY = (Panel.ToolbarMin.y + Panel.ToolbarMax.y) * 0.5f;
        }

        // Too narrow to fit beside the toolbar and clear of the view gizmo in the top-right.
        const float GizmoLeft = Panel.Min.x + Panel.Size.x - FViewGizmo::GetSize().x - 2.0f * FViewGizmo::kMargin * UIScale;
        if (Left + Size.x > GizmoLeft - Gap || CenterY + Size.y * 0.5f > Panel.Min.y + Panel.Size.y)
        {
            return;
        }

        const ImVec2 RowMin(Left, CenterY - Size.y * 0.5f);
        const ImVec2 RowMax = RowMin + Size;
        const ImVec2 IconMax(RowMin.x + Size.y, RowMax.y);
        const float  BarHeight = Size.y * 0.5f;
        const ImVec2 BarMin(IconMax.x + 4.0f * UIScale, CenterY - BarHeight * 0.5f);
        const ImVec2 BarMax(RowMax.x, BarMin.y + BarHeight);

        // Log scaled, since each wheel notch grows the scale faster the higher it is; linear, the default 1.0 would read as empty.
        const float Scale = Math::Clamp(Camera.SpeedScale, FEditorCamera::kMinSpeedScale, FEditorCamera::kMaxSpeedScale);
        const float Fraction = std::log(Scale / FEditorCamera::kMinSpeedScale) / std::log(FEditorCamera::kMaxSpeedScale / FEditorCamera::kMinSpeedScale);

        constexpr float Rounding = 3.0f;
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        DrawList->AddText(ImGuiX::CenteredIconPos(LE_ICON_SPLEDOMETER, RowMin, IconMax), EditorColors::ScaleAlpha(FViewGizmo::kIconColor, Alpha), LE_ICON_SPLEDOMETER);
        DrawList->AddRectFilled(BarMin, BarMax, EditorColors::ScaleAlpha(IM_COL32(255, 255, 255, 18), Alpha), Rounding);
        if (Fraction > 0.0f)
        {
            DrawList->AddRectFilled(BarMin, ImVec2(BarMin.x + (BarMax.x - BarMin.x) * Fraction, BarMax.y),
                EditorColors::ScaleAlpha(IM_COL32(110, 170, 240, 200), Alpha), Rounding);
        }

        if (Alpha > 0.5f && Panel.bHovered && ImGui::IsMouseHoveringRect(RowMin, RowMax, false))
        {
            ImGui::SetTooltip("Speed scale (controlled by mousewheel during RMB)");
        }
    }
}
