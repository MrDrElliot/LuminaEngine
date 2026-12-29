#include "MorphWeightsCustomization.h"

#include "Containers/Algorithm.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Widgets/WeightBar.h"
#include "imgui.h"

namespace Lumina
{
    TSharedPtr<FMorphWeightsCustomization> FMorphWeightsCustomization::MakeInstance()
    {
        return MakeShared<FMorphWeightsCustomization>();
    }

    TVector<FName> FMorphWeightsCustomization::GatherTargetNames(const FPropertyHandle& Property)
    {
        const CStruct*   Owner = Property.ContainerStruct;
        const FFunction* Names = Owner != nullptr && Property.ContainerPtr != nullptr ? Owner->FindFunction("GetMorphTargetNames") : nullptr;
        const bool bFits = Names != nullptr && Names->GetArguments().IsEmpty() && Names->GetReturnParam() != nullptr
            && Names->GetReturnParam()->GetType() == EPropertyTypeFlags::Vector;
        if (!bFits)
        {
            return {};
        }
        FFunctionFrame Frame(*Names);
        Frame.Invoke(Property.ContainerPtr);
        return Frame.Return<TVector<FName>>();
    }

    EPropertyChangeOp FMorphWeightsCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        constexpr int32 kSearchFrom = 10;
        constexpr float kVisibleRows = 14.5f;

        // Weights of shapes the mesh has not got are listed after its own, so a rename or another mesh never hides them.
        TVector<FName> Names    = GatherTargetNames(*Property);
        const int32    NumKnown = Names.Num();
        for (const SMorphTargetWeight& Entry : Value.Entries)
        {
            if (!Algo::Contains(Names, Entry.Target))
            {
                Names.Add(Entry.Target);
            }
        }
        if (Names.IsEmpty())
        {
            ImGui::TextDisabled("The mesh has no blend shapes");
            return EPropertyChangeOp::None;
        }

        bool bDirty  = false;
        bool bActive = false;
        ImGui::BeginDisabled(Args.bReadOnly);
        if (Names.Num() >= kSearchFrom)
        {
            ImGuiX::SearchBar("##Search", Search, "Search shapes", ImGui::GetContentRegionAvail().x);
        }

        const float  RowHeight = ImGui::GetFrameHeightWithSpacing();
        const ImVec2 Size(0.0f, static_cast<float>(Names.Num()) > kVisibleRows ? RowHeight * kVisibleRows : 0.0f);
        if (ImGui::BeginTable("##Weights", 2, Size.y > 0.0f ? ImGuiTableFlags_ScrollY : ImGuiTableFlags_None, Size))
        {
            ImGui::TableSetupColumn("Weight", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Reset", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
            for (int32 i = 0; i < Names.Num(); ++i)
            {
                const FString Label = Names[i].ToString();
                if (!ImGuiX::PassSearchFilter(Search, Label))
                {
                    continue;
                }

                ImGui::PushID(i);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const bool bKnown = i < NumKnown;
                const SMorphTargetWeight* Held = Value.Find(Names[i]);
                float Weight = Held != nullptr ? Held->Weight : 0.0f;
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (EditorWidgets::WeightBar("##Weight", Weight, EditorColors::U32(EditorColors::WithAlpha(EditorColors::Accent(), 0.6f)), *Label, bKnown ? 0u : EditorColors::U32(EditorColors::Warning())))
                {
                    Value.Set(Names[i], Weight);
                    bDirty = true;
                }
                bActive |= ImGui::IsItemActive();
                if (!bKnown)
                {
                    ImGui::SetItemTooltip("The mesh has no blend shape of this name");
                }

                ImGui::TableNextColumn();
                if (Held != nullptr)
                {
                    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
                    if (ImGui::Button(LE_ICON_RESTORE, ImVec2(-FLT_MIN, 0.0f)))
                    {
                        Value.Remove(Names[i]);
                        bDirty = true;
                    }
                    ImGui::PopStyleColor();
                    ImGui::SetItemTooltip("Let the animation drive this shape again");
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::EndDisabled();
        return Session.Advance(bDirty, bActive);
    }

    void FMorphWeightsCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->SetValue(Value);
    }

    void FMorphWeightsCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->GetValue(&Value);
    }
}
