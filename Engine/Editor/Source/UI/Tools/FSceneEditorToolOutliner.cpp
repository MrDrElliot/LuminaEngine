#include "FSceneEditorTool.h"

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Config/Config.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Object/Class.h"
#include "Core/Object/Package/Package.h"
#include "OutlinerState.h"
#include "Platform/Time/PlatformTime.h"
#include "Scripting/EntityScript.h"
#include "Settings/EditorSettings.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/EditorEntityUtils.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityGuidComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/SceneFolderComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/TransformUtils.h"
#include "World/World.h"

namespace Lumina
{
    namespace SceneOutlinerInternal
    {
        constexpr double SecondsBetweenScans = 0.25;

        // Keeps rescanning a huge scene to about a twentieth of the time.
        constexpr double ScanCostMultiple = 20.0;

        constexpr double RowBudgetSeconds = 0.002;

        // Above this many moved rows one rebuild is cheaper than moving each.
        constexpr int32 MaxRowsMovedSingly = 64;

        int32 CompareNames(const FName& A, const FName& B)
        {
            if (A == B)
            {
                return 0;
            }

            // Copies of one entity differ only in this number, which spares reading the text.
            if (A.HasNumber() && B.HasNumber() && A.GetBaseName() == B.GetBaseName())
            {
                return A.GetNumber() < B.GetNumber() ? -1 : 1;
            }
            return CompareNatural(FStringView(*A), FStringView(*B));
        }

        bool IsManuallyOrdered()
        {
            return GetDefault<CSceneOutlinerSettings>()->bManualOrder;
        }

        bool IsHiddenInEditorByParent(const ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
            for (ECS::FEntity Above = Hierarchy.GetParent(Entity); !Above.IsNull(); Above = Hierarchy.GetParent(Above))
            {
                if (Registry.HasAny<FHiddenInEditorTag>(Above))
                {
                    return true;
                }
            }
            return false;
        }
    }

    bool FSceneEditorTool::RefuseForeignEdit() const
    {
        if (!IsInspectingForeignWorld())
        {
            return false;
        }
        ImGuiX::Notifications::NotifyWarning("The Scene Graph is showing another world. Switch back to your own to edit it.");
        return true;
    }

    void FSceneEditorTool::FocusViewportToEntity(ECS::FEntity Entity)
    {
        // The viewport shows the tool's own world, where the same handle would be some other entity.
        if (!IsInspectingForeignWorld())
        {
            Super::FocusViewportToEntity(Entity);
        }
    }

    void FSceneEditorTool::OnPreUndoRedo()
    {
        Super::OnPreUndoRedo();

        Outliner.HiddenThroughRestore.Reset();
        for (ECS::FEntity Entity : World->GetEntityRegistry().View<FHiddenInEditorTag>())
        {
            Outliner.HiddenThroughRestore.Add(Entity);
        }
    }

    void FSceneEditorTool::OnPostUndoRedo()
    {
        Super::OnPostUndoRedo();

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        for (ECS::FEntity Entity : Outliner.HiddenThroughRestore)
        {
            if (Registry.IsValid(Entity) && !Registry.HasAny<FHiddenInEditorTag>(Entity))
            {
                Registry.Emplace<FHiddenInEditorTag>(Entity);
            }
        }
        Outliner.HiddenThroughRestore.Reset();
    }

    FName FSceneEditorTool::GetOutlinerRowKey(ECS::FEntity Entity) const
    {
        const SEntityGuidComponent* Guid = GetSceneRegistry().TryGet<ECS::Read<SEntityGuidComponent>>(Entity);
        return Guid != nullptr ? Guid->Guid : FName();
    }

    uint64 FSceneEditorTool::GetOutlinerRowHash(ECS::FEntity Entity) const
    {
        // By saved id, so a row stays open through play, an undo and a reload of the scene.
        const FName Key = GetOutlinerRowKey(Entity);
        if (Key.IsNone())
        {
            constexpr uint64 HandleSalt = 0xE47177ull << 32;
            return HandleSalt | Entity.Value;
        }
        const FStringView Text(*Key);
        return Hash::GetHash64(Text.GetData(), Text.Len());
    }

    void FSceneEditorTool::ResetOutliner()
    {
        Outliner.List.ClearTree();
        Outliner.List.MarkTreeDirty();
        Outliner.EntityRows.Reset();
        Outliner.FolderRows.Reset();
        Outliner.PendingAdds.Reset();
        Outliner.PendingExpanders.Reset();
        Outliner.PendingRemovals.Reset();
        Outliner.PendingFolderRemovals.Reset();
    }

