#include "EntityPropertyCustomization.h"

#include "imgui.h"
#include "World/ECS/Registry.h"
#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Lumina.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Properties/PropertyEditContexts.h"
#include "World/World.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    namespace
    {
        FFixedString MakeEntityLabel(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            FFixedString Label;
            if (const SNameComponent* Name = Registry.TryGet<ECS::Read<SNameComponent>>(Entity))
            {
                Label.Append(*Name->Name);
            }
            else
            {
                Label.Append("Entity");
            }
            AppendFormat(Label, " ({})", Entity.Value);
            return Label;
        }
    }

    FEntityPropertyCustomization::~FEntityPropertyCustomization()
    {
        // The broker is held shared, so withdrawing here is safe even after the tool that served it went.
        if (PickBroker && PickBroker->IsActiveFor(reinterpret_cast<uint64>(this)))
        {
            PickBroker->Cancel();
        }
    }

    EPropertyChangeOp FEntityPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        const FWorldEditContext* WorldCtx = Args.Context.Get<FWorldEditContext>();
        CWorld* World = (WorldCtx != nullptr) ? WorldCtx->World : nullptr;

        const FEntityPickContext* PickCtx = Args.Context.Get<FEntityPickContext>();
        PickBroker = (PickCtx != nullptr) ? PickCtx->Broker : nullptr;

        // No world to resolve against (e.g. an asset editor); show the raw id, read-only.
        if (World == nullptr)
        {
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);
            int Value = static_cast<int>(CachedValue.Value);
            ImGui::BeginDisabled(true);
            ImGui::InputInt("##entity", &Value, 0, 0, ImGuiInputTextFlags_ReadOnly);
            ImGui::EndDisabled();
            ImGui::PopItemWidth();
            return EPropertyChangeOp::None;
        }

        const uint64 Token = reinterpret_cast<uint64>(this);
        bool bChanged = false;

        // Apply an entity clicked in the viewport since last frame (eyedropper result).
        uint32 PickedEntity = 0;
        if (PickBroker && PickBroker->ConsumeResult(Token, PickedEntity))
        {
            CachedValue = ECS::FEntity::FromPacked(PickedEntity);
            bChanged = true;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();

        const ECS::FEntity CurrentEntity = CachedValue;
        const bool bHasCurrent = CurrentEntity != ECS::NullEntity && Registry.IsValid(CurrentEntity);
        const FFixedString Preview = bHasCurrent ? MakeEntityLabel(Registry, CurrentEntity) : FFixedString("None");

        // Index 0 is always "None"; the named entities the outliner shows are only walked while the list is open.
        TVector<ECS::FEntity> Candidates;
        Candidates.Add(ECS::NullEntity);

        int32 CurrentIndex = 0; // default to None
        if (ImGuiX::IsSearchableComboOpen("##entity"))
        {
            for (ECS::FEntity Entity : Registry.View<SNameComponent, ECS::Without<FHideInSceneOutliner>>())
            {
                if (bHasCurrent && Entity == CurrentEntity)
                {
                    CurrentIndex = Candidates.Num();
                }
                Candidates.Add(Entity);
            }
        }

        // Leave room on the right for the square eyedropper button.
        const float LineHeight = ImGui::GetFrameHeight();
        const float Spacing    = ImGui::GetStyle().ItemInnerSpacing.x;
        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - LineHeight - Spacing);

        // Grouped so the whole combo is one drop target for an entity dragged from the outliner.
        ImGui::BeginGroup();
        const int32 Picked = ImGuiX::SearchableCombo("##entity", *Preview, Candidates.Num(), CurrentIndex,
            [&Registry, &Candidates](int32 Index) -> FFixedString
            {
                if (Index == 0)
                {
                    return FFixedString("None");
                }
                return MakeEntityLabel(Registry, Candidates[Index]);
            }, LE_ICON_CUBE);
        ImGui::EndGroup();

        if (ImGui::BeginDragDropTarget())
        {
            CWorld* SourceWorld = nullptr;
            ECS::FEntity Dropped = ECS::NullEntity;
            if (DragDrop::AcceptEntity(&SourceWorld, &Dropped) && SourceWorld == World)
            {
                CachedValue = Dropped;
                bChanged = true;
            }
            ImGui::EndDragDropTarget();
        }

        ImGui::PopItemWidth();

        if (Picked != Constants::kIndexNone)
        {
            CachedValue = Candidates[Picked];
            bChanged = true;
        }

        // Arms a viewport pick, and clicking again or pressing Esc in the viewport cancels it.
        ImGui::SameLine(0.0f, Spacing);
        const bool bPicking = PickBroker && PickBroker->IsActiveFor(Token);
        if (bPicking)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        if (ImGui::Button(LE_ICON_EYEDROPPER "##pickentity", ImVec2(LineHeight, LineHeight)))
        {
            if (PickBroker)
            {
                bPicking ? PickBroker->Cancel() : PickBroker->Request(Token);
            }
        }
        if (bPicking)
        {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip(bPicking ? "Click an entity in the viewport (Esc to cancel)" : "Pick an entity from the viewport");
        }

        // Both a combo pick and a consumed eyedropper result are atomic.
        return EditSession.Advance(bChanged, false);
    }

    void FEntityPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->SetValue(CachedValue);
    }

    void FEntityPropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->GetValue(&CachedValue);
    }
}
