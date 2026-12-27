#include "PrefabEditorTool.h"
#include "World/ECS/Registry.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Components/EditorEntityTags.h"
#include "Config/Config.h"
#include "Core/Object/ObjectCore.h"
#include "Settings/EditorSettings.h"
#include "Core/Math/Math.h"
#include "UI/Tools/ContentBrowserEditorTool.h"
#include "UI/Tools/EditorToolContext.h"
#include "UI/Tools/EditorEntityUtils.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Package/Package.h"
#include "Core/Math/Math.h"
#include "Tools/ComponentVisualizers/ComponentVisualizer.h"
#include "Tools/PrimitiveManager/PrimitiveManager.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Properties/PropertyTable.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/DirtyComponent.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Scene/RenderScene/RenderScene.h"
#include "World/World.h"
#include "Containers/StringFormat.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/TransformUtils.h"


namespace Lumina
{
    FPrefabEditorTool::FPrefabEditorTool(IEditorToolContext* Context, CObject* InAsset)
        : FSceneEditorTool(Context, *InAsset->GetName(), InAsset, NewObject<CWorld>().Get())
    {
    }

    CPrefab* FPrefabEditorTool::GetPrefab() const
    {
        return Cast<CPrefab>(Asset.Get());
    }

    void FPrefabEditorTool::OnInitialize()
    {
        CreateToolWindow(OutlinerWindowName, [this](bool bFocused)
        {
            DrawVariantBanner();
            DrawOutliner(bFocused);
        });

        CreateToolWindow(PropertiesWindowName, [this](bool bFocused)
        {
            DrawDetailsPanel(bFocused);
        });

        CreateAssetExtensionsWindow();

        const CPrefabEditorSettings* Settings = GetDefault<CPrefabEditorSettings>();
        GizmoSettings.bSnap = Settings->bGizmoSnapEnabled;
        GizmoSettings.TranslateStep = Settings->GizmoSnapTranslate;
        GizmoSettings.RotateStepDegrees = Settings->GizmoSnapRotate;
        GizmoSettings.ScaleStep = Settings->GizmoSnapScale;
        CameraPreview.Scale  = Math::Clamp(Settings->CameraPreviewScale, 0.25f, 1.5f);

        RegisterEditorActions();
    }

    void FPrefabEditorTool::DrawOutlinerEntityMenu(ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (!Registry.IsValid(Entity))
        {
            return;
        }

        const bool bIsRoot = Entity == FindPrefabRoot();
        const TVector<ECS::FEntity> Targets = GetComponentEditTargets(Entity);

        if (ImGui::MenuItem("Copy Entity ID"))
        {
            ImGui::SetClipboardText(*Format("{}", Entity.Value));
        }

        DrawAddCollisionMenuItem(Entity);
        DrawEntityStateMenuItems(Entity);

        DrawPrefabInstanceMenuItems(Entity);

        // Everything but the root lives under it, so that is where an entity leaving its parent goes.
        const ECS::FEntity Root = FindPrefabRoot();
        const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity);
        if (Parent != ECS::NullEntity && Parent != Root && GetReparentRefusal(Entity, Root).IsEmpty() && ImGui::MenuItem("Unparent"))
        {
            BeginRelationshipTransaction({ Entity });
            ECS::Utils::ReparentEntity(Registry, Entity, Root);
            EndTransaction("Unparent");
            Outliner.List.MarkTreeDirty();
        }