    void FSceneEditorTool::SaveOpenOutlinerRows(const CPackage* Scene)
    {
        const FString FilePath = OutlinerState::GetFilePath();
        if (Scene == nullptr || FilePath.IsEmpty() || GetObservedWorld() == nullptr)
        {
            return;
        }

        const THashSet<uint64>& Open = Outliner.List.GatherExpandedHashes();
        FOutlinerOpenRows Rows;
        for (ECS::FEntity Entity : GetSceneRegistry().View<SNameComponent>())
        {
            const FName Key = GetOutlinerRowKey(Entity);
            if (!Key.IsNone() && Open.Contains(GetOutlinerRowHash(Entity)))
            {
                Rows.Entities.Add(FString(*Key));
            }
        }
        if (const SSceneFolderComponent* Folders = GetSceneFolders())
        {
            for (const SSceneFolder& Folder : Folders->Folders)
            {
                if (Open.Contains(GetFolderRowHash(Folder.ID)))
                {
                    Rows.Folders.Add(Folder.ID);
                }
            }
        }
        OutlinerState::Save(FilePath, Scene->GetPackagePath(), Rows);
    }

    void FSceneEditorTool::LoadOpenOutlinerRows(const CPackage* Scene)
    {
        const FString FilePath = OutlinerState::GetFilePath();
        if (Scene == nullptr || FilePath.IsEmpty())
        {
            return;
        }

        const FOutlinerOpenRows Rows = OutlinerState::Load(FilePath, Scene->GetPackagePath());
        THashSet<uint64> Open;
        for (const FString& Entity : Rows.Entities)
        {
            Open.Add(Hash::GetHash64(Entity.GetData(), Entity.Len()));
        }
        for (uint32 Folder : Rows.Folders)
        {
            Open.Add(GetFolderRowHash(Folder));
        }
        Outliner.List.SetExpandedHashes(Move(Open));
        Outliner.List.MarkTreeDirty();
    }

