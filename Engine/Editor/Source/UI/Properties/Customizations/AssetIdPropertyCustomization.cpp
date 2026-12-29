#include "AssetIdPropertyCustomization.h"
#include "UI/Properties/Customizations/AssetPickerFilter.h"

#include "LuminaEditor.h"
#include "Assets/AssetManager/AssetManager.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/EditorUI.h"

namespace Lumina
{
    namespace
    {
        // The id an asset has, or an invalid one when its class is in no group or not the one the field wants.
        SAssetId IdOf(const FAssetDataPtr& Data, FName RequiredGroup)
        {
            if (Data == nullptr)
            {
                return {};
            }
            const FName Group = FAssetManager::Get().GetGroupOfClass(Data->AssetClass);
            if (Group.IsNone() || (!RequiredGroup.IsNone() && Group != RequiredGroup))
            {
                return {};
            }
            return SAssetId{ Group, Data->AssetName };
        }

        FString Describe(const SAssetId& Id)
        {
            return FString(*Id.Group) + ":" + *Id.Name;
        }
    }

    TSharedPtr<FAssetIdPropertyCustomization> FAssetIdPropertyCustomization::MakeInstance()
    {
        return MakeShared<FAssetIdPropertyCustomization>();
    }

    EPropertyChangeOp FAssetIdPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        SAssetId* Id = static_cast<SAssetId*>(Property->GetValuePtr());
        if (Id == nullptr)
        {
            return EPropertyChangeOp::None;
        }

        FAssetManager& Manager = FAssetManager::Get();
        const FName RequiredGroup = Property->Property != nullptr && Property->Property->HasMetadata("Group")
            ? FName(Property->Property->GetMetadata("Group")) : FName();

        const bool        bHasId   = Id->IsValid();
        const FGuid       Resolved = bHasId ? Manager.Resolve(*Id) : FGuid();
        const FAssetDataPtr Data     = Resolved.IsValid() ? FAssetRegistry::Get().GetAssetByGUID(Resolved) : nullptr;
        const bool        bMissing = bHasId && Data == nullptr;

        bool bWasChanged = false;
        auto Assign = [&](const SAssetId& NewId)
        {
            PendingMutation = [Id, NewId] { *Id = NewId; };
            bWasChanged = true;
        };

        FEditorUI* EditorUI = FEditorUI::Get();

        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);
        ImGui::PushID(this);
        ImGui::BeginGroup();

        const bool bOpen = AssetPickerFilter::BeginSlotCombo(bHasId ? Describe(*Id) : FString(), AssetPickerFilter::IsSlotRequired(Property->Property), bMissing,
            ImGuiComboFlags_HeightLarge);

        // A grouped asset dragged from the content browser fills the slot without loading anything.
        if (ImGui::BeginDragDropTarget())
        {
            if (const DragDrop::FPayload* Payload = DragDrop::PeekPayload(); Payload != nullptr && Payload->Kind == DragDrop::EPayloadKind::Asset)
            {
                const SAssetId Dropped = IdOf(FAssetRegistry::Get().GetAssetByPath(FStringView(*Payload->AssetPath, Payload->AssetPath.Len())), RequiredGroup);
                if (Dropped.IsValid() && ImGui::AcceptDragDropPayload(DragDrop::GImGuiPayloadType) != nullptr)
                {
                    Assign(Dropped);
                }
            }
            ImGui::EndDragDropTarget();
        }

        if (!bOpen)
        {
            const FString Tip = bMissing         ? FString("Nothing in group ") + *Id->Group + " is named " + *Id->Name
                              : Data != nullptr  ? FString(*Data->Path)
                              : RequiredGroup.IsNone() ? FString("No asset. Pick one, or drop a grouped asset here.")
                              :                  FString("No asset. Pick a ") + *RequiredGroup + ", or drop one here.";
            ImGuiX::TextTooltip("{}", Tip);
        }
        else
        {
            if (ImGui::IsWindowAppearing())
            {
                ImGui::SetKeyboardFocusHere();

                CachedGroups.Reset();
                if (RequiredGroup.IsNone())
                {
                    Manager.GetGroups(CachedGroups);
                    Algo::Sort(CachedGroups, [](const FName& A, const FName& B) { return strcmp(*A, *B) < 0; });
                }
                else
                {
                    CachedGroups.Add(RequiredGroup);
                }

                CachedGroupMembers.Reset();
                CachedGroupMembers.SetNum(CachedGroups.Num());
                for (int32 Index = 0; Index < CachedGroups.Num(); ++Index)
                {
                    TVector<SAssetId>& Members = CachedGroupMembers[Index];
                    Manager.GetGroup(CachedGroups[Index], Members);
                    Algo::Sort(Members, [](const SAssetId& A, const SAssetId& B) { return strcmp(*A.Name, *B.Name) < 0; });
                }
            }
            SearchFilter.Draw("##Search", -1.0f);

            if (ImGui::Selectable(LE_ICON_CLOSE " None", !bHasId))
            {
                Assign({});
            }

            uint32 Shown = 0;
            for (int32 Index = 0; Index < CachedGroups.Num(); ++Index)
            {
                const FName& Group = CachedGroups[Index];
                const TVector<SAssetId>& Members = CachedGroupMembers[Index];

                bool bHeader = false;
                for (const SAssetId& Member : Members)
                {
                    const FString Label = Describe(Member);
                    if (!ImGuiX::PassSearchFilter(SearchFilter, *Label))
                    {
                        continue;
                    }
                    if (!bHeader)
                    {
                        ImGui::SeparatorText(*Group);
                        bHeader = true;
                    }

                    ImGui::PushID(*Label);
                    const FString Item = FString(LE_ICON_TAG_OUTLINE " ") + *Member.Name;
                    if (ImGui::Selectable(*Item, Member == *Id))
                    {
                        Assign(Member);
                    }
                    ImGui::PopID();
                    ++Shown;
                }
            }

            if (Shown == 0)
            {
                ImGui::TextDisabled("%s", CachedGroups.IsEmpty() ? "No asset class declares REFLECT(Group = ...)." : "Nothing matches.");
            }
            ImGui::EndCombo();
        }

        const SAssetId Selected = IdOf(EditorUI != nullptr ? EditorUI->GetContentBrowserSelectedAsset() : nullptr, RequiredGroup);
        const FStringView AssetPath = Data != nullptr ? FStringView(*Data->Path, Data->Path.Len()) : FStringView();
        switch (AssetPickerFilter::DrawSlotActions(Selected.IsValid(), "Select a grouped asset in the Content Browser to use it here.", AssetPath, bHasId))
        {
        case AssetPickerFilter::ESlotAction::UseSelected: Assign(Selected); break;
        case AssetPickerFilter::ESlotAction::Clear:       Assign({});       break;
        case AssetPickerFilter::ESlotAction::None:        break;
        }

        ImGui::EndGroup();
        ImGui::PopID();
        ImGui::PopItemWidth();

        return EditSession.Advance(bWasChanged);
    }

    void FAssetIdPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        if (PendingMutation)
        {
            PendingMutation();
            PendingMutation = nullptr;
        }
    }
}
