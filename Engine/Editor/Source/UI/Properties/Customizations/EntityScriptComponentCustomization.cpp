#include "EntityScriptComponentCustomization.h"
#include "UI/Widgets/SectionHeader.h"
#include "UI/Properties/Customizations/AssetPickerFilter.h"

#include "imgui.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectIterator.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptableObject.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "UI/Properties/PropertyEditContexts.h"
#include "UI/Properties/PropertyTable.h"
#include "Session/SessionOps.h"
#include "UI/Tools/EditorToolContext.h"
#include "UI/Widgets/EntityScriptPicker.h"

namespace Lumina
{
    namespace
    {
        constexpr const char* GScriptIcon = LE_ICON_LANGUAGE_CSHARP;

        /** "Game.ZombieFPS.ZombieBrain" -> "ZombieBrain" plus "Game.ZombieFPS", so the name can lead. */
        void SplitTypeName(const FString& Full, FStringView& OutShort, FStringView& OutNamespace)
        {
            const FStringView View(Full);
            const int32 Dot = View.FindLastOf('.');
            if (Dot == Constants::kIndexNone)
            {
                OutShort = View;
                OutNamespace = FStringView();
                return;
            }
            OutShort = View.Mid(Dot + 1);
            OutNamespace = View.Mid(0, Dot);
        }
    }

    namespace
    {
        // Names the component being dragged within, so a slot dropped on another entity's script list is ignored.
        struct FScriptSlotPayload
        {
            const void* Component = nullptr;
            int32       Index     = 0;
        };

        constexpr const char* kScriptSlotPayload = "LUMINA_SCRIPT_SLOT";
    }

    TSharedPtr<FEntityScriptComponentCustomization> FEntityScriptComponentCustomization::MakeInstance()
    {
        return MakeShared<FEntityScriptComponentCustomization>();
    }

    void FEntityScriptComponentCustomization::QueueMove(SEntityScriptComponent* Component, int32 From, int32 To)
    {
        PendingMutation = [this, Component, From, To]
        {
            const int32 Count = Component->Scripts.Num();
            if (From == To || From < 0 || To < 0 || From >= Count || To >= Count)
            {
                return;
            }

            TStrongObjectPtr<CEntityScript> Moved = Move(Component->Scripts[From]);
            Component->Scripts.RemoveAt(From);
            Component->Scripts.Insert(Move(Moved), To);

            // The views travel with their scripts, so an open table keeps its state across the move.
            if (SlotViews.Num() == Count)
            {
                FSlotView View = Move(SlotViews[From]);
                SlotViews.RemoveAt(From);
                SlotViews.Insert(Move(View), To);
            }
        };
    }

    void FEntityScriptComponentCustomization::BindView(FSlotView& View, CEntityScript* Script)
    {
        // The class is compared too, since a new script can land at a destroyed one's address.
        if (View.BoundScript == Script && View.BoundClass == Script->GetClass())
        {
            return;
        }

        View.ValueTable = MakeUnique<FPropertyTable>(static_cast<void*>(Script), static_cast<CStruct*>(Script->GetClass()));
        View.ValueTable->SetShowSearchBar(false);
        View.ValueTable->SetHeading(Script->GetClass()->GetName());

        // Routed out as this customization's op, so a script edit shares the panel's transaction handling.
        View.ValueTable->SetStartEditCallback ([this](const FPropertyChangedEvent&)
        {
            NestedChangeOp = EPropertyChangeOp::Started;
            if (OpenEdit)
            {
                OpenEdit();
                NestedChangeOp = EPropertyChangeOp::Updated;
            }
        });
        View.ValueTable->SetPostEditCallback  ([this](const FPropertyChangedEvent&)
        {
            if (NestedChangeOp == EPropertyChangeOp::None) { NestedChangeOp = EPropertyChangeOp::Updated; }
        });
        View.ValueTable->SetFinishEditCallback([this](const FPropertyChangedEvent&) { NestedChangeOp = EPropertyChangeOp::Finished; });

        View.ValueTable->SetButtonHandler([Script](const FFunction& Button, const FPropertyDrawArgs& Args)
        {
            if (const FWorldEditContext* WorldCtx = Args.Context.Get<FWorldEditContext>(); WorldCtx != nullptr && WorldCtx->PressScriptButton)
            {
                WorldCtx->PressScriptButton(*Script, Button);
            }
        });
        View.SourceFile = Script->GetClass()->HasMeta("SourceFile")
            ? Script->GetClass()->GetMeta("SourceFile")
            : DotNet::FindScriptSourceFile(Script->GetClass()->GetName().ToString());

        View.BoundScript = Script;
        View.BoundClass = Script->GetClass();
    }