    void FSceneEditorTool::SetupOutliner()
    {
        Outliner.Context.bAllowRangeSelect = true;

        Outliner.Context.RebuildTreeFunction = [this](FTreeListView& Tree) { RebuildSceneOutliner(Tree); };
        Outliner.Context.BuildChildrenFunction = [this](FTreeListView& Tree, FTreeNodeID Item) { BuildEntityChildren(Tree, Item); };
        Outliner.Context.PrepareRowFunction = [this](FTreeListView& Tree, FTreeNodeID Item) { PrepareOutlinerRow(Tree, Item); };

        Outliner.Context.FilterFunction = [this](FTreeListView& Tree, FTreeNodeID Item)
        {
            const FEntityListViewItemData& Data = Tree.Get<FEntityListViewItemData>(Item);
            if (Data.FolderID == 0)
            {
                return Outliner.Filter.FoundSet.Contains(Data.Entity);
            }
            const SSceneFolderComponent* Folders = GetSceneFolders();
            const SSceneFolder* Folder = Folders != nullptr ? Folders->Find(Data.FolderID) : nullptr;
            return Folder != nullptr && Outliner.Filter.Query.MatchesFolder(*Folder->Name);
        };

        Outliner.Context.ItemSelectedFunction = [this](FTreeListView& Tree, FTreeNodeID Item, bool bShouldClear)
        {
            // A folder is not an entity, so clicking one drops the entity selection rather than keeping it.
            const ECS::FEntity Entity = Item.IsValid() ? Tree.Get<FEntityListViewItemData>(Item).Entity : ECS::NullEntity;
            if (Entity == ECS::NullEntity)
            {
                if (bShouldClear)
                {
                    ClearSelectedEntities();
                }
                return;
            }

            // The selection mutators own writing bSelected, so set, tags and outliner rows stay in sync.
            if (bShouldClear)
            {
                SetSingleSelectedEntity(Entity);
            }
            else
            {
                ToggleSelectedEntity(Entity);
            }
        };

        Outliner.Context.ItemDoubleClickedFunction = [this](FTreeListView& Tree, FTreeNodeID Item)
        {
            if (const ECS::FEntity Entity = Tree.Get<FEntityListViewItemData>(Item).Entity; Entity != ECS::NullEntity)
            {
                FocusViewportToEntity(Entity);
            }
        };

        Outliner.Context.HoveredFunction = [this](FTreeListView& Tree, FTreeNodeID Item)
        {
            const ECS::FEntity Entity = Tree.Get<FEntityListViewItemData>(Item).Entity;
            if (!GetSceneRegistry().IsValid(Entity))
            {
                return;
            }

            // Tooltip building (component scan) is deferred from tree-build to first hover.
            BuildEntityTooltip(Entity, Tree.Get<FTreeNodeDisplay>(Item));
            EditorEntityUtils::DrawEntityBounds(GetObservedWorld(), Entity, FColor::White, 3.0f);
        };

        Outliner.Context.RenameFunction = [this](FTreeListView& Tree, FTreeNodeID Item, FStringView NewName)
        {
            const FEntityListViewItemData Data = Tree.Get<FEntityListViewItemData>(Item);
            if (Data.FolderID != 0)
            {
                RenameSceneFolder(Data.FolderID, NewName);
                return;
            }
            RenameEntityTransacted(Data.Entity, NewName);
        };

        Outliner.Context.ItemContextMenuFunction = [this](FTreeListView& Tree, FTreeNodeID Item)
        {
            const FEntityListViewItemData Data = Tree.Get<FEntityListViewItemData>(Item);
            if (Data.FolderID != 0)
            {
                DrawFolderContextMenu(Data.FolderID);
            }
            else if (IsInspectingForeignWorld())
            {
                DrawInspectedEntityMenu(Data.Entity);
            }
            else
            {
                DrawOutlinerEntityMenu(Data.Entity);
            }
        };

        Outliner.Context.SetDragDropFunction = [this](FTreeListView& Tree, FTreeNodeID Item)
        {
            const FEntityListViewItemData& Data = Tree.Get<FEntityListViewItemData>(Item);
            if (Data.FolderID != 0)
            {
                DragDrop::SetSceneFolderPayload(GetObservedWorld(), Data.FolderID);
                return;
            }
            DragDrop::SetEntityPayload(GetObservedWorld(), Data.Entity);
        };

        Outliner.Context.DragDropFunction = [this](FTreeListView& Tree, FTreeNodeID Item, ETreeDropZone Zone) { HandleOutlinerDrop(Tree, Item, Zone); };

        // Only children have an order of their own in the scene. Unparented entities and folders go by name.
        Outliner.Context.CanDropBesideFunction = [this](FTreeListView& Tree, FTreeNodeID Item)
        {
            const DragDrop::FPayload* Dragged = DragDrop::PeekPayload();
            const ECS::FEntity Entity = Tree.Get<FEntityListViewItemData>(Item).Entity;
            return Dragged != nullptr && Dragged->Kind == DragDrop::EPayloadKind::Entity && SceneOutlinerInternal::IsManuallyOrdered()
                && !IsInspectingForeignWorld() && GetSceneRegistry().IsValid(Entity) && !GetSceneRegistry().GetHierarchy().GetParent(Entity).IsNull();
        };

        const auto ToggleSelection = [this](auto TogglesOn)
        {
            return [this, TogglesOn](FTreeListView& Tree, FTreeNodeID Item)
            {
                const FEntityListViewItemData Data = Tree.Get<FEntityListViewItemData>(Item);
                if (Data.FolderID == 0)
                {
                    TogglesOn(Data.Entity);
                    return;
                }

                TVector<ECS::FEntity> Contents;
                CollectFolderEntities(Data.FolderID, Contents, true);
                SetEntitiesHiddenInEditor(Contents, !AreFolderContentsAll(Data.FolderID,
                    [this](ECS::FEntity Entity) { return GetSceneRegistry().HasAny<FHiddenInEditorTag>(Entity); }));
            };
        };

        Outliner.Context.Toggles.Reset();
        Outliner.Context.Toggles.Add(FTreeRowToggle{ LE_ICON_ALERT, LE_ICON_ALERT, "", false,
            [this](FTreeListView& Tree, FTreeNodeID Item) { SetSingleSelectedEntity(Tree.Get<FEntityListViewItemData>(Item).Entity); } });
        Outliner.Context.Toggles.Add(FTreeRowToggle{ LE_ICON_POWER, LE_ICON_POWER,
            "Turns the entity and its children off in the game. Saved with the scene.", true,
            ToggleSelection([this](ECS::FEntity Entity)
            {
                SetEntitiesDisabled(GetComponentEditTargets(Entity), !GetSceneRegistry().HasAny<SDisabledTag>(Entity));
            }) });
        Outliner.Context.Toggles.Add(FTreeRowToggle{ LE_ICON_SCRIPT_TEXT, LE_ICON_SCRIPT_TEXT_OUTLINE,
            "Toggle this entity's script on/off (the entity stays active).", false,
            ToggleSelection([this](ECS::FEntity Entity)
            {
                SetEntityScriptsDisabled(GetComponentEditTargets(Entity), !GetSceneRegistry().HasAny<SScriptDisabledTag>(Entity));
            }) });
        Outliner.Context.Toggles.Add(FTreeRowToggle{ LE_ICON_EYE, LE_ICON_EYE_OFF,
            "Hides it in the editor only. The game still shows it.", false,
            ToggleSelection([this](ECS::FEntity Entity)
            {
                SetEntitiesHiddenInEditor(GetComponentEditTargets(Entity), !GetSceneRegistry().HasAny<FHiddenInEditorTag>(Entity));
            }) });
    }