        TVector<ECS::FEntity> Movable;
        Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
        {
            if (!bIsRoot && GetReparentRefusal(Child, Root).IsEmpty())
            {
                Movable.Add(Child);
            }
        });
        if (!Movable.IsEmpty() && ImGui::MenuItem("Detach Children"))
        {
            BeginRelationshipTransaction(Movable);
            for (ECS::FEntity Child : Movable)
            {
                ECS::Utils::ReparentEntity(Registry, Child, Root);
            }
            EndTransaction("Detach Children");
            Outliner.List.MarkTreeDirty();
        }

        if (CanDuplicateEntity(Entity) && ImGui::MenuItem(LE_ICON_CONTENT_DUPLICATE " Duplicate", "Ctrl+D"))
        {
            DuplicateAndSelect(Targets);
        }

        if (CanDeleteEntity(Entity) && ImGui::MenuItem(LE_ICON_DELETE " Delete", "Del"))
        {
            RequestDeleteEntities(Targets);
        }
    }

    FName FPrefabEditorTool::GetOutlinerRowKey(ECS::FEntity Entity) const
    {
        // The preview world is filled anew each time the prefab opens, and only the stable id carries over.
        const SPrefabComponent* Prefab = GetSceneRegistry().TryGet<ECS::Read<SPrefabComponent>>(Entity);
        return Prefab != nullptr ? Prefab->StableID : FName();
    }

    void FPrefabEditorTool::RegisterEditorActions()
    {
        RegisterSceneEditorActions();

        // Hotkeys are suppressed while right-mouse flying so W/E/R/Q act as fly keys, not mode switches.
        auto Hovered = [this]() { return ViewportPanel.bHovered && !EditorCamera.HasMouse(); };

        RegisterAction({"Frame All", "View", "Frame the camera on every prefab entity",
            FInputChord{ImGuiKey_Home}, [this]{ FrameAllEntities(); }, Hovered});

        RegisterAction({"Reset Transform", "Selection", "Reset the selected entities' local transform to identity",
            FInputChord{ImGuiKey_R, true, true}, [this]{ ResetSelectionTransform(); }, Hovered});
    }

    void FPrefabEditorTool::SetupWorldForTool()
    {
        FEditorTool::SetupWorldForTool();
        World->GetRenderSettings().bDrawBillboards = false;

        // A prefab is edited in its authored pose, so animation preview starts off and the toolbar turns it on.
        World->SetAnimatesWhilePaused(false);

        DirectionalLightEntity = World->ConstructEntity("PreviewLight");
        World->EmplaceComponent<FHideInSceneOutliner>(DirectionalLightEntity);
        World->EmplaceComponent<SDirectionalLightComponent>(DirectionalLightEntity);
        World->EmplaceComponent<SEnvironmentComponent>(DirectionalLightEntity);
        World->EmplaceComponent<SSkyLightComponent>(DirectionalLightEntity);
    }

    const char* FPrefabEditorTool::GetTitlebarIcon() const
    {
        const CPrefab* Prefab = GetPrefab();
        return (Prefab != nullptr && Prefab->IsVariant()) ? LE_ICON_SOURCE_BRANCH : LE_ICON_PACKAGE_VARIANT_CLOSED;
    }

    void FPrefabEditorTool::DrawVariantBanner()
    {
        CPrefab* Prefab = GetPrefab();
        if (Prefab == nullptr || !Prefab->IsVariant())
        {
            return;
        }

        // The ledger members are bare PROPERTY() and invisible, so only ParentPrefab shows, disabled.
        if (VariantPropertyTable == nullptr)
        {
            VariantPropertyTable = MakeUnique<FPropertyTable>();
            VariantPropertyTable->SetObject(Prefab, CPrefab::StaticClass());
            VariantPropertyTable->SetShowSearchBar(false);
        }

        ImGui::BeginDisabled(true);
        VariantPropertyTable->DrawTree(true);
        ImGui::EndDisabled();

        ImGui::Separator();
    }

    void FPrefabEditorTool::OnSceneLoaded()
    {
        if (const CPrefab* Prefab = GetPrefab())
        {
            LastOutsideChangeCount = Prefab->GetOutsideChangeCount();
        }

        LoadPrefabIntoPreviewWorld();
        LoadOpenOutlinerRows(GetScenePackage());
        Outliner.List.MarkTreeDirty();

        // Loading repopulates the registry, so nothing before this point is meaningful to undo into.
        ClearTransactionHistory();

        // Frames the loaded prefab so the camera is not dropped on origin when it sits away from zero.
        FrameAllEntities();
    }

    void FPrefabEditorTool::OnPostUndoRedo()
    {
        FSceneEditorTool::OnPostUndoRedo();

        // An undo after a save changes the document again, so the next save must not skip it.
        MarkSceneDirty();

        // The true-restore preserves handles but drops the (non-serialized) selection tags; re-stamp then rebuild the cache.
        ReapplySelectionTags();
        ResyncSelectionFromRegistry();

        // Component pointers in Details.Tables are stale after the registry serialize.
        Outliner.List.MarkTreeDirty();
        Details.bDirty = true;
        Details.Entity = ECS::NullEntity;

        // Undoing past a light changes whether the prefab lights itself, but the rig choice stays theirs.
        SyncPreviewLighting(false);
    }

    void FPrefabEditorTool::LoadPrefabIntoPreviewWorld()
    {
        CPrefab* Prefab = GetPrefab();
        if (Prefab == nullptr || World == nullptr)
        {
            return;
        }

        // Wipe any previously-loaded prefab entities (leave preview-only lights / floor / camera).
        ECS::FRegistry& WorldRegistry = World->GetEntityRegistry();
        TVector<ECS::FEntity> ToDestroy;
        WorldRegistry.View<SPrefabComponent>().ForEach([&](ECS::FEntity E, const SPrefabComponent&)
        {
            ToDestroy.Add(E);
        });
        for (ECS::FEntity E : ToDestroy)
        {
            if (WorldRegistry.IsValid(E))
            {
                ECS::Utils::DestroyEntityHierarchy(WorldRegistry, E);
            }
        }

        ClearSelectedEntities();

        // An empty prefab is seeded with a single root the user can edit.
        if (Prefab->Registry.NumEntities() == 0)
        {
            ECS::FEntity Root = WorldRegistry.Create();
            WorldRegistry.Emplace<SNameComponent>(Root).Name = FName("Root");
            WorldRegistry.Emplace<STransformComponent>(Root);
            WorldRegistry.Emplace<SPrefabComponent>(Root).StableID = ECS::Utils::NewStableID();
            SetSingleSelectedEntity(Root);
            return;
        }

        THashMap<ECS::FEntity, ECS::FEntity> Map;
        ECS::Utils::CopyEntities(Prefab->Registry, WorldRegistry, Map);

        // Auto-select the root so the property panel isn't empty on first load.
        const ECS::FEntity Root = FindPrefabRoot();
        if (Root != ECS::NullEntity)
        {
            SetSingleSelectedEntity(Root);
        }

        SyncPreviewLighting(true);
    }

    namespace PrefabEditorToolInternal
    {
        template<typename T>
        void SetComponentPresent(ECS::FRegistry& Registry, ECS::FEntity Entity, bool bPresent)
        {
            const bool bHas = Registry.HasAll<T>(Entity);
            if (bPresent && !bHas)
            {
                Registry.Emplace<T>(Entity);
            }
            else if (!bPresent && bHas)
            {
                Registry.Remove<T>(Entity);
            }
        }
    }

    void FPrefabEditorTool::SyncPreviewLighting(bool bResetToAuto)
    {
        if (World == nullptr || DirectionalLightEntity == ECS::NullEntity)
        {
            return;
        }

        ECS::FRegistry& WorldRegistry = World->GetEntityRegistry();
        if (!WorldRegistry.IsValid(DirectionalLightEntity))
        {
            return;
        }

        // Only what the prefab itself carries counts; the studio rig lives on its own non-prefab entity.
        bPrefabSuppliesLighting = false;
        WorldRegistry.View<SPrefabComponent>().ForEach([&](ECS::FEntity Entity, const SPrefabComponent&)
        {
            if (WorldRegistry.HasAny<SDirectionalLightComponent, SEnvironmentComponent, SSkyLightComponent>(Entity))
            {
                bPrefabSuppliesLighting = true;
            }
        });

        if (bResetToAuto)
        {
            bStudioLighting = !bPrefabSuppliesLighting;
        }

        PrefabEditorToolInternal::SetComponentPresent<SDirectionalLightComponent>(WorldRegistry, DirectionalLightEntity, bStudioLighting);
        PrefabEditorToolInternal::SetComponentPresent<SEnvironmentComponent>(WorldRegistry, DirectionalLightEntity, bStudioLighting);
        PrefabEditorToolInternal::SetComponentPresent<SSkyLightComponent>(WorldRegistry, DirectionalLightEntity, bStudioLighting);
    }

    void FPrefabEditorTool::CommitPreviewWorldToPrefab()
    {
        CPrefab* Prefab = GetPrefab();
        if (Prefab == nullptr || World == nullptr)
        {
            return;
        }

        ECS::FRegistry& WorldRegistry = World->GetEntityRegistry();

        // A copy of a nested prefab placed since the last save gets the ids a reload would give it.
        Prefab->SettleNestedCopies(WorldRegistry);

        // The preview world also holds preview-only lights, floor and camera that must not be captured.
        TVector<ECS::FEntity> PrefabEntities;
        WorldRegistry.View<SPrefabComponent>().ForEach([&](ECS::FEntity E, const SPrefabComponent&)
        {
            PrefabEntities.Add(E);
        });

        // Taken before the registry is replaced, so the save's refresh can tell which instance children never diverged.
        Prefab->CapturePreCommitState();

        // Replacing the registry frees what an open details panel points at, so the generation moves too.
        Prefab->MarkRegistryChanged();
        Prefab->Registry = ECS::FRegistry{};
        THashMap<ECS::FEntity, ECS::FEntity> SrcToDst;
        ECS::Utils::CopyEntities(WorldRegistry, Prefab->Registry, SrcToDst, &PrefabEntities, +[](uint32 ID) { return EditorEntityUtils::IsEditorOnlyComponent(ID); });

        // A variant persists only its divergence, so the registry is reduced to a delta before writing.
        Prefab->CaptureVariantDelta();
    }

    void FPrefabEditorTool::CommitScene()
    {
        CommitPreviewWorldToPrefab();
    }

    void FPrefabEditorTool::OnSave()
    {
        CPrefab* Prefab = GetPrefab();
        if (Prefab == nullptr || Prefab->GetPackage() == nullptr || !Prefab->GetPackage()->IsDirty())
        {
            return;
        }

        // Persist gizmo prefs alongside the asset save so they survive across editor sessions.
        PersistGizmoSettings();

        // Super commits the preview world into the prefab (CommitScene) then saves the package.
        Super::OnSave();

        if (Prefab->GetPackage()->IsDirty())
        {
            Prefab->ClearPreCommitState();
            return;
        }

        Prefab->PropagateEdit();
    }

    void FPrefabEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::Update(UpdateContext);

        // The preview world is a copy taken at load, so without this the editor shows pre-edit data.
        if (CPrefab* Prefab = GetPrefab())
        {
            const uint32 ChangeCount = Prefab->GetOutsideChangeCount();
            if (ChangeCount != LastOutsideChangeCount && IsUnsavedDocument())
            {
                if (!bSourceChangeDeferred)
                {
                    bSourceChangeDeferred = true;
                    ImGuiX::Notifications::NotifyInfo("A prefab '{0}' is built from changed. Your edits are kept, and the view refreshes after you save.", *Prefab->GetName());
                }
            }
            else if (ChangeCount != LastOutsideChangeCount)
            {
                LastOutsideChangeCount = ChangeCount;
                bSourceChangeDeferred = false;
                LoadPrefabIntoPreviewWorld();
                Outliner.List.MarkTreeDirty();
                ClearTransactionHistory();
            }
        }

        // Drive the selected-camera preview (shared with the world editor) before extract.
        UpdateCameraPreview();

        ProcessDestroyRequests();

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        EntityScripts::DebugDraw(Registry);

        const ECS::FEntity LastSelected = GetLastSelectedEntity();
        if (Registry.IsValid(LastSelected))
        {
            // RebuildPropertyTables sets Details.Entity + clears Details.bDirty internally.
            if (LastSelected != Details.Entity || Details.bDirty)
            {
                RebuildPropertyTables(LastSelected);
            }
        }
        else if (!Details.Tables.IsEmpty() || Details.Entity != ECS::NullEntity)
        {
            Details.Tables.Reset();
            Details.Entity = ECS::NullEntity;
            Details.bDirty = false;
        }

        // Drain queued reflected-component removals (the shared DrawComponentHeader pushes here).
        ProcessComponentEditRequests();

        Registry.View<FSelectedInEditorComponent>().ForEach([&](ECS::FEntity Entity)
        {
            if (Registry.IsValid(Entity))
            {
                EditorEntityUtils::DrawEntitySelectionBox(World.Get(), Entity, FColor::Green, 0.2f, 5.0f);
            }
        });
    }

    void FPrefabEditorTool::ProcessDestroyRequests()
    {
        if (EntityDestroyRequests.IsEmpty())
        {
            return;
        }

        bool bDestroyed = false;
        const ECS::FEntity Root = FindPrefabRoot();

        // Drained to a list first, since the command has to read them while they are still alive.
        TVector<ECS::FEntity> Doomed;
        while (!EntityDestroyRequests.IsEmpty())
        {
            Doomed.Add(EntityDestroyRequests.Peek());
            EntityDestroyRequests.Pop();
        }

        BeginDestroyTransaction(Doomed);

        for (ECS::FEntity Entity : Doomed)
        {
            if (Entity == ECS::NullEntity || !World->IsValidEntity(Entity))
            {
                continue;
            }

            // Don't allow destroying the prefab root; a prefab must have one.
            if (Entity == Root)
            {
                ImGuiX::Notifications::NotifyError("Cannot delete the prefab root entity.");
                continue;
            }

            // Drop selection links so the selection set doesn't carry stale entities into next frame.
            RemoveSelectedEntity(Entity);
            World->GetEntityRegistry().GetHierarchy().ForEachDescendant(Entity, [&](ECS::FEntity Desc)
            {
                RemoveSelectedEntity(Desc);
            });

            ECS::Utils::DestroyEntityHierarchy(World->GetEntityRegistry(), Entity);
            bDestroyed = true;
            Outliner.List.MarkTreeDirty();
            Asset->MarkPackageDirty();
        }

        if (bDestroyed)
        {
            EndTransaction("Delete Entity");
        }
        else
        {
            AbortTransaction();
        }
    }

    void FPrefabEditorTool::OnDeinitialize(const FUpdateContext& UpdateContext)
    {
        SaveOpenOutlinerRows(GetScenePackage());
        Details.Tables.Reset();
        SelectedEntities.Reset();
    }

    ECS::FEntity FPrefabEditorTool::FindPrefabRoot() const
    {
        if (World == nullptr)
        {
            return ECS::NullEntity;
        }

        ECS::FRegistry& WorldRegistry = World->GetEntityRegistry();
        ECS::FEntity Root = ECS::NullEntity;
        WorldRegistry.View<SPrefabComponent>().ForEach([&](ECS::FEntity E, const SPrefabComponent&)
        {
            if (Root != ECS::NullEntity) return;

            const ECS::FEntity Parent = WorldRegistry.GetHierarchy().GetParent(E);
            const bool bHasPrefabParent = Parent != ECS::NullEntity && WorldRegistry.HasAny<SPrefabComponent>(Parent);
            if (!bHasPrefabParent)
            {
                Root = E;
            }
        });
        return Root;
    }

    void FPrefabEditorTool::OnEntityCreatedInScene(ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();

        // Resolve the root BEFORE tagging the new entity, or it becomes a root candidate itself.
        const ECS::FEntity Root = FindPrefabRoot();

        Registry.Emplace<SPrefabComponent>(Entity).StableID = ECS::Utils::NewStableID();

        // One the spawn already parented, such as a drop onto a row, is inside the prefab already.
        if (Root != ECS::NullEntity && Root != Entity && Registry.GetHierarchy().GetParent(Entity) == ECS::NullEntity)
        {
            ECS::Utils::ReparentEntity(Registry, Entity, Root);
        }

        Outliner.List.MarkTreeDirty();
    }

    FTransform FPrefabEditorTool::GetNewEntitySpawnTransform() const
    {
        // New prefab entities parent under the root at identity, not at the editor camera.
        return FTransform();
    }

    bool FPrefabEditorTool::IsComponentHiddenInDetails(const CStruct* Type) const
    {
        // Hide tags (base) plus the prefab's internal bookkeeping component.
        return Super::IsComponentHiddenInDetails(Type) || (Type != nullptr && Type->GetName() == FName("SPrefabComponent"));
    }

    void FPrefabEditorTool::ResetSelectionTransform()
    {
        if (World == nullptr)
        {
            return;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();

        TInlineVector<ECS::FEntity, 64> Targets;
        Registry.View<FSelectedInEditorComponent>().ForEach([&](ECS::FEntity Selected)
        {
            if (Registry.IsValid(Selected))
            {
                Targets.Add(Selected);
            }
        });

        if (Targets.IsEmpty())
        {
            return;
        }

        TVector<ECS::FEntity, 0> TransactionTargets(Targets.begin(), Targets.end());
        BeginTransformTransaction(TransactionTargets);
        for (ECS::FEntity Entity : Targets)
        {
            if (STransformComponent* Transform = Registry.TryGet<STransformComponent>(Entity))
            {
                Transform->SetLocation(FVector3(0.0f));
                Transform->SetRotation(FQuat(1.0f, 0.0f, 0.0f, 0.0f));
                Transform->SetScale(FVector3(1.0f));
            }
        }
        EndTransaction("Reset Transform");
        Asset->MarkPackageDirty();
    }

    void FPrefabEditorTool::FrameAllEntities()
    {
        if (World == nullptr)
        {
            return;
        }

        const ECS::FEntity Root = FindPrefabRoot();
        if (Root == ECS::NullEntity)
        {
            return;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        FVector3 Center;
        float Radius;
        if (!EditorEntityUtils::ComputeFocusBoundsForEntity(Registry, Root, Center, Radius))
        {
            return;
        }

        if (!Registry.IsValid(EditorEntity))
        {
            return;
        }

        const SCameraComponent& Camera = Registry.Get<SCameraComponent>(EditorEntity);
        const float HalfFov  = Math::Radians(Camera.GetFOV() * 0.5f);
        const float Distance = (Radius / Math::Tan(Math::Max(HalfFov, Math::Radians(1.0f)))) * 1.5f;

        STransformComponent& EditorTransform = Registry.Get<STransformComponent>(EditorEntity);
        EditorTransform.SetLocation(Center - EditorTransform.GetForward() * Distance);
    }

    bool FPrefabEditorTool::IsOutlinerEntityVisible(ECS::FEntity Entity) const
    {
        // Only prefab-owned entities belong in the outliner; preview lights/floor/camera are hidden.
        return Super::IsOutlinerEntityVisible(Entity) && GetSceneRegistry().HasAny<SPrefabComponent>(Entity);
    }

    FString FPrefabEditorTool::GetReparentRefusal(ECS::FEntity Entity, ECS::FEntity NewParent)
    {
        // A prefab is single-rooted, so its root never moves and nothing else reaches the top level.
        if (Entity == FindPrefabRoot())
        {
            return "The prefab root stays the root, so it cannot be moved.";
        }
        if (NewParent == ECS::NullEntity)
        {
            return "A prefab keeps a single root, so its entities cannot move to the top level.";
        }

        return FSceneEditorTool::GetReparentRefusal(Entity, NewParent);
    }

    void FPrefabEditorTool::AdoptSpawnedSubtree(ECS::FEntity Root)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (!Registry.IsValid(Root))
        {
            return;
        }

        // Resolved before adopting, so the subtree being adopted can never become its own parent.
        const ECS::FEntity PrefabRoot = FindPrefabRoot();
        const bool bHasParent = Registry.GetHierarchy().GetParent(Root) != ECS::NullEntity;
        if (!bHasParent && PrefabRoot != ECS::NullEntity && PrefabRoot != Root)
        {
            ECS::Utils::ReparentEntity(Registry, Root, PrefabRoot);
        }

        // Only what carries SPrefabComponent is saved. A dropped prefab keeps its link too, which makes it a nested copy.
        auto Adopt = [&](ECS::FEntity Entity)
        {
            if (!Registry.HasAll<SPrefabComponent>(Entity))
            {
                Registry.Emplace<SPrefabComponent>(Entity).StableID = ECS::Utils::NewStableID();
            }
        };
        Adopt(Root);
        Registry.GetHierarchy().ForEachDescendant(Root, Adopt);
        Outliner.List.MarkTreeDirty();
    }

    FString FPrefabEditorTool::GetPrefabPlacementRefusal(const CPrefab& Prefab) const
    {
        const CPrefab* Edited = GetPrefab();
        if (Edited == nullptr || !Prefab.DependsOn(Edited))
        {
            return FString();
        }
        return &Prefab == Edited ? FString("A prefab cannot be placed inside itself.")
            : Format("'{}' is built from '{}', so it cannot be placed inside it.", Prefab.GetName(), Edited->GetName());
    }

    FString FPrefabEditorTool::GetPrefabDetachRefusal(ECS::FEntity InstanceRoot) const
    {
        const CPrefab* Edited = GetPrefab();
        CPrefab* Parent = Edited != nullptr ? Edited->ParentPrefab.Get() : nullptr;
        const SPrefabComponent* Node = GetSceneRegistry().TryGet<SPrefabComponent>(InstanceRoot);
        if (Parent == nullptr || Node == nullptr || Parent->FindEntityByStableID(Node->StableID) == ECS::NullEntity)
        {
            return FString();
        }
        return Format("This copy comes from the parent '{}'. Detach it there.", Parent->GetName());
    }

    void FPrefabEditorTool::HandlePrefabContentDrop(FStringView VirtualPath, ECS::FEntity DropTarget, bool bAttachToTarget, const FTransform* SpawnTransform)
    {
        const FAssetDataPtr Dropped = FAssetRegistry::Get().GetAssetByPath(VirtualPath);
        const CClass* DroppedClass = Dropped != nullptr ? FindObject<CClass>(Dropped->AssetClass) : nullptr;
        if (DroppedClass != nullptr && DroppedClass->IsChildOf(CPrefab::StaticClass()))
        {
            const TStrongObjectPtr<CPrefab> Nested = LoadObject<CPrefab>(Dropped->AssetGUID);
            if (const FString Refusal = Nested ? GetPrefabPlacementRefusal(*Nested) : FString(); !Refusal.IsEmpty())
            {
                ImGuiX::Notifications::NotifyError("{0}", *Refusal);
                return;
            }
        }

        // A drop on empty space spawns a root, which AdoptSpawnedSubtree below files under the prefab root.
        BeginTransaction();
        ECS::FEntity Spawned = HandleContentBrowserAssetDrop(VirtualPath, DropTarget, bAttachToTarget, SpawnTransform);
        if (Spawned != ECS::NullEntity && Spawned != DropTarget)
        {
            AdoptSpawnedSubtree(Spawned);
            EndTransaction("Drop Asset");
            Asset->MarkPackageDirty();
        }
        else if (Spawned == DropTarget && Spawned != ECS::NullEntity)
        {
            // Existing entity was modified in-place (e.g. material override applied to mesh slot).
            EndTransaction("Drop Asset");
            Asset->MarkPackageDirty();
            Details.bDirty = true;
        }
        else
        {
            AbortTransaction();
        }
    }

    ECS::FEntity FPrefabEditorTool::DuplicatePrefabEntity(ECS::FEntity Source)
    {
        if (Source == ECS::NullEntity || World == nullptr)
        {
            return ECS::NullEntity;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (!Registry.IsValid(Source))
        {
            return ECS::NullEntity;
        }

        ECS::FEntity NewEntity = ECS::NullEntity;
        World->DuplicateEntity(NewEntity, Source, &EditorEntityUtils::DefaultDuplicateFilter);

        if (NewEntity == ECS::NullEntity)
        {
            return ECS::NullEntity;
        }

        // The duplicate copies SPrefabComponent verbatim, which would collide on entity-pairing at save.
        auto FreshenStableID = [&](ECS::FEntity E)
        {
            if (SPrefabComponent* Prefab = Registry.TryGet<SPrefabComponent>(E))
            {
                Prefab->StableID = ECS::Utils::NewStableID();
            }
        };
        FreshenStableID(NewEntity);
        Registry.GetHierarchy().ForEachDescendant(NewEntity, FreshenStableID);

        // Re-parent under the source's parent (or the prefab root if it had none).
        ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Source);
        if (Parent == ECS::NullEntity)
        {
            Parent = FindPrefabRoot();
        }
        if (Parent != ECS::NullEntity && Parent != NewEntity)
        {
            ECS::Utils::ReparentEntity(Registry, NewEntity, Parent);
        }

        return NewEntity;
    }

    void FPrefabEditorTool::HandleOutlinerEmptyAreaDrop()
    {
        // A content-browser asset dropped on empty space spawns under the prefab root.
        AcceptContentBrowserPayload(ECS::NullEntity, /*bAttachToTarget*/ false);
    }

    bool FPrefabEditorTool::CanDeleteEntity(ECS::FEntity Entity) const
    {
        // The prefab root is structural and cannot be deleted.
        return Entity != FindPrefabRoot() && Super::CanDeleteEntity(Entity);
    }

    void FPrefabEditorTool::DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize)
    {
        SCameraComponent* CameraComponent = World->TryGetComponent<SCameraComponent>(EditorEntity);
        if (CameraComponent == nullptr)
        {
            return;
        }

        const ImVec2 ViewportOrigin = ViewportPanel.Min;

        DrawViewportDropTarget();

        // Selected-camera PiP (shared with the world editor); before the gizmo's early returns.
        DrawCameraPreviewOverlay(ViewportOrigin, ViewportSize);

        // Before picking, so a click on a handle is not also a click on what lies behind it.
        const bool bAltGrabsGizmo = HandleAltDragCopy(false);
        FVisualizerView View;
        View.SetFromCamera(*CameraComponent, ViewportOrigin, ViewportSize);
        const EGizmoPhase Phase = TickSelectionGizmo(Gizmo, View, bAltGrabsGizmo || !ShouldSuppressViewportClickInput());
        EditorCamera.SetGizmoHovered(Gizmo.OwnsMouse());
        if (Phase == EGizmoPhase::Dragged && GizmoDrag.HasMoved())
        {
            Asset->MarkPackageDirty();
        }

        // After the gizmo, which owns the mouse first whenever it is hovered or being dragged.
        DrawComponentVisualizerOverlay(ViewportOrigin, ViewportSize, *CameraComponent,
            !ShouldSuppressViewportClickInput() && !CameraPreview.bMouseOver && !Gizmo.OwnsMouse());

        // Selects the clicked entity itself, except inside a nested prefab, which is picked whole as a level does.
        if (ViewportPanel.bHovered)
        {
            IRenderScene* Renderer = World->GetRenderer();
            if (Renderer != nullptr)
            {
                const uint32 PickerWidth  = Renderer->GetRenderExtent().x;
                const uint32 PickerHeight = Renderer->GetRenderExtent().y;

                const ImVec2 WinPos = ImGui::GetWindowPos();
                const ImVec2 Mouse  = ImGui::GetMousePos();
                const float LocalX = Math::Clamp(Mouse.x - WinPos.x, 0.0f, ViewportSize.x - 1.0f);
                const float LocalY = Math::Clamp(Mouse.y - WinPos.y, 0.0f, ViewportSize.y - 1.0f);
                const uint32 TexX = static_cast<uint32>(LocalX * static_cast<float>(PickerWidth)  / ViewportSize.x);
                const uint32 TexY = static_cast<uint32>(LocalY * static_cast<float>(PickerHeight) / ViewportSize.y);

                // Publish the cursor so the renderer reads back the pixel under it.
                Renderer->SetPickerCursor(TexX, TexY, true);

                if (!Gizmo.OwnsMouse() && !CameraPreview.bMouseOver && !ShouldSuppressViewportClickInput()
                    && !AreVisualizersCapturingInput()
                    && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    ECS::FEntity Hit = Renderer->GetEntityAtPixel(TexX, TexY);
                    ECS::FRegistry& Registry = World->GetEntityRegistry();

                    // The preview floor and lights are scenery, so clicking them deselects rather than selects.
                    if (Hit == ECS::NullEntity || !Registry.IsValid(Hit) || !Registry.HasAny<SPrefabComponent>(Hit))
                    {
                        Hit = ECS::NullEntity;
                    }
                    else if (const ECS::FEntity Nested = CPrefab::FindInstanceRoot(Registry, Hit); Nested != ECS::NullEntity)
                    {
                        Hit = Nested;
                    }

                    if (ImGui::GetIO().KeyCtrl)
                    {
                        // Ctrl on empty space adds nothing; it must not wipe what is already selected.
                        if (Hit != ECS::NullEntity)
                        {
                            ToggleSelectedEntity(Hit);
                        }
                    }
                    else
                    {
                        SetSingleSelectedEntity(Hit);
                    }
                }
            }
        }
    }

    void FPrefabEditorTool::PersistGizmoSettings()
    {
        CPrefabEditorSettings* Settings = GetMutableDefault<CPrefabEditorSettings>();
        Settings->bGizmoSnapEnabled = GizmoSettings.bSnap;
        Settings->GizmoSnapTranslate = GizmoSettings.TranslateStep;
        Settings->GizmoSnapRotate = GizmoSettings.RotateStepDegrees;
        Settings->GizmoSnapScale = GizmoSettings.ScaleStep;
        Global::GConfig->SaveSettings(CPrefabEditorSettings::StaticClass());
    }

    void FPrefabEditorTool::PersistCameraPreviewScale()
    {
        CPrefabEditorSettings* Settings = GetMutableDefault<CPrefabEditorSettings>();
        Settings->CameraPreviewScale = CameraPreview.Scale;
        Global::GConfig->SaveSettings(CPrefabEditorSettings::StaticClass());
    }

    void FPrefabEditorTool::DrawHelpMenu()
    {
        DrawHelpTextRow("Authoring",
            "Build the prefab in this isolated preview world like you would a normal scene. "
            "Saving commits the entity hierarchy back to the prefab asset.");
        DrawHelpTextRow("Selection / Gizmo",
            "Same controls as the world editor: W/E/R for translate/rotate/scale, X for World/Local, "
            "Ctrl-click multi-select, F frames the selection.");
        DrawHelpTextRow("Components",
            "Add Component on a selected entity to attach. Drag an asset directly onto the entity row "
            "in the outliner for shortcut adds (e.g. drop a static mesh to add a SStaticMeshComponent).");
        DrawHelpTextRow("Dropping Prefabs",
            "Dropping another prefab in nests a linked copy of it, which follows later edits to that prefab. "
            "What you change on the copy is kept, and its right-click menu lists, applies or reverts those changes.");
        DrawHelpTextRow("Save",
            "Ctrl+S commits all entities, components and overrides to the prefab, then refreshes its "
            "placed copies in loaded worlds, its variants and the prefabs it is nested in.");
    }

    void FPrefabEditorTool::DrawToolMenu(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::DrawToolMenu(UpdateContext);

        if (ImGui::BeginMenu(LE_ICON_MOVE_RESIZE " Gizmo"))
        {
            DrawGizmoOperationCombo(GizmoSettings.Operation);

            const char* Modes[] = { "World", "Local" };
            int ModeIdx = GizmoSettings.Space == EGizmoSpace::World ? 0 : 1;
            if (ImGui::Combo("##GizmoMode", &ModeIdx, Modes, IM_ARRAYSIZE(Modes)))
            {
                GizmoSettings.Space = ModeIdx == 0 ? EGizmoSpace::World : EGizmoSpace::Local;
            }

            ImGui::Checkbox("Snap", &GizmoSettings.bSnap);
            ImGui::DragFloat("Translate Step", &GizmoSettings.TranslateStep, 0.01f, 0.001f, 100.0f);
            ImGui::DragFloat("Rotate Step (deg)", &GizmoSettings.RotateStepDegrees, 0.5f, 0.1f, 90.0f);
            ImGui::DragFloat("Scale Step", &GizmoSettings.ScaleStep, 0.01f, 0.001f, 10.0f);

            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu(LE_ICON_EYE " View"))
        {
            ImGui::Checkbox("World Grid", &bWorldGridEnabled);
            ImGui::Checkbox("Component Visualizers", &Visualizers.bVisible);
            ImGui::BeginDisabled(!Visualizers.bVisible);
            ImGui::Checkbox("Visualizers in Whole Hierarchy", &Visualizers.bWholeHierarchy);
            ImGui::SetItemTooltip("Draws every visualizer in the selected entity's tree, from its root down, not only the selection.");
            ImGui::EndDisabled();

            if (ImGui::Checkbox("Studio Lighting", &bStudioLighting))
            {
                SyncPreviewLighting(false);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip(bPrefabSuppliesLighting
                    ? "This prefab carries its own lighting, so the studio rig starts off.\n"
                      "Turning it on stacks a second sun and environment over the authored ones."
                    : "Preview-only directional light, environment and skylight.\n"
                      "Not part of the prefab.");
            }

            if (ImGui::MenuItem(LE_ICON_HOME " Frame All", "Home"))
            {
                FrameAllEntities();
            }
            if (ImGui::MenuItem(LE_ICON_TARGET " Focus Selection", "F"))
            {
                FocusViewportToEntity(GetLastSelectedEntity());
            }
            ImGui::EndMenu();
        }
    }

    void FPrefabEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        ImGuiID LeftDockID = 0, RightDockID = 0;
        SplitDockingLayoutLeftRight(InDockspaceID, 0.3f, LeftDockID, RightDockID);

        ImGuiID LeftOutlinerID = 0, LeftViewportID = 0;
        ImGui::DockBuilderSplitNode(LeftDockID, ImGuiDir_Left, 0.25f, &LeftOutlinerID, &LeftViewportID);

        ImGui::DockBuilderDockWindow(*GetToolWindowName(ViewportWindowName), LeftViewportID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(OutlinerWindowName), LeftOutlinerID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(PropertiesWindowName), RightDockID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(AssetExtensionsWindowName), RightDockID);
    }
}