    bool FEntityScriptComponentCustomization::ApplySearch(const TSharedPtr<FPropertyHandle>& Property, const FPropertySearch& Search)
    {
        const auto* Component = static_cast<SEntityScriptComponent*>(Property->ContainerPtr);
        SlotViews.SetNum(Component->Scripts.Num());

        bool bAnyPasses = !Search.IsActive();
        for (int32 Index = 0; Index < Component->Scripts.Num(); ++Index)
        {
            CEntityScript* Script = Component->Scripts[Index].Get();
            FSlotView& View = SlotViews[Index];
            if (!Search.IsActive() || Script == nullptr || Script->GetClass() == nullptr)
            {
                View.bPassesSearch = !Search.IsActive();
                if (View.ValueTable)
                {
                    View.ValueTable->SetSearch({});
                }
            }
            else
            {
                BindView(View, Script);
                View.bPassesSearch = View.ValueTable->MatchesSearch(Search, *Script->GetClass()->GetName().ToString());
            }
            bAnyPasses |= View.bPassesSearch;
        }
        return bAnyPasses;
    }

    EPropertyChangeOp FEntityScriptComponentCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        bool bWasChanged = false;
        auto* Component = static_cast<SEntityScriptComponent*>(Property->ContainerPtr);

        ImGui::PushID(this);

        SlotViews.SetNum(Component->Scripts.Num());

