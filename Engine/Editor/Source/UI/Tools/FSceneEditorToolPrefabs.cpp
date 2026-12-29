#include "FSceneEditorTool.h"

#include "Asset/AssetOps.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Containers/StringFormat.h"
#include "Core/Object/Package/Package.h"
#include "Core/Templates/LuminaTemplate.h"
#include "EditorEntityUtils.h"
#include "EditorToolContext.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "World/ECS/Registry.h"
#include "World/World.h"

namespace Lumina
{
    namespace ScenePrefabsInternal
    {
        constexpr int32 MaxListedChanges = 30;

        CPrefab* GetSource(ECS::FRegistry& Registry, ECS::FEntity InstanceRoot)
        {
            const SPrefabInstanceComponent* Instance = Registry.IsValid(InstanceRoot) ? Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(InstanceRoot) : nullptr;
            return Instance != nullptr && Instance->bIsRoot ? Instance->SourcePrefab.Get() : nullptr;
        }
    }

    bool FSceneEditorTool::CanDuplicateEntity(ECS::FEntity Entity) const
    {
        return !EditorEntityUtils::IsLockedEntity(GetSceneRegistry(), Entity);
    }

    bool FSceneEditorTool::CanDeleteEntity(ECS::FEntity Entity) const
    {
        return !EditorEntityUtils::IsLockedEntity(GetSceneRegistry(), Entity);
    }

    FString FSceneEditorTool::GetPrefabPlacementRefusal(const CPrefab& Prefab) const
    {
        return FString();
    }

    FString FSceneEditorTool::GetPrefabDetachRefusal(ECS::FEntity InstanceRoot) const
    {
        return FString();
    }

    TStrongObjectPtr<CPrefab> FSceneEditorTool::GetEditablePrefabSource(ECS::FEntity InstanceRoot, FString& OutError) const
    {
        if (!CanTransact())
        {
            OutError = "A placed prefab cannot be changed while playing or while looking at another world.";
            return nullptr;
        }

        CPrefab* Source = ScenePrefabsInternal::GetSource(GetSceneRegistry(), InstanceRoot);
        if (Source == nullptr)
        {
            OutError = "That entity is not the root of a placed prefab, or its prefab is missing.";
        }
        return Source;
    }

    void FSceneEditorTool::OnPrefabInstanceRewritten()
    {
        // A pruned node may have been selected, and every details-panel component pointer is stale.
        ResyncSelectionFromRegistry();
        MarkDetailsDirty();
        Outliner.List.MarkTreeDirty();

        // A level is marked by its undo step, but the world a prefab is edited in has no package of its own.
        if (GetScenePackage() != World->GetPackage())
        {
            MarkSceneDirty();
        }
    }