    void FSceneEditorTool::PrepareOutlinerRow(FTreeListView& Tree, FTreeNodeID Item)
    {
        constexpr uint8 WarningBit = 1u << OutlinerToggle_Warning;
        constexpr uint8 EnabledBit = 1u << OutlinerToggle_Enabled;
        constexpr uint8 ScriptBit  = 1u << OutlinerToggle_Script;
        constexpr uint8 VisibleBit = 1u << OutlinerToggle_Visible;

        const FEntityListViewItemData& Data = Tree.Get<FEntityListViewItemData>(Item);
        FTreeNodeState& State = Tree.Get<FTreeNodeState>(Item);
        State.OffToggles = 0;
        State.InheritedOffToggles = 0;

        const ECS::FRegistry& Registry = GetSceneRegistry();
        if (Data.FolderID != 0)
        {
            State.ShownToggles = VisibleBit;
            State.bDimmed = AreFolderContentsAll(Data.FolderID, [&Registry](ECS::FEntity Entity) { return Registry.HasAny<FHiddenInEditorTag>(Entity); });
            State.OffToggles = State.bDimmed ? VisibleBit : 0;
            return;
        }
        if (!Registry.IsValid(Data.Entity))
        {
            State.ShownToggles = 0;
            return;
        }

        State.ShownToggles = EnabledBit | VisibleBit;
        if (Registry.HasAny<SEntityScriptComponent>(Data.Entity))
        {
            State.ShownToggles |= ScriptBit;
            State.OffToggles |= Registry.HasAny<SScriptDisabledTag>(Data.Entity) ? ScriptBit : 0;
        }

        // A child keeps its own setting, so turning its parent back on never claims that it is on.
        if (Registry.HasAny<SDisabledTag>(Data.Entity))
        {
            State.OffToggles |= EnabledBit;
        }
        else if (Registry.HasAny<SInheritedDisabledTag>(Data.Entity))
        {
            State.InheritedOffToggles |= EnabledBit;
        }

        if (Registry.HasAny<FHiddenInEditorTag>(Data.Entity))
        {
            State.OffToggles |= VisibleBit;
        }
        else if (SceneOutlinerInternal::IsHiddenInEditorByParent(Registry, Data.Entity))
        {
            State.InheritedOffToggles |= VisibleBit;
        }

        State.bDimmed = ((State.OffToggles | State.InheritedOffToggles) & (EnabledBit | VisibleBit)) != 0;

        FTreeNodeDisplay& Display = Tree.Get<FTreeNodeDisplay>(Item);
        Display.ChildCount = Registry.GetHierarchy().GetChildCount(Data.Entity);
        Display.TooltipNotice.Reset();
        for (const FEntityWarning& Warning : GetEntityWarnings(Data.Entity))
        {
            Display.TooltipNotice += Display.TooltipNotice.IsEmpty() ? "" : "\n";
            Display.TooltipNotice += Warning.Text;
            State.ShownToggles |= WarningBit;
            State.OffToggles |= WarningBit;
        }
    }

    const TVector<FEntityWarning>& FSceneEditorTool::GetEntityWarnings(ECS::FEntity Entity)
    {
        static const TVector<FEntityWarning> None;
        const CWorld* Shown = GetObservedWorld();
        return Shown != nullptr && Shown->GetWorldType() == EWorldType::Editor ? Outliner.Warnings.Get(GetSceneRegistry(), Entity) : None;
    }

    void FSceneEditorTool::HandleOutlinerDrop(FTreeListView& Tree, FTreeNodeID Item, ETreeDropZone Zone)
    {
        const DragDrop::FPayload* Peek = DragDrop::PeekPayload();
        if (Peek == nullptr || IsInspectingForeignWorld())
        {
            return;
        }

        const FEntityListViewItemData Data = Tree.Get<FEntityListViewItemData>(Item);
        if (Data.FolderID != 0)
        {
            HandleOutlinerFolderDrop(Data.FolderID);
            return;
        }
        if (Peek->Kind != DragDrop::EPayloadKind::Entity)
        {
            AcceptContentBrowserPayload(Data.Entity, /*bAttachToTarget*/ true);
            return;
        }

        CWorld* SourceWorld = nullptr;
        ECS::FEntity Source = ECS::NullEntity;
        if (!DragDrop::AcceptEntity(&SourceWorld, &Source, Zone == ETreeDropZone::Onto) || SourceWorld != World || Source == Data.Entity)
        {
            return;
        }

        // Dragging one of several selected entities moves the whole selection.
        const TVector<ECS::FEntity> Dragged = GetComponentEditTargets(Source);
        FString Refusal;
        if (Zone == ETreeDropZone::Onto)
        {
            ReparentEntitiesTransacted(Dragged, Data.Entity, true, &Refusal);
        }
        else
        {
            ReorderEntitiesTransacted(Dragged, Data.Entity, Zone == ETreeDropZone::After, &Refusal);
        }
        if (!Refusal.IsEmpty())
        {
            ImGuiX::Notifications::NotifyError("{}", Refusal);
        }
    }

