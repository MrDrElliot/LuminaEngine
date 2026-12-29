#include "ValueFields.h"

#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"

namespace Lumina::ValueFields
{
    namespace
    {
        // The gizmo's axis colors, and gray for a fourth component.
        constexpr ImVec4 kAxisColors[] =
        {
            ImVec4(0.72f, 0.27f, 0.30f, 1.0f),
            ImVec4(0.36f, 0.58f, 0.30f, 1.0f),
            ImVec4(0.24f, 0.44f, 0.78f, 1.0f),
            ImVec4(0.45f, 0.45f, 0.50f, 1.0f),
        };
        constexpr const char* kAxisNames[] = { "X", "Y", "Z", "W" };
    }

    EPropertyChangeOp ItemChangeOp()
    {
        if (ImGui::IsItemDeactivatedAfterEdit())
        {
            return EPropertyChangeOp::Finished;
        }
        if (ImGui::IsItemActivated())
        {
            return EPropertyChangeOp::Started;
        }
        return ImGui::IsItemEdited() ? EPropertyChangeOp::Updated : EPropertyChangeOp::None;
    }

    bool RowButton(const char* Icon, float Width)
    {
        const float Height = ImGui::GetFrameHeight();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));
        const bool bClicked = ImGuiX::FlatButton(Icon, ImVec2(Width, Height));
        ImGui::PopStyleVar();
        return bClicked;
    }

    void DrawRangeFill(double Fraction)
    {
        const ImVec2 Min = ImGui::GetItemRectMin();
        const ImVec2 Max = ImGui::GetItemRectMax();
        const float FillRight = Min.x + (Max.x - Min.x) * static_cast<float>(Math::Clamp(Fraction, 0.0, 1.0));

        // The whole field cut off at the value, so the fill keeps the field's rounded corners.
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        DrawList->PushClipRect(Min, ImVec2(FillRight, Max.y), true);
        DrawList->AddRectFilled(Min, Max, ImGui::GetColorU32(EditorColors::WithAlpha(EditorColors::Accent(), 0.22f)), ImGui::GetStyle().FrameRounding);
        DrawList->PopClipRect();
    }

    EPropertyChangeOp DrawAxisFields(const char* Id, TSpan<float> Values, const FAxisFields& Fields, bool& bTagClicked)
    {
        EPropertyChangeOp Result = EPropertyChangeOp::None;
        const int32 Count = Math::Min(static_cast<int32>(Values.Num()), static_cast<int32>(IM_ARRAYSIZE(kAxisNames)));
        const float Spacing = ImGui::GetStyle().ItemInnerSpacing.x;
        const float LineHeight = ImGui::GetFrameHeight();
        const float Available = ImGui::GetContentRegionAvail().x - Fields.TrailingWidth;
        const float Right = ImGui::GetCursorScreenPos().x + Available;
        const auto FieldWidthFor = [&](float TagWidth) { return (Available + Spacing) / Count - TagWidth - Spacing; };

        // The letters give way to a thin bar once they would crowd the numbers.
        const bool  bLetters   = FieldWidthFor(LineHeight) >= LineHeight * 2.5f;
        const float TagWidth   = bLetters ? LineHeight : Math::Max(3.0f, ImFloor(LineHeight * 0.18f));
        const float FieldWidth = Math::Max(FieldWidthFor(TagWidth), 1.0f);

        ImGui::PushID(Id);
        for (int32 Axis = 0; Axis < Count; ++Axis)
        {
            ImGui::PushID(Axis);
            if (Axis > 0)
            {
                ImGui::SameLine(0.0f, Spacing);
            }

            const float ResetTo = Fields.ResetTo != nullptr ? Fields.ResetTo[Axis] : 0.0f;
            ImGui::PushStyleColor(ImGuiCol_Button, kAxisColors[Axis]);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kAxisColors[Axis]);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, kAxisColors[Axis]);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
            if (ImGui::Button(bLetters ? kAxisNames[Axis] : "##Axis", ImVec2(TagWidth, LineHeight)))
            {
                Values[Axis] = ResetTo;
                bTagClicked = true;
            }
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip("Reset %s to %g", kAxisNames[Axis], ResetTo);
            }

            ImGui::SameLine(0.0f, 0.0f);
            // The last one takes what rounding left over, so every line ends at the same edge.
            ImGui::SetNextItemWidth(Axis + 1 < Count ? FieldWidth : Math::Max(Right - ImGui::GetCursorScreenPos().x, 1.0f));
            ImGuiX::DragScalarTrimmed("##V", ImGuiDataType_Float, &Values[Axis], Fields.Speed, Fields.Min, Fields.Max, Fields.Format);
            if (const EPropertyChangeOp Op = ItemChangeOp(); Op != EPropertyChangeOp::None)
            {
                Result = Op;
            }
            ImGui::PopID();
        }
        ImGui::PopID();
        return Result;
    }

    EPropertyChangeOp SettleTagClick(FPropertyEditSession& Session, bool bTagClicked, EPropertyChangeOp FieldOp)
    {
        const EPropertyChangeOp TagOp = Session.Advance(bTagClicked);
        return TagOp != EPropertyChangeOp::None ? TagOp : FieldOp;
    }

    FVector3& FEulerAngles::Track(const FQuat& Rotation)
    {
        if (!Math::IsSameRotation(Rotation, Source))
        {
            Degrees = Math::Degrees(Math::EulerAngles(Rotation));
            Source = Rotation;
        }
        return Degrees;
    }

    FQuat FEulerAngles::Apply()
    {
        Source = FQuat(Math::Radians(Degrees));
        return Source;
    }
}