    bool FSceneEditorTool::ResyncPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError)
    {
        const TStrongObjectPtr<CPrefab> Source = GetEditablePrefabSource(InstanceRoot, OutError);
        if (!Source)
        {
            return false;
        }

        // The refresh adds, destroys and reparents, so this needs the whole-registry snapshot.
        BeginTransaction();
        Source->RefreshInstance(World.Get(), InstanceRoot);
        EndTransaction("Resync Prefab");
        OnPrefabInstanceRewritten();
        return true;
    }

    bool FSceneEditorTool::DetachPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError)
    {
        if (!GetEditablePrefabSource(InstanceRoot, OutError))
        {
            return false;
        }
        OutError = GetPrefabDetachRefusal(InstanceRoot);
        if (!OutError.IsEmpty())
        {
            return false;
        }

        BeginTransaction();
        CPrefab::DetachInstance(World.Get(), InstanceRoot);
        EndTransaction("Detach from Prefab");
        OnPrefabInstanceRewritten();
        return true;
    }

    bool FSceneEditorTool::RevertPrefabChanges(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes, FString& OutError)
    {
        if (!GetEditablePrefabSource(InstanceRoot, OutError))
        {
            return false;
        }

        BeginTransaction();
        CPrefab::RevertInstanceChanges(World.Get(), InstanceRoot, Changes);
        EndTransaction("Revert to Prefab");
        OnPrefabInstanceRewritten();
        return true;
    }

    bool FSceneEditorTool::ApplyPrefabChanges(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes, FString& OutError)
    {
        const TStrongObjectPtr<CPrefab> Source = GetEditablePrefabSource(InstanceRoot, OutError);
        if (!Source)
        {
            return false;
        }
        OutError = AssetOps::FindPrefabEditRefusal(*Source);
        if (!OutError.IsEmpty())
        {
            return false;
        }

        // One step over the level and the asset, which the refresh of this level's other copies belongs to as well.
        bool bSaved = false;
        const TGuardValue Joined(bJoinsOutsideChanges, true);
        BeginTransaction();
        RunObjectTransacted("Apply to Prefab", Source.Get(), [&]
        {
            bSaved = AssetOps::EditPrefab(*Source, [&] { Source->ApplyInstanceChanges(World.Get(), InstanceRoot, Changes); }, OutError);
        },
        [](FArchive& Ar, CObject* Object) { static_cast<CPrefab*>(Object)->SerializeSnapshot(Ar); });
        EndTransaction("Apply to Prefab");
        OnPrefabInstanceRewritten();
        return bSaved;
    }

    void FSceneEditorTool::ApplyPrefabChangesFromMenu(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes)
    {
        const CPrefab* Source = ScenePrefabsInternal::GetSource(GetSceneRegistry(), InstanceRoot);
        const CPackage* Package = Source != nullptr ? Source->GetPackage() : nullptr;
        if (Package == nullptr || !ToolContext->ConfirmWritable({ FString(*Package->GetPackagePath()) },
            [this, InstanceRoot, Changes] { ApplyPrefabChangesFromMenu(InstanceRoot, Changes); }))
        {
            return;
        }

        const FName PrefabName = Source->GetName();
        FString Error;
        if (ApplyPrefabChanges(InstanceRoot, Changes, Error))
        {
            ImGuiX::Notifications::NotifySuccess("Applied {0} {1} to \"{2}\"", Changes.Num(), Changes.Num() == 1 ? "change" : "changes", *PrefabName);
        }
        else
        {
            ImGuiX::Notifications::NotifyError("{0}", *Error);
        }
    }

    void FSceneEditorTool::DrawPrefabChangesMenu(ECS::FEntity InstanceRoot, bool bEditable)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        const TVector<FPrefabInstanceChange> Changes = CPrefab::CollectInstanceChanges(Registry, InstanceRoot);
        const FString Label = Format(LE_ICON_FORMAT_LIST_BULLETED " Changes ({})###PrefabChanges", Changes.Num());
        if (!ImGui::BeginMenu(*Label, !Changes.IsEmpty()))
        {
            return;
        }

        FString Error;
        auto Revert = [&](const TVector<FPrefabInstanceChange>& Reverted)
        {
            if (!RevertPrefabChanges(InstanceRoot, Reverted, Error))
            {
                ImGuiX::Notifications::NotifyError("{0}", *Error);
            }
        };

        if (ImGui::MenuItem(LE_ICON_UPLOAD " Apply All to Prefab", nullptr, false, bEditable))
        {
            ApplyPrefabChangesFromMenu(InstanceRoot, Changes);
        }
        ImGuiX::TextTooltip("{}", "Write every change below into the prefab and save it. Every other placed copy follows.");

        if (ImGui::MenuItem(LE_ICON_UNDO " Revert All", nullptr, false, bEditable))
        {
            Revert(Changes);
        }
        ImGuiX::TextTooltip("{}", "Put this copy back to what the prefab holds. Its name, its placement and entities added to it stay.");

        ImGui::Separator();
        for (int32 Index = 0; Index < Math::Min(Changes.Num(), ScenePrefabsInternal::MaxListedChanges); ++Index)
        {
            const FPrefabInstanceChange& Change = Changes[Index];
            ImGui::PushID(Index);
            if (ImGui::BeginMenu(*CPrefab::DescribeInstanceChange(Registry, InstanceRoot, Change)))
            {
                if (ImGui::MenuItem(LE_ICON_UPLOAD " Apply to Prefab", nullptr, false, bEditable))
                {
                    ApplyPrefabChangesFromMenu(InstanceRoot, { Change });
                }
                const bool bAdded = Change.Kind == EPrefabInstanceChange::EntityAdded;
                if (ImGui::MenuItem(LE_ICON_UNDO " Revert", nullptr, false, bEditable && !bAdded))
                {
                    Revert({ Change });
                }
                ImGuiX::TextTooltip("{}", bAdded ? "The prefab has nothing to put here. Delete the entity to take it off this copy." : "Put back what the prefab holds.");
                ImGui::EndMenu();
            }
            ImGui::PopID();
        }
        if (Changes.Num() > ScenePrefabsInternal::MaxListedChanges)
        {
            ImGui::TextDisabled("and %d more", Changes.Num() - ScenePrefabsInternal::MaxListedChanges);
        }
        ImGui::EndMenu();
    }

    void FSceneEditorTool::DrawPrefabInstanceMenuItems(ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        const ECS::FEntity InstanceRoot = CPrefab::FindInstanceRoot(Registry, Entity);
        if (InstanceRoot == ECS::NullEntity)
        {
            return;
        }

        const CPrefab* Source = ScenePrefabsInternal::GetSource(Registry, InstanceRoot);
        const bool bEditable = Source != nullptr && CanTransact();
        const FGuid SourceGuid = Source != nullptr ? Source->GetGUID() : FGuid();

        if (ImGui::MenuItem(LE_ICON_PENCIL " Edit Prefab", nullptr, false, Source != nullptr))
        {
            ToolContext->OpenAssetEditor(SourceGuid);
        }
        ImGuiX::TextTooltip("{}", Source != nullptr ? Format("Open '{}', the prefab this was placed from.", Source->GetName()) : FString("The prefab this was placed from is missing."));

        DrawPrefabChangesMenu(InstanceRoot, bEditable);

        FString Error;
        if (ImGui::MenuItem(LE_ICON_SYNC " Resync from Prefab", nullptr, false, bEditable) && !ResyncPrefabInstance(InstanceRoot, Error))
        {
            ImGuiX::Notifications::NotifyError("{0}", *Error);
        }
        ImGuiX::TextTooltip("{}", "Take the prefab's data again now. What this copy changed and where it stands are kept.");

        const FString Refusal = GetPrefabDetachRefusal(InstanceRoot);
        if (ImGui::MenuItem(LE_ICON_LINK_VARIANT_OFF " Detach from Prefab", nullptr, false, bEditable && Refusal.IsEmpty()) && !DetachPrefabInstance(InstanceRoot, Error))
        {
            ImGuiX::Notifications::NotifyError("{0}", *Error);
        }
        ImGuiX::TextTooltip("{}", !Refusal.IsEmpty() ? Refusal
            : FString("Unlink this copy from its prefab. The entities become plain and stop following it, and prefabs nested in it stay linked."));
    }
}
