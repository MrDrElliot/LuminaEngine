#include "CoreTypeCustomization.h"
#include "imgui.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    EPropertyChangeOp FEnumPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        FEnumProperty* EnumProperty = static_cast<FEnumProperty*>(Property->Property);
        bool bWasChanged = false;
        bool bIsBitmask = EnumProperty->GetEnum()->IsBitmaskEnum();
    
        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);
    
        if (bIsBitmask)
        {
            int64 EnumCount = (int64)EnumProperty->GetEnum()->Names.Num();
            FFixedString PreviewString = EnumProperty->GetEnum()->GetValueOrBitFieldAsString(CachedValue);
    
            if (PreviewString.IsEmpty())
            {
                PreviewString = "None";
            }

            if (ImGui::BeginCombo("##", *PreviewString, ImGuiComboFlags_HeightLarge))
            {
                bool bNoneSelected = (CachedValue == 0);
                if (ImGui::Selectable("None", bNoneSelected))
                {
                    CachedValue = 0;
                    bWasChanged = true;
                }
                if (bNoneSelected)
                {
                    ImGui::SetItemDefaultFocus();
                }

                ImGui::Separator();
    
                for (int64 i = 0; i < EnumCount; ++i)
                {
                    int64 BitValue = static_cast<int64>(EnumProperty->GetEnum()->GetValueAtIndex(i));
                    if (BitValue == 0)
                    {
                        continue;
                    }

                    const char* Label = *EnumProperty->GetEnum()->GetNameAtIndex(i);
                    bool bIsSet = (CachedValue & BitValue) != 0;
    
                    if (ImGui::Checkbox(Label, &bIsSet))
                    {
                        if (bIsSet)
                        {
                            CachedValue |= BitValue;
                        }
                        else
                        {
                            CachedValue &= ~BitValue;
                        }

                        bWasChanged = true;
                    }
                }
                ImGui::EndCombo();
            }
            
            
        }
        else
        {
            CEnum* Enum = EnumProperty->GetEnum();
            const int64 EnumCount = Enum->Names.Num();

            // Map the stored value to its row; values need not be contiguous with indices.
            int32 CurrentIndex = Constants::kIndexNone;
            for (int64 i = 0; i < EnumCount; ++i)
            {
                if ((int64)Enum->GetValueAtIndex(i) == CachedValue)
                {
                    CurrentIndex = (int32)i;
                    break;
                }
            }

            // Past six values the segments get too narrow to read, so a Segmented enum that grows falls back to the dropdown.
            constexpr int64 MaxSegments = 6;
            if (Property->Property->HasEditorFlag(EPropertyEditorFlags::Segmented) && EnumCount >= 1 && EnumCount <= MaxSegments)
            {
                FName Names[MaxSegments];
                const char* Labels[MaxSegments];
                for (int64 i = 0; i < EnumCount; ++i)
                {
                    Names[i] = Enum->GetNameAtIndex(i);
                    Labels[i] = *Names[i];
                }

                int32 Picked = CurrentIndex;
                if (ImGuiX::SegmentedControl("##enum", &Picked, Labels, (int32)EnumCount, ImGui::GetContentRegionAvail().x))
                {
                    CachedValue = (int64)Enum->GetValueAtIndex(Picked);
                    bWasChanged = true;
                }

                ImGui::PopItemWidth();
                return EditSession.Advance(bWasChanged, false);
            }

            const FFixedString Preview = *Enum->GetNameAtValue(CachedValue);
            const int32 Picked = ImGuiX::SearchableCombo("##enum", *Preview, (int32)EnumCount, CurrentIndex, [Enum](int32 Index)
            {
                return FFixedString(*Enum->GetNameAtIndex(Index));
            }, LE_ICON_RHOMBUS_OUTLINE);

            if (Picked != Constants::kIndexNone && Picked != CurrentIndex)
            {
                CachedValue = (int64)Enum->GetValueAtIndex(Picked);
                bWasChanged = true;
            }
        }
    
        ImGui::PopItemWidth();

        // A pick is atomic, so the session it opens closes on the next frame.
        return EditSession.Advance(bWasChanged, false);
    }

    void FEnumPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        FEnumProperty* EnumProperty = static_cast<FEnumProperty*>(Property->Property);
        EnumProperty->GetInnerProperty()->SetIntPropertyValue(Property->GetValuePtr(), CachedValue);
    }

    void FEnumPropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        FEnumProperty* EnumProperty = static_cast<FEnumProperty*>(Property->Property);
        CachedValue = EnumProperty->GetInnerProperty()->GetSignedIntPropertyValue(Property->GetValuePtr());
    }
}