        for (int32 Index = 0; Index < Component->Scripts.Num(); ++Index)
        {
            CEntityScript* Script = Component->Scripts[Index].Get();
            FSlotView& View = SlotViews[Index];
            if (!View.bPassesSearch)
            {
                continue;
            }
            ImGui::PushID(Index);

            const bool bValid = Script != nullptr && Script->GetClass() != nullptr;
            const FString TypeName = bValid ? Script->GetClass()->GetName().ToString() : FString();

            FStringView Short;
            FStringView Namespace;
            SplitTypeName(TypeName, Short, Namespace);

            const FString HeaderLabel = bValid
                ? Lumina::Format("{} {}", GScriptIcon, FString(Short.GetData(), Short.Len()))
                : FString(LE_ICON_ALERT " (missing script)");

            ImGui::SetNextItemOpen(true, ImGuiCond_FirstUseEver);
            const bool bOpen = EditorWidgets::SectionHeader(*(HeaderLabel + "##scripthdr"));
            const ImVec2 BarMin = ImGui::GetItemRectMin();
            const ImVec2 BarMax = ImGui::GetItemRectMax();

            // Dragging one header onto another moves that script into its slot.
            if (ImGui::BeginDragDropSource())
            {
                const FScriptSlotPayload Payload{ Component, Index };
                ImGui::SetDragDropPayload(kScriptSlotPayload, &Payload, sizeof(Payload));
                ImGui::TextUnformatted(*HeaderLabel);
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* Dropped = ImGui::AcceptDragDropPayload(kScriptSlotPayload))
                {
                    const FScriptSlotPayload& Payload = *static_cast<const FScriptSlotPayload*>(Dropped->Data);
                    if (Payload.Component == Component && Payload.Index != Index)
                    {
                        QueueMove(Component, Payload.Index, Index);
                        bWasChanged = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // The namespace trails the name in the header's own row, dimmed, so it informs without competing.
            if (!Namespace.IsEmpty())
            {
                ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 2.0f);
                ImGui::TextDisabled("%.*s", Namespace.Len(), Namespace.GetData());
            }

            bool bRemove = false;
            switch (EditorWidgets::SectionActions(BarMin, BarMax, "Remove this script."))
            {
            case EditorWidgets::ESectionAction::Options: ImGui::OpenPopup("##ScriptOptions"); break;
            case EditorWidgets::ESectionAction::Remove:  bRemove = true;                      break;
            case EditorWidgets::ESectionAction::None:    break;
            }

            if (ImGui::BeginPopup("##ScriptOptions"))
            {
                if (ImGui::MenuItem(LE_ICON_ARROW_UP " Move Up", nullptr, false, Index > 0))
                {
                    QueueMove(Component, Index, Index - 1);
                    bWasChanged = true;
                }
                ImGuiX::TextTooltip("{}", "Scripts attach, ready and update top to bottom.");
                if (ImGui::MenuItem(LE_ICON_ARROW_DOWN " Move Down", nullptr, false, Index + 1 < Component->Scripts.Num()))
                {
                    QueueMove(Component, Index, Index + 1);
                    bWasChanged = true;
                }
                ImGuiX::TextTooltip("{}", "Scripts attach, ready and update top to bottom.");
                ImGui::Separator();
                if (ImGui::MenuItem(LE_ICON_FILE_CODE " Open Source", nullptr, false, !View.SourceFile.IsEmpty()))
                {
                    // The Content Browser's route, which honors the script editor chosen in the editor settings.
                    if (IEditorToolContext* Tools = SessionOps::GetToolContext())
                    {
                        Tools->OpenScriptEditor(FStringView(*View.SourceFile, View.SourceFile.Len()));
                    }
                }
                ImGuiX::TextTooltip("{}", View.SourceFile.IsEmpty() ? FString("No source file found for this script.") : View.SourceFile);
                if (ImGui::MenuItem(LE_ICON_CONTENT_COPY " Copy Type Name", nullptr, false, bValid))
                {
                    ImGui::SetClipboardText(*TypeName);
                }
                ImGui::Separator();
                bRemove |= ImGui::MenuItem(LE_ICON_CLOSE_CIRCLE " Remove Script");
                ImGui::EndPopup();
            }

            if (bRemove)
            {
                PendingMutation = [Component, Index]
                {
                    if (Index < Component->Scripts.Num())
                    {
                        if (CEntityScript* Removed = Component->Scripts[Index].Get(); Removed != nullptr && FEntityScriptAccess::IsAttached(*Removed))
                        {
                            Removed->OnDetach();
                        }
                        Component->Scripts.RemoveAt(Index);
                    }
                };
                bWasChanged = true;
            }

            if (bOpen && bValid)
            {
                BindView(View, Script);
                if (View.ValueTable)
                {
                    View.ValueTable->DrawTree(Args);
                }

                ImGui::Spacing();
            }

            ImGui::PopID();
        }

        ImGui::Separator();
        ImGui::Spacing();

        // Filed by source folder, because a project accumulates far more script classes than a flat list stays usable for.
        ScriptPicker.SearchHint = "Search scripts...";
        ScriptPicker.ItemNoun   = "scripts";
        ScriptPicker.TrailingCategory = EntityScriptPicker::NativeCategory;
        ImGui::BeginGroup();
        const FPickerItem* Picked = ScriptPicker.DrawButton("##AddEntityScript", LE_ICON_PLUS " Add Script", &EntityScriptPicker::GatherItems);
        ImGui::EndGroup();

        CClass* Class = Picked != nullptr ? FindObject<CClass>(FName(Picked->Key)) : nullptr;

        // A .cs file dragged from the content browser adds the script it declares.
        if (ImGui::BeginDragDropTarget())
        {
            FFixedString ScriptPath;
            if (DragDrop::AcceptFile("cs", ScriptPath))
            {
                Class = EntityScriptPicker::FindScriptClassForSource(FStringView(*ScriptPath, ScriptPath.Len()));
                if (Class == nullptr)
                {
                    ImGuiX::Notifications::NotifyWarning("\"{}\" declares no entity script to add.", *ScriptPath);
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (Class != nullptr)
        {
            PendingMutation = [Component, Class]
            {
                // The driver adopts an owner-less script next tick, the same path a deserialized script takes.
                if (TStrongObjectPtr<CObject> Created = NewObject(Class, nullptr, NAME_None, FGuid::New(), OF_Transient))
                {
                    Component->Scripts.Add(static_cast<CEntityScript*>(Created.Get()));
                }
            };
            bWasChanged = true;
        }

        ImGui::PopID();

        if (const EPropertyChangeOp Op = EditSession.Advance(bWasChanged); Op != EPropertyChangeOp::None)
        {
            return Op;
        }

        // Reported after the add and remove ops, so a structural change always wins the frame.
        if (NestedChangeOp != EPropertyChangeOp::None)
        {
            const EPropertyChangeOp Op = NestedChangeOp;
            NestedChangeOp = EPropertyChangeOp::None;
            return Op;
        }
        return EPropertyChangeOp::None;
    }

    void FEntityScriptComponentCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        // Runs after BeginTransaction, so the undo snapshot captured the pre-change state.
        if (PendingMutation)
        {
            PendingMutation();
            PendingMutation = {};
        }
    }

    void FEntityScriptComponentCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        // Must stay cheap and idempotent, since UpdateAndDraw calls this on EVERY draw.
    }
}