    void FSceneEditorTool::DrawInspectedEntityMenu(ECS::FEntity Entity)
    {
        const SNameComponent* Name = GetSceneRegistry().TryGet<ECS::Read<SNameComponent>>(Entity);
        if (Name == nullptr)
        {
            return;
        }

        ImGui::TextUnformatted(*Name->Name);
        ImGui::TextDisabled("In another world, so it can only be looked at.");
        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_IDENTIFIER " Copy Entity ID"))
        {
            ImGui::SetClipboardText(*Format("{}", Entity.Value));
        }
        DrawEntityStateMenuItems(Entity);
    }

    void FSceneEditorTool::DrawEntityStateMenuItems(ECS::FEntity Entity)
    {
        const ECS::FRegistry& Registry = GetSceneRegistry();

        const bool bHidden = Registry.HasAny<FHiddenInEditorTag>(Entity);
        if (ImGui::MenuItem(bHidden ? LE_ICON_EYE " Show in Editor" : LE_ICON_EYE_OFF " Hide in Editor"))
        {
            SetEntitiesHiddenInEditor(GetComponentEditTargets(Entity), !bHidden);
        }
        ImGuiX::TextTooltip("{}", "Only changes what the editor draws. The game still shows it.");

        const bool bDisabled = Registry.HasAny<SDisabledTag>(Entity);
        if (ImGui::MenuItem(bDisabled ? LE_ICON_POWER " Enable Entity" : LE_ICON_POWER " Disable Entity"))
        {
            SetEntitiesDisabled(GetComponentEditTargets(Entity), !bDisabled);
        }
        ImGuiX::TextTooltip("{}", "A disabled entity and its children do nothing in the game. Saved with the scene.");
    }

    void FSceneEditorTool::SetEntitiesHiddenInEditor(const TVector<ECS::FEntity>& Entities, bool bHidden)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        for (ECS::FEntity Entity : Entities)
        {
            if (!Registry.IsValid(Entity) || Registry.HasAny<FHiddenInEditorTag>(Entity) == bHidden)
            {
                continue;
            }
            if (bHidden)
            {
                Registry.Emplace<FHiddenInEditorTag>(Entity);
            }
            else
            {
                Registry.Remove<FHiddenInEditorTag>(Entity);
            }
        }
    }

    void FSceneEditorTool::ShowAllEntities()
    {
        TVector<ECS::FEntity> Hidden;
        for (ECS::FEntity Entity : GetSceneRegistry().View<FHiddenInEditorTag>())
        {
            Hidden.Add(Entity);
        }
        SetEntitiesHiddenInEditor(Hidden, false);
    }

    template<typename TTag>
    void FSceneEditorTool::SetEntitiesTagged(const TVector<ECS::FEntity>& Entities, bool bTagged, FName Label)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        TVector<ECS::FEntity> Changed;
        for (ECS::FEntity Entity : Entities)
        {
            if (Registry.IsValid(Entity) && Registry.HasAny<TTag>(Entity) != bTagged)
            {
                Changed.Add(Entity);
            }
        }
        if (Changed.IsEmpty())
        {
            return;
        }

        CStruct* Tag = TTag::StaticStruct();
        const bool bRecorded = !IsInspectingForeignWorld();
        if (bRecorded)
        {
            BeginComponentTransaction(Changed, Tag);
            RecordPrefabOverrideSnapshot(Changed);
        }

        // Noted in the prefab ledger, or the next refresh puts an instance back to what its prefab says.
        for (ECS::FEntity Entity : Changed)
        {
            if (bTagged)
            {
                Registry.Emplace<TTag>(Entity);
                CPrefab::NoteComponentAdded(Registry, Entity, Tag);
            }
            else
            {
                Registry.Remove<TTag>(Entity);
                CPrefab::NoteComponentRemoved(Registry, Entity, Tag);
            }
        }

        if (bRecorded)
        {
            EndTransaction(Label);
            MarkSceneEntitiesDirty(Changed);
        }
    }

    void FSceneEditorTool::SetEntitiesDisabled(const TVector<ECS::FEntity>& Entities, bool bDisabled)
    {
        SetEntitiesTagged<SDisabledTag>(Entities, bDisabled, bDisabled ? "Disable Entity" : "Enable Entity");
    }

    void FSceneEditorTool::SetEntityScriptsDisabled(const TVector<ECS::FEntity>& Entities, bool bDisabled)
    {
        TVector<ECS::FEntity> Scripted;
        for (ECS::FEntity Entity : Entities)
        {
            if (GetSceneRegistry().HasAny<SEntityScriptComponent>(Entity))
            {
                Scripted.Add(Entity);
            }
        }
        SetEntitiesTagged<SScriptDisabledTag>(Scripted, bDisabled, bDisabled ? "Disable Script" : "Enable Script");
    }

    void FSceneEditorTool::RequestDeleteEntities(const TVector<ECS::FEntity>& Entities)
    {
        if (Entities.IsEmpty() || RefuseForeignEdit())
        {
            return;
        }
        for (ECS::FEntity Entity : Entities)
        {
            if (GetSceneRegistry().IsValid(Entity) && CanDeleteEntity(Entity))
            {
                EntityDestroyRequests.Enqueue(Entity);
            }
        }
    }

    bool FSceneEditorTool::AreFolderContentsAll(uint32 FolderID, TFunctionRef<bool(ECS::FEntity)> Predicate) const
    {
        const SSceneFolderComponent* Folders = GetSceneFolders();
        if (Folders == nullptr)
        {
            return false;
        }

        TVector<uint32> FolderIDs;
        FolderIDs.Add(FolderID);
        Folders->CollectDescendants(FolderID, FolderIDs);

        // Stops at the first that fails, since this runs for every folder row on display.
        const ECS::FRegistry& Registry = GetSceneRegistry();
        bool bAny = false;
        for (uint32 ID : FolderIDs)
        {
            const SSceneFolder* Folder = Folders->Find(ID);
            for (int32 Index = 0; Folder != nullptr && Index < Folder->Entities.Num(); ++Index)
            {
                const ECS::FEntity Entity = Folder->Entities[Index];
                if (!Registry.IsValid(Entity))
                {
                    continue;
                }
                if (!Predicate(Entity))
                {
                    return false;
                }
                bAny = true;
            }
        }
        return bAny;
    }

    bool FSceneEditorTool::IsEntityListedBefore(ECS::FEntity A, ECS::FEntity B) const
    {
        const ECS::FRegistry& Registry = GetSceneRegistry();
        const SNameComponent* NameA = Registry.TryGet<ECS::Read<SNameComponent>>(A);
        const SNameComponent* NameB = Registry.TryGet<ECS::Read<SNameComponent>>(B);
        const int32 Order = NameA != nullptr && NameB != nullptr ? SceneOutlinerInternal::CompareNames(NameA->Name, NameB->Name) : 0;
        return Order != 0 ? Order < 0 : A < B;
    }

    bool FSceneEditorTool::IsOutlinerRowBefore(FTreeNodeID A, FTreeNodeID B)
    {
        const FEntityListViewItemData& RowA = Outliner.List.Get<FEntityListViewItemData>(A);
        const FEntityListViewItemData& RowB = Outliner.List.Get<FEntityListViewItemData>(B);
        if (RowA.FolderID == 0 && RowB.FolderID == 0)
        {
            return IsEntityListedBefore(RowA.Entity, RowB.Entity);
        }
        if (RowA.FolderID == 0 || RowB.FolderID == 0)
        {
            return RowA.FolderID != 0;
        }

        const SSceneFolderComponent* Folders = GetSceneFolders();
        const SSceneFolder* FolderA = Folders != nullptr ? Folders->Find(RowA.FolderID) : nullptr;
        const SSceneFolder* FolderB = Folders != nullptr ? Folders->Find(RowB.FolderID) : nullptr;
        const int32 Order = FolderA != nullptr && FolderB != nullptr ? SceneOutlinerInternal::CompareNames(FolderA->Name, FolderB->Name) : 0;
        return Order != 0 ? Order < 0 : RowA.FolderID < RowB.FolderID;
    }

    void FSceneEditorTool::PlaceOutlinerRows(const TVector<FTreeNodeID>& Rows)
    {
        THashMap<int32, TVector<FTreeNodeID>> RowsPerParent;
        for (FTreeNodeID Row : Rows)
        {
            if (!Outliner.List.IsValid(Row))
            {
                continue;
            }

            // A row joins its siblings last, which is where the scene puts a new child too.
            const FTreeNodeID Parent = Outliner.List.GetParentNode(Row);
            const bool bBelowEntity = Parent.IsValid() && Outliner.List.Get<FEntityListViewItemData>(Parent).FolderID == 0;
            if (!bBelowEntity || !SceneOutlinerInternal::IsManuallyOrdered())
            {
                RowsPerParent[Parent.Index].Add(Row);
            }
        }
        for (const auto& [Parent, Added] : RowsPerParent)
        {
            Outliner.List.SortInChildren(FTreeNodeID{ Parent }, Added, [this](FTreeNodeID A, FTreeNodeID B) { return IsOutlinerRowBefore(A, B); });
        }
    }

    bool FSceneEditorTool::ReparentEntitiesTransacted(const TVector<ECS::FEntity>& Entities, ECS::FEntity NewParent, bool bKeepWorldTransform, FString* OutRefusal)
    {
        TVector<ECS::FEntity> Movable = GatherMovableEntities(Entities, NewParent, OutRefusal);
        if (Movable.IsEmpty())
        {
            return false;
        }

        BeginRelationshipTransaction(Movable, NewParent);
        RecordSceneFolderSnapshot();
        for (ECS::FEntity Entity : Movable)
        {
            MoveUnderParent(Entity, NewParent, bKeepWorldTransform);
        }
        EndTransaction("Reparent");

        if (Movable.Num() > SceneOutlinerInternal::MaxRowsMovedSingly)
        {
            Outliner.List.MarkTreeDirty();
        }
        else
        {
            for (ECS::FEntity Entity : Movable)
            {
                ReparentEntityInOutliner(Entity);
            }
        }
        MarkSceneEntitiesDirty();
        MarkDetailsDirty();
        return true;
    }

    bool FSceneEditorTool::ReorderEntitiesTransacted(const TVector<ECS::FEntity>& Entities, ECS::FEntity Sibling, bool bAfter, FString* OutRefusal)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
        const ECS::FEntity Parent = Registry.IsValid(Sibling) ? Hierarchy.GetParent(Sibling) : ECS::NullEntity;
        if (Parent == ECS::NullEntity)
        {
            return false;
        }

        TVector<ECS::FEntity> Movable = GatherMovableEntities(Entities, Parent, OutRefusal);
        if (Movable.IsEmpty())
        {
            return false;
        }

        // The nearest sibling above the gap that stays where it is, or null when the gap is at the top.
        ECS::FEntity Above = bAfter ? Sibling : Hierarchy.GetPrevSibling(Sibling);
        while (!Above.IsNull() && Movable.Contains(Above))
        {
            Above = Hierarchy.GetPrevSibling(Above);
        }

        BeginRelationshipTransaction(Movable, Parent);
        RecordSceneFolderSnapshot();
        for (ECS::FEntity Entity : Movable)
        {
            MoveUnderParent(Entity, Parent, true);

            // AttachChild counts positions without the entity it moves.
            uint32 Position = 0;
            if (!Above.IsNull())
            {
                const uint32 AboveIndex = Hierarchy.GetSiblingIndex(Above);
                Position = AboveIndex + (Hierarchy.GetSiblingIndex(Entity) < AboveIndex ? 0 : 1);
            }
            Registry.AttachChild(Entity, Parent, Position);
            Above = Entity;
        }
        EndTransaction("Reorder");

        Outliner.List.MarkTreeDirty();
        MarkSceneEntitiesDirty();
        MarkDetailsDirty();
        return true;
    }

    TVector<ECS::FEntity> FSceneEditorTool::GatherMovableEntities(const TVector<ECS::FEntity>& Entities, ECS::FEntity NewParent, FString* OutRefusal)
    {
        TVector<ECS::FEntity> Movable;
        if (RefuseForeignEdit())
        {
            return Movable;
        }

        TVector<ECS::FEntity> Valid;
        for (ECS::FEntity Entity : Entities)
        {
            const FString Refusal = GetReparentRefusal(Entity, NewParent);
            if (Refusal.IsEmpty())
            {
                Valid.Add(Entity);
            }
            else if (OutRefusal != nullptr && OutRefusal->IsEmpty())
            {
                *OutRefusal = Refusal;
            }
        }

        // A child whose parent moves too goes along with it, rather than being pulled out beside it.
        const ECS::FHierarchy& Hierarchy = GetSceneRegistry().GetHierarchy();
        Movable = EditorEntityUtils::GatherHierarchyRoots(Hierarchy, Valid);

        // The selection has no order of its own, so the rows keep the one they are listed in.
        const ECS::FEntity OldParent = Movable.IsEmpty() ? ECS::NullEntity : Hierarchy.GetParent(Movable[0]);
        const bool bSiblings = !OldParent.IsNull() && Algo::AllOf(Movable, [&](ECS::FEntity Entity) { return Hierarchy.GetParent(Entity) == OldParent; });
        if (!bSiblings || !SceneOutlinerInternal::IsManuallyOrdered())
        {
            Algo::Sort(Movable, [this](ECS::FEntity A, ECS::FEntity B) { return IsEntityListedBefore(A, B); });
            return Movable;
        }

        THashSet<ECS::FEntity> Moving;
        for (ECS::FEntity Entity : Movable)
        {
            Moving.Add(Entity);
        }
        Movable.Reset();
        Hierarchy.ForEachChild(OldParent, [&](ECS::FEntity Child)
        {
            if (Moving.Contains(Child))
            {
                Movable.Add(Child);
            }
        });
        return Movable;
    }

    void FSceneEditorTool::MoveUnderParent(ECS::FEntity Entity, ECS::FEntity NewParent, bool bKeepWorldTransform)
    {
        ECS::Utils::ReparentEntity(GetSceneRegistry(), Entity, NewParent, bKeepWorldTransform);

        // An attached entity is shown under its parent, so its folder would be a hidden second home.
        if (NewParent != ECS::NullEntity)
        {
            if (SSceneFolderComponent* Folders = GetEditableSceneFolders())
            {
                Folders->RemoveEntity(Entity);
            }
            Outliner.EntityFolders.Remove(Entity);
        }
    }

    void FSceneEditorTool::BuildOutlinerPath(ECS::FEntity Entity)
    {
        const ECS::FHierarchy& Hierarchy = GetSceneRegistry().GetHierarchy();
        TVector<ECS::FEntity> Unbuilt;
        for (ECS::FEntity Cursor = Entity; !Cursor.IsNull() && !Outliner.EntityRows.Contains(Cursor); )
        {
            Cursor = Hierarchy.GetParent(Cursor);
            Unbuilt.Add(Cursor);
        }

        for (int32 Index = Unbuilt.Num() - 1; Index >= 0; --Index)
        {
            const FTreeNodeID* Row = Outliner.EntityRows.Find(Unbuilt[Index]);
            if (Row == nullptr)
            {
                return;
            }
            Outliner.List.BuildChildren(FTreeNodeID(*Row), Outliner.Context);
        }
    }

    void FSceneEditorTool::UpdateOutlinerSearch()
    {
        FEntityListFilterState& Search = Outliner.Filter;
        const FStringView Text(Search.FilterName.InputBuf);
        const bool bSameComponents = Search.QueriedComponents.Num() == Search.ComponentFilters.Num()
            && Algo::AllOf(Search.ComponentFilters, [&Search](const FName& Component) { return Search.QueriedComponents.Contains(Component); });
        if (Search.QueriedText.View() != Text || !bSameComponents)
        {
            Search.QueriedText = FString(Text);
            Search.QueriedComponents = Search.ComponentFilters;
            Search.Query = FOutlinerQuery(Text, Search.ComponentFilters);
            Search.NextScanTime = 0.0;

            // Folder names answer to the query alone, so they are filtered again even when no entity match changed.
            ++Outliner.Context.FilterVersion;
        }

        const bool bWasActive = Outliner.Context.bFilterActive;
        Outliner.Context.bFilterActive = !Search.Query.IsEmpty();
        if (!Outliner.Context.bFilterActive)
        {
            if (bWasActive)
            {
                Search.Found.Reset();
                Search.FoundSet.Reset();
                Search.NumWithRows = 0;
                RevealEntityInOutliner(LastSelectedEntity);
            }
            return;
        }

        const double Start = PlatformTime::Seconds();
        if (Start >= Search.NextScanTime)
        {
            const THashSet<ECS::FEntity> Warned = Search.Query.AsksForWarnings() ? FEntityWarnings::FindAll(GetSceneRegistry()) : THashSet<ECS::FEntity>();
            TVector<ECS::FEntity> Found = Search.Query.FindMatches(GetSceneRegistry(), Warned, [this](ECS::FEntity Entity) { return IsOutlinerEntityVisible(Entity); });
            if (Found.Num() != Search.Found.Num() || !Algo::Equal(Found, Search.Found))
            {
                Search.Found = Move(Found);
                Search.FoundSet.Reset();
                Search.FoundSet.Reserve(Search.Found.Num());
                for (ECS::FEntity Entity : Search.Found)
                {
                    Search.FoundSet.Add(Entity);
                }
                Search.NumWithRows = 0;
                ++Outliner.Context.FilterVersion;
            }

            const double Now = PlatformTime::Seconds();
            Search.NextScanTime = Now + Math::Max(SceneOutlinerInternal::SecondsBetweenScans, (Now - Start) * SceneOutlinerInternal::ScanCostMultiple);
        }

        constexpr int32 RowsPerClockCheck = 256;
        const double RowDeadline = PlatformTime::Seconds() + SceneOutlinerInternal::RowBudgetSeconds;
        while (Search.NumWithRows < Search.Found.Num())
        {
            BuildOutlinerPath(Search.Found[Search.NumWithRows]);
            if (++Search.NumWithRows % RowsPerClockCheck == 0 && PlatformTime::Seconds() >= RowDeadline)
            {
                break;
            }
        }
    }

    void FSceneEditorTool::DrawOutlinerStatusRow()
    {
        const ImGuiStyle& Style = ImGui::GetStyle();
        const float ButtonSize = ImGui::GetFrameHeight();
        const float ButtonsOffset = ImGui::GetContentRegionAvail().x - ButtonSize * 2.0f - Style.ItemSpacing.x - Style.FramePadding.x;

        const int32 ListedCount = CountOutlinerEntities();
        ImGui::AlignTextToFramePadding();
        if (Outliner.Context.bFilterActive)
        {
            ImGui::TextDisabled("%d of %d entities", Outliner.Filter.Found.Num(), ListedCount);
        }
        else
        {
            ImGui::TextDisabled("%d %s", ListedCount, ListedCount == 1 ? "entity" : "entities");
        }
        ImGui::SetItemTooltip("%d in the world, counting those hidden from the outliner.", GetSceneRegistry().NumEntities());

        const ECS::FSparseSet* HiddenStorage = GetSceneRegistry().FindStorage(ECS::GetComponentTypeID<FHiddenInEditorTag>());
        const int32 NumHidden = HiddenStorage != nullptr ? HiddenStorage->Num() : 0;
        if (NumHidden > 0)
        {
            ImGui::SameLine();
            if (ImGui::Button(*Format(LE_ICON_EYE_OFF " {}##ShowAll", NumHidden)))
            {
                ShowAllEntities();
            }
            ImGui::SetItemTooltip("Hidden in the editor. Click to show them all.");
        }

        ImGui::SameLine(ButtonsOffset);
        const bool bManual = SceneOutlinerInternal::IsManuallyOrdered();
        if (ImGuiX::IconButton(bManual ? LE_ICON_FORMAT_LIST_NUMBERED : LE_ICON_SORT_ALPHABETICAL_ASCENDING, "##Order",
            ImGui::GetColorU32(ImGuiCol_Text), ImVec2(ButtonSize, ButtonSize)))
        {
            GetMutableDefault<CSceneOutlinerSettings>()->bManualOrder = !bManual;
            Global::GConfig->SaveSettings(CSceneOutlinerSettings::StaticClass());
            Outliner.List.MarkTreeDirty();
        }
        ImGui::SetItemTooltip(bManual
            ? "Children are in the order the scene keeps them. Drag between two rows to move one there. Click to sort by name."
            : "Sorted by name. Click to list children in the order the scene keeps them, which dragging can change.");

        ImGui::SameLine();
        if (ImGuiX::IconButton(LE_ICON_REFRESH, "##Refresh", ImGui::GetColorU32(ImGuiCol_Text), ImVec2(ButtonSize, ButtonSize)))
        {
            Outliner.List.MarkTreeDirty();
        }
    }
}
