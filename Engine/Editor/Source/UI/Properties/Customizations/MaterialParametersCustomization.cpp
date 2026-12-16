#include "MaterialParametersCustomization.h"

#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "imgui.h"

namespace Lumina
{
    namespace
    {
        bool Declares(CMaterialInterface* Material, const FName& Name)
        {
            const CMaterial* Root = Material != nullptr ? Material->GetMaterial() : nullptr;
            return Root != nullptr && Root->FindParameter(Name) != nullptr;
        }
    }

    TSharedPtr<FMaterialParametersCustomization> FMaterialParametersCustomization::MakeInstance()
    {
        return MakeShared<FMaterialParametersCustomization>();
    }

    TVector<CMaterialInterface*> FMaterialParametersCustomization::GatherSlotMaterials(const FPropertyHandle& Property)
    {
        TVector<CMaterialInterface*> Slots;
        const CStruct* Owner = Property.ContainerStruct != nullptr ? Property.ContainerStruct
                             : Property.Property != nullptr ? Property.Property->GetOwnerStruct() : nullptr;
        if (Owner == nullptr || Property.ContainerPtr == nullptr || Property.OwnerArray != nullptr || Property.OwnerMap != nullptr)
        {
            return Slots;
        }

        const FFunction* Count = Owner->FindFunction("GetNumMaterialSlots");
        const FFunction* Get   = Owner->FindFunction("GetMaterialForSlot");
        const bool bFits = Count != nullptr && Get != nullptr && Count->GetArguments().IsEmpty() && Get->GetArguments().Num() == 1
            && Count->GetReturnParam() != nullptr && Get->GetReturnParam() != nullptr
            && Get->GetReturnParam()->GetType() == EPropertyTypeFlags::Object;
        if (!bFits)
        {
            return Slots;
        }

        FFunctionFrame CountFrame(*Count);
        CountFrame.Invoke(Property.ContainerPtr);
        const uint32 NumSlots = CountFrame.Return<uint32>();

        Slots.Reserve(NumSlots);
        for (uint32 Slot = 0; Slot < NumSlots; ++Slot)
        {
            FFunctionFrame Frame(*Get);
            Frame.At<uint32>(0) = Slot;
            Frame.Invoke(Property.ContainerPtr);
            Slots.Add(Cast<CMaterialInterface>(Frame.Return<TStrongObjectPtr<CObject>>().Get()));
        }
        return Slots;
    }

    EPropertyChangeOp FMaterialParametersCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        const TVector<CMaterialInterface*> Slots = GatherSlotMaterials(*Property);

        bool bDirty  = false;
        bool bActive = false;

        // One table edits one slot's entries. A component with a single slot edits every-slot entries, so a later second slot inherits them.
        auto DrawSlot = [&](const char* TableId, CMaterialInterface* Base, int32 Slot)
        {
            auto Find = [&](const FName& Name) -> FMaterialParameterRows::FFound
            {
                if (const SMaterialSlotParameter* Own = Value.Find(Name, Slot))
                {
                    return { &Own->Parameter, nullptr };
                }
                if (const SMaterialSlotParameter* Shared = Slot >= 0 ? Value.Find(Name, -1) : nullptr)
                {
                    return { &Shared->Parameter, "Set for every slot, editing it here sets it for this slot alone" };
                }
                return {};
            };

            auto Write = [&](const SMaterialParameter& Param, const SMaterialParameterOverride& Edited)
            {
                const int32 Target = Slot < 0 && Value.Find(Param.ParameterName, 0) != nullptr ? 0 : Slot;
                if (SMaterialSlotParameter* Entry = Value.Find(Param.ParameterName, Target))
                {
                    Entry->Parameter = Edited;
                }
                else
                {
                    SMaterialSlotParameter& Added = Value.Entries.EmplaceGetRef();
                    Added.Slot      = Target;
                    Added.Parameter = Edited;
                }
                bDirty = true;
            };

            bActive |= Rows.Draw(TableId, Base, Find, Write, Args.bReadOnly);
        };

        if (Slots.IsEmpty())
        {
            ImGui::TextDisabled("No material slots");
        }
        else if (Slots.Num() == 1)
        {
            DrawSlot("##Slot", Slots[0], -1);
        }
        else
        {
            for (int32 Slot = 0; Slot < Slots.Num(); ++Slot)
            {
                ImGui::PushID(Slot);
                CMaterialInterface* Material = Slots[Slot];
                const ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
                if (ImGui::TreeNodeEx("##SlotHeader", Flags, "Slot %d  %s", Slot, Material != nullptr ? *Material->GetName() : "None"))
                {
                    DrawSlot("##Slot", Material, Slot);
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        }

        bDirty |= DrawUnused(Slots);

        return Session.Advance(bDirty, bActive);
    }

    bool FMaterialParametersCustomization::DrawUnused(TSpan<CMaterialInterface* const> Slots)
    {
        auto IsUsed = [&](const SMaterialSlotParameter& Entry)
        {
            if (Entry.Slot >= 0)
            {
                return Entry.Slot < Slots.Num() && Declares(Slots[Entry.Slot], Entry.Parameter.ParameterName);
            }
            for (CMaterialInterface* Material : Slots)
            {
                if (Declares(Material, Entry.Parameter.ParameterName))
                {
                    return true;
                }
            }
            return false;
        };

        int32 Removed = -1;
        bool  bAny   = false;
        for (int32 i = 0; i < Value.Entries.Num(); ++i)
        {
            const SMaterialSlotParameter& Entry = Value.Entries[i];
            if (IsUsed(Entry))
            {
                continue;
            }
            if (!bAny)
            {
                ImGui::Spacing();
                ImGui::TextDisabled(LE_ICON_ALERT " Not declared by the material they reach");
                bAny = true;
            }

            ImGui::PushID(i);
            if (ImGui::SmallButton(LE_ICON_CLOSE))
            {
                Removed = i;
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Remove this value");
            }
            ImGui::SameLine();
            if (Entry.Slot < 0)
            {
                ImGui::TextDisabled("%s, every slot", *Entry.Parameter.ParameterName);
            }
            else
            {
                ImGui::TextDisabled("%s, slot %d", *Entry.Parameter.ParameterName, Entry.Slot);
            }
            ImGui::PopID();
        }

        if (Removed < 0)
        {
            return false;
        }
        Value.Entries.RemoveAt(Removed);
        return true;
    }

    void FMaterialParametersCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->SetValue(Value);
    }

    void FMaterialParametersCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->GetValue(&Value);
    }
}
