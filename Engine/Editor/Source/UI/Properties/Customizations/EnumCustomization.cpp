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
        CEnum* Enum = EnumProperty->GetEnum();
    
        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);
    
        if (Enum->IsBitmaskEnum())
        {
            // The first row clears them all, so a value that names no bit is not listed itself.
            TVector<int32> Flags;
            if (ImGuiX::IsSearchableComboOpen("##enum"))
            {
                Flags.Add(Constants::kIndexNone);
                for (int32 Index = 0; Index < Enum->Names.Num(); ++Index)
                {
                    if (Enum->GetValueAtIndex(Index) != 0)
                    {
                        Flags.Add(Index);
                    }
                }
            }
            const auto BitsOf = [&](int32 Row) { return Row == 0 ? 0 : (int64)Enum->GetValueAtIndex(Flags[Row]); };
            const auto IsOn = [&](int32 Row) { return Row == 0 ? CachedValue == 0 : (CachedValue & BitsOf(Row)) == BitsOf(Row); };

            const FFixedString Preview = Enum->GetValueOrBitFieldAsString(CachedValue);
            const int32 Toggled = ImGuiX::SearchableCheckCombo("##enum", Preview.IsEmpty() ? "None" : *Preview, Flags.Num(),
                [&](int32 Row) { return FFixedString(Row == 0 ? "None" : *Enum->GetNameAtIndex(Flags[Row])); }, IsOn);
            if (Toggled != Constants::kIndexNone)
            {
                const int64 Bits = BitsOf(Toggled);
                const int64 NewValue = Toggled == 0 ? 0 : IsOn(Toggled) ? CachedValue & ~Bits : CachedValue | Bits;
                bWasChanged = NewValue != CachedValue;
                CachedValue = NewValue;
            }
        }
        else
        {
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
            int32 Picked = CurrentIndex;
            if (Property->Property->HasEditorFlag(EPropertyEditorFlags::Segmented) && EnumCount >= 1 && EnumCount <= MaxSegments)
            {
                FName Names[MaxSegments];
                const char* Labels[MaxSegments];
                for (int64 i = 0; i < EnumCount; ++i)
                {
                    Names[i] = Enum->GetNameAtIndex(i);
                    Labels[i] = *Names[i];
                }
                ImGuiX::SegmentedControl("##enum", &Picked, Labels, (int32)EnumCount, ImGui::GetContentRegionAvail().x);
            }
            else
            {
                const FFixedString Preview = *Enum->GetNameAtValue(CachedValue);
                Picked = ImGuiX::SearchableCombo("##enum", *Preview, (int32)EnumCount, CurrentIndex, [Enum](int32 Index)
                {
                    return FFixedString(*Enum->GetNameAtIndex(Index));
                }, LE_ICON_RHOMBUS_OUTLINE);
            }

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
