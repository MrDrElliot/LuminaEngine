#pragma once

#include "AssetEditors/AssetEditorTool.h"
#include "Containers/Queue.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "imgui.h"
#include "Tools/Gizmo/EntityGizmoDrag.h"
#include "Tools/Gizmo/TransformGizmo.h"
#include "OutlinerQuery.h"
#include "Scene/EntityWarnings.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Tools/UI/ImGui/Widgets/TreeListView.h"
#include "UI/Properties/PropertyEditContexts.h"
#include "World/ECS/Registry.h"

namespace Lumina::DragDrop
{
    struct FPayload;
}

namespace Lumina
{
    class IPropertyKeyer;
    class CComponentVisualizer;
    class CEntityScript;
    class CObject;
    class CPackage;
    class CPrefab;
    class CStaticMesh;
    class CStruct;
    class CWorld;
    class IRenderScene;
    struct FComponentClipboard;
    struct FPrefabInstanceChange;
    struct FPropertyChangedEvent;
    struct SSceneFolderComponent;
    struct SStaticMeshComponent;

    class EDITOR_API FSceneEditorTool : public FAssetEditorTool, public IComponentVisualizerHost
    {
        using Super = FAssetEditorTool;

    public:

        // The prefab path, editing a separate asset through a preview world.
        FSceneEditorTool(IEditorToolContext* Context, const FString& DisplayName, CObject* InAsset, CWorld* InWorld);

        // The world path, where the world itself is the document.
        FSceneEditorTool(IEditorToolContext* Context, const FString& DisplayName, CWorld* InWorld);

        ~FSceneEditorTool() override = default;

        NODISCARD FSceneEditorTool* AsSceneEditor() override { return this; }
        void OnScriptsReloaded(const Scripting::FScriptReload& Reload) override;
        void OnSave() override;

        NODISCARD CWorld* GetSceneWorld() const { return GetObservedWorld(); }
        NODISCARD ECS::FRegistry& GetSceneEntityRegistry() const { return GetSceneRegistry(); }

        // Mutations from outside the tool, so an agent edit lands on the same undo stack as a panel edit.
        void RunTransacted(FName Label, const TFunction<void()>& Mutate, TVector<ECS::FEntity> Edited = {});
        // Joins the open transaction, and is dropped when none is open.
        void RecordCommand(TUniquePtr<IUndoableCommand> Command) { GetTransactionManager().Record(Move(Command)); }
        void RunCreationTransacted(FName Label, const TFunction<void()>& Mutate);
        void RunDestroyTransacted(FName Label, const TVector<ECS::FEntity>& Doomed, const TFunction<void()>& Mutate);
        void RunComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType, const TFunction<void()>& Mutate);
        void RemoveComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType);
        void AddComponentTransacted(const TVector<ECS::FEntity>& Targets, CStruct* ComponentType) { ApplyAddComponentToTargets(Targets, ComponentType); }

        // Gives an entity made outside SpawnEntityTransacted the same setup, such as prefab membership.
        void AdoptCreatedEntity(ECS::FEntity Entity) { OnEntityCreatedInScene(Entity); }

        // Makes a spawned subtree belong to this scene as a content drop would, which in the prefab editor makes it part of the prefab.
        virtual void AdoptSpawnedSubtree(ECS::FEntity Root) {}

        // A copy of Source and its children as Duplicate makes it, such as with fresh prefab stable IDs.
        virtual ECS::FEntity DuplicateEntityForScene(ECS::FEntity Source);
        virtual bool CanDuplicateEntity(ECS::FEntity Entity) const;
        // The copies' roots, which end up selected, or empty when nothing could be copied.
        TVector<ECS::FEntity> DuplicateAndSelect(TSpan<const ECS::FEntity> Entities, FName Label = "Duplicate");

        // Alt pressed on the gizmo copies the selection first, so the drag moves the copies; true while Alt holds the gizmo.
        bool HandleAltDragCopy(bool bInputTaken);

        // One frame of a view's gizmo over the selection, moving it as one undo step. Adjust may change a move before it lands.
        EGizmoPhase TickSelectionGizmo(FTransformGizmo& ViewGizmo, const FVisualizerView& View, bool bEnabled,
                                       const FVector3& CameraRide = FVector3(0.0f), const TFunction<void(FGizmoDelta&)>& Adjust = {});

        // Commits the open drag as it stands, whichever view it is in, for when that view can no longer finish it.
        virtual void EndGizmoDrag();

        // Why Prefab cannot be placed in this scene, or empty when it can. A prefab open for editing cannot hold itself.
        NODISCARD virtual FString GetPrefabPlacementRefusal(const CPrefab& Prefab) const;
        // Why a placed copy cannot be unlinked here, or empty when it can.
        NODISCARD virtual FString GetPrefabDetachRefusal(ECS::FEntity InstanceRoot) const;

        // Each works on a placed prefab copy as one undo step, and is false with a reason when it could not.
        bool ResyncPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError);
        bool DetachPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError);
        bool RevertPrefabChanges(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes, FString& OutError);
        // Saves the prefab too, and an undo leaves the older prefab unsaved.
        bool ApplyPrefabChanges(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes, FString& OutError);

        void SelectEntities(const TVector<ECS::FEntity>& Entities);
        void RevealEntityInOutliner(ECS::FEntity Entity);

        // Why Entity cannot move under NewParent, or empty when it can; a null parent means the top level.
        NODISCARD virtual FString GetReparentRefusal(ECS::FEntity Entity, ECS::FEntity NewParent);
        bool ReparentEntityTransacted(ECS::FEntity Entity, ECS::FEntity NewParent, bool bKeepWorldTransform = true, FString* OutRefusal = nullptr);

        // Moves those that can go in one undo step, false when none can. OutRefusal tells why the first one left behind stayed.
        bool ReparentEntitiesTransacted(const TVector<ECS::FEntity>& Entities, ECS::FEntity NewParent, bool bKeepWorldTransform = true, FString* OutRefusal = nullptr);

        // The same, but to right before or after Sibling among the children of its parent, which it must have.
        bool ReorderEntitiesTransacted(const TVector<ECS::FEntity>& Entities, ECS::FEntity Sibling, bool bAfter, FString* OutRefusal = nullptr);

        // Called from the viewport overlay once the gizmo has had the mouse.
        void DrawComponentVisualizerOverlay(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize, const SCameraComponent& Camera, bool bAllowInput);
        NODISCARD bool AreVisualizersCapturingInput() const { return VisualizerInteraction.bCapturedInput; }
        NODISCARD bool HasVisualizerSubSelection() const;
        void BeginVisualizerTransaction(ECS::FEntity Entity, CStruct* ComponentType) override;
        void EndVisualizerTransaction(FName Label) override;
        void MarkVisualizerSceneDirty(ECS::FEntity Entity) override;

        // Public so a subclass can bind them on its registry through &FSceneEditorTool::On..., which protected access blocks.
        void OnOutlinerEntityConstructed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnOutlinerEntityDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);

    protected:

        struct FVisualizerBinding
        {
            ECS::FSparseSet*        Storage = nullptr;
            CComponentVisualizer*   Visualizer = nullptr;
            CStruct*                ComponentType = nullptr;
        };

        struct FEntityListViewItemData
        {
            ECS::FEntity    Entity = ECS::NullEntity;
            uint32          FolderID = 0;
        };

        struct FEntityListFilterState
        {
            ImGuiTextFilter         FilterName;
            TVector<FName>          ComponentFilters;

            // What Query was made from, to tell when either filter above changed.
            FString                 QueriedText;
            TVector<FName>          QueriedComponents;
            FOutlinerQuery          Query;

            TVector<ECS::FEntity>   Found;
            THashSet<ECS::FEntity>  FoundSet;
            double                  NextScanTime = 0.0;

            // How many of Found are known to have a row, since rows below closed ones are built over several frames.
            int32                   NumWithRows = 0;
        };

        // The order of the buttons at the end of an outliner row.
        enum EOutlinerToggle : uint8
        {
            OutlinerToggle_Warning,
            OutlinerToggle_Enabled,
            OutlinerToggle_Script,
            OutlinerToggle_Visible,
        };

        struct FComponentDestroyRequest
        {
            const CStruct*  Type = nullptr;
            ECS::FEntity    EntityID = ECS::NullEntity;
        };

        // By name, since a script reload can replace the function before the press is run.
        struct FScriptButtonRequest
        {
            ECS::FEntity                    Entity = ECS::NullEntity;
            TStrongObjectPtr<CEntityScript> Script;
            FName                           Button;
        };

        // A table edits component memory in place, so the instances it was built over are kept to tell when they move.
        struct FComponentTableEntry
        {
            TUniquePtr<FPropertyTable>  Table;
            const CStruct*              ReflectedType = nullptr;
            FString                     Title;
            void*                       Instance = nullptr;
            TVector<void*>              OtherInstances;
            float                       LastDrawnHeight = 0.0f;
            bool                        bShowsKeys = false;
        };

        struct FPropertyKeyRequest
        {
            ECS::FEntity                Entity = ECS::NullEntity;
            const CStruct*              Component = nullptr;
            FString                     Path;
        };

        struct FOutliner
        {
            FTreeListView                       List;
            FTreeListViewContext                Context;
            FEntityListFilterState              Filter;

            THashMap<ECS::FEntity, FTreeNodeID> EntityRows;
            THashMap<uint32, FTreeNodeID>       FolderRows;
            THashMap<ECS::FEntity, uint32>      EntityFolders;

            TVector<ECS::FEntity>               PendingAdds;
            TVector<ECS::FEntity>               PendingExpanders;

            // Removed in one batch at the next flush, since a streaming burst destroys thousands.
            TVector<ECS::FEntity>               PendingRemovals;
            TVector<ECS::FEntity>               PendingFolderRemovals;

            FEntityWarnings                     Warnings;

            // Hidden through an undo, which recreates entities without the tags that are not saved.
            TVector<ECS::FEntity>               HiddenThroughRestore;

            // A freshly created folder, whose row enters inline rename on the next draw.
            uint32                              PendingFolderRename = 0;
            bool                                bActive = false;
        };

        // The live preview of what a drag over the viewport would place.
        struct FPlacement
        {
            ECS::FEntity                        Root = ECS::NullEntity;
            CObject*                            Asset = nullptr;
            TVector<ECS::FEntity>               Entities;
            float                               YawDegrees = 0.0f;
            float                               Scale = 1.0f;

            // Smooth trackpads report fractions of a notch, kept here until they add up to one.
            float                               WheelCarry = 0.0f;
            bool                                bScaling = false;
            bool                                bAttempted = false;

            // The renderer's copy of the scene from before the preview existed, which the placement reads under it.
            bool                                bSnapshotRequested = false;
        };

        // One details panel, the property tables of its entity's components.
        struct FDetails
        {
            TVector<FComponentTableEntry>       Tables;
            ECS::FEntity                        Entity = ECS::NullEntity;
            // The rest of the selection, which an edit here is copied to. Empty while the panel is locked.
            TVector<ECS::FEntity>               OtherEntities;
            ImGuiTextFilter                     Filter;
            bool                                bOnlyChanged = false;
            bool                                bDirty = false;
            // Stays on Entity whatever is selected.
            bool                                bLocked = false;

            // The floating window this panel fills and its number, or null for the docked one.
            FToolWindow*                        Window = nullptr;
            int32                               WindowNumber = 0;

            // A prefab refresh rewrites an instance's components and replaces the baselines its reset-to-prefab points into.
            uint32                              PrefabGeneration = 0;
        };

        // The picture in the viewport's corner of what the selected camera sees.
        struct FCameraPreview
        {
            static constexpr uint32             kWidth = 720;
            static constexpr uint32             kHeight = 405;

            IRenderScene*                       Scene = nullptr;
            int32                               Handle = -1;
            float                               Scale = 0.6f;
            bool                                bActive = false;
            bool                                bResizing = false;

            // Last frame's grip hover or drag, which keeps a resize from falling through to viewport picking.
            bool                                bMouseOver = false;
        };

        virtual void OnSceneLoaded() {}

        // Writes the editing surface back into the asset; the world editor edits in place, the prefab editor commits its preview world.
        virtual void CommitScene() {}

        virtual CPackage* GetScenePackage() const;
        virtual void OnSelectionChanged() {}
        NODISCARD virtual bool SupportsSceneFolders() const { return false; }

        // Base shows named entities not tagged FHideInSceneOutliner; the prefab editor also requires prefab membership.
        virtual bool IsOutlinerEntityVisible(ECS::FEntity Entity) const;

        // A row between the outliner's search bar and its tree, where the world editor picks a networked world.
        virtual void DrawOutlinerWorldSelector() {}

        virtual void HandleOutlinerEmptyAreaDrop() {}
        virtual void HandleOutlinerFolderDrop(uint32 FolderID) {}
        virtual void DrawOutlinerEntityMenu(ECS::FEntity Entity) {}

        // An id for Entity's row that outlives the session, which prefab entities keep elsewhere than level ones.
        NODISCARD virtual FName GetOutlinerRowKey(ECS::FEntity Entity) const;
        virtual void HandlePrefabContentDrop(FStringView VirtualPath, ECS::FEntity DropTarget, bool bAttachToTarget, const FTransform* SpawnTransform = nullptr) {}

        // Attaches the script a .cs file declares to DropTarget, or to a new entity when there is none.
        virtual void HandleScriptSourceDrop(FStringView VirtualPath, ECS::FEntity DropTarget);

        virtual void OnDropSpawnedEntity(ECS::FEntity Entity) {}
        virtual bool IsComponentHiddenInDetails(const CStruct* Type) const;
        virtual void OnEntityCreatedInScene(ECS::FEntity Entity) {}
        virtual FTransform GetNewEntitySpawnTransform() const;
        virtual bool CanDeleteEntity(ECS::FEntity Entity) const;
        virtual void PersistGizmoSettings() {}
        virtual void PersistCameraPreviewScale() {}
        virtual bool AllowCameraPreview() const { return true; }
        virtual bool IsViewportPlaying() const { return false; }
        virtual void DrawViewportToolbarPlayControls(float ButtonSize) {}
        virtual void DrawViewportToolbarModeSelector(float ButtonSize) {}

        void OnAssetLoadFinished() final;
        void EndFrame() override;
        void DrawViewportToolbar(const FUpdateContext& UpdateContext) override;
        NODISCARD bool DrawsViewModeInViewportToolbar() const override { return true; }

        void MarkSceneDirty();

        // Records Entities as edited in a world saved in place, whose transactions already mark theirs, or dirties the package of a scene saved elsewhere such as a prefab.
        void MarkSceneEntitiesDirty(TSpan<const ECS::FEntity> Entities = {});

        // The world the outliner, details and selection inspect, which the world editor can point at another live world.
        NODISCARD CWorld* GetObservedWorld() const { return ObservedWorld != nullptr ? ObservedWorld : World.Get(); }
        NODISCARD bool IsInspectingForeignWorld() const { return ObservedWorld != nullptr && ObservedWorld != World.Get(); }
        NODISCARD ECS::FRegistry& GetSceneRegistry() const;

        void SetSingleSelectedEntity(ECS::FEntity Entity);
        void AddSelectedEntity(ECS::FEntity Entity);
        void RemoveSelectedEntity(ECS::FEntity Entity);
        void ToggleSelectedEntity(ECS::FEntity Entity);
        void ClearSelectedEntities();

        // Null safe, since teardown runs after the world is gone.
        void ResetSelectionState();

        // Rebuilds the selection from the registry tags, after an undo or a world swap.
        void ResyncSelectionFromRegistry();

        // Restamps the unserialized selection tags from the CPU set, since a true restore keeps handles but drops tags.
        void ReapplySelectionTags();

        NODISCARD bool IsEntitySelected(ECS::FEntity Entity) const { return SelectedEntities.Contains(Entity); }
        NODISCARD const THashSet<ECS::FEntity>& GetSelectedEntities() const { return SelectedEntities; }
        NODISCARD ECS::FEntity GetLastSelectedEntity() const { return LastSelectedEntity; }

        // bInteractiveOnly drops the visualizers that have no main-thread pass.
        void GatherVisualizerBindings(TVector<FVisualizerBinding>& OutBindings, bool bInteractiveOnly);
        void GatherVisualizerEntities(TVector<ECS::FEntity>& OutEntities);

        // Grows the selection into what the wireframe pass draws, its children or with Visualizers.bWholeHierarchy every tree it is in.
        void ExpandVisualizerEntities(TVector<ECS::FEntity>& InOutEntities);

        // A world other than the tool's own is only looked at, so nothing done to it is recorded.
        NODISCARD bool CanTransact() const override { return !IsInspectingForeignWorld() && Super::CanTransact(); }

        // True, after telling the user, when the outliner shows a world the tool does not edit.
        NODISCARD bool RefuseForeignEdit() const;

        void FocusViewportToEntity(ECS::FEntity Entity) override;
        void OnPreUndoRedo() override;
        void OnPostUndoRedo() override;

        void SetupOutliner();

        // Forgets every row but not which were open, for when the world behind the outliner changes.
        void ResetOutliner();

        // The tree is only asked for what is open, which settles its record of it.
        void SaveOpenOutlinerRows(const CPackage* Scene);
        void LoadOpenOutlinerRows(const CPackage* Scene);
        NODISCARD uint64 GetOutlinerRowHash(ECS::FEntity Entity) const;
        NODISCARD static uint64 GetFolderRowHash(uint32 FolderID) { return (0xF01DE4ull << 32) | FolderID; }

        // What is set up wrong on an entity of the scene being edited, and nothing in a world being played.
        NODISCARD const TVector<FEntityWarning>& GetEntityWarnings(ECS::FEntity Entity);

        // The problems of one component, drawn under its header.
        void DrawComponentWarnings(const CStruct* Component, ECS::FEntity Entity);

        void PrepareOutlinerRow(FTreeListView& Tree, FTreeNodeID Item);
        void HandleOutlinerDrop(FTreeListView& Tree, FTreeNodeID Item, ETreeDropZone Zone);
        void DrawInspectedEntityMenu(ECS::FEntity Entity);

        // By name, reading numbers in it as numbers.
        NODISCARD bool IsEntityListedBefore(ECS::FEntity A, ECS::FEntity B) const;
        NODISCARD bool IsOutlinerRowBefore(FTreeNodeID A, FTreeNodeID B);

        // Moves rows just added or renamed to their place among their siblings.
        void PlaceOutlinerRows(const TVector<FTreeNodeID>& Rows);

        // Creates the rows down to Entity's own without opening any of them.
        void BuildOutlinerPath(ECS::FEntity Entity);

        void UpdateOutlinerSearch();
        void DrawOutlinerStatusRow();

        // The menu entries for hiding and disabling, which act on the whole selection when Entity is in it.
        void DrawEntityStateMenuItems(ECS::FEntity Entity);

        // Only in the editor, for as long as the scene is open. The game never sees it.
        void SetEntitiesHiddenInEditor(const TVector<ECS::FEntity>& Entities, bool bHidden);
        void ShowAllEntities();

        // Saved with the scene, and what the game starts with.
        void SetEntitiesDisabled(const TVector<ECS::FEntity>& Entities, bool bDisabled);
        void SetEntityScriptsDisabled(const TVector<ECS::FEntity>& Entities, bool bDisabled);

        template<typename TTag>
        void SetEntitiesTagged(const TVector<ECS::FEntity>& Entities, bool bTagged, FName Label);

        // Those that can move under NewParent, without any whose ancestor moves too, in the order they are listed.
        NODISCARD TVector<ECS::FEntity> GatherMovableEntities(const TVector<ECS::FEntity>& Entities, ECS::FEntity NewParent, FString* OutRefusal);
        void MoveUnderParent(ECS::FEntity Entity, ECS::FEntity NewParent, bool bKeepWorldTransform);

        // Queues those that may be deleted.
        void RequestDeleteEntities(const TVector<ECS::FEntity>& Entities);

        void RebuildSceneOutliner(FTreeListView& Tree);
        FTreeNodeID AddEntityToOutliner(ECS::FEntity Entity);

        // Built on first hover, since the component scan behind a row's tooltip is expensive.
        void BuildEntityTooltip(ECS::FEntity Entity, FTreeNodeDisplay& Display);

        void RemoveEntityFromOutliner(ECS::FEntity Entity);
        void ReparentEntityInOutliner(ECS::FEntity Entity);
        void RefreshOutlinerExpander(ECS::FEntity Entity);
        void BuildEntityChildren(FTreeListView& Tree, FTreeNodeID Item);
        void FlushOutlinerPending();
        void FlushOutlinerRemovals();
        void SyncOutlinerRowSelection(ECS::FEntity Entity, bool bSelected);
        void DrawOutliner(bool bFocused);
        void DrawFilterOptions();
        NODISCARD int32 CountOutlinerEntities() const;
        // Adds to Targets, the first of which the menu was opened on, or creates an entity when there are none.
        void DrawAddToEntityOrWorldPopup(const TVector<ECS::FEntity>& Targets = {});

        // The folder table lives on the world's singleton entity, which the outliner hides.
        NODISCARD const SSceneFolderComponent* GetSceneFolders() const;
        NODISCARD SSceneFolderComponent* GetEditableSceneFolders() const;
        NODISCARD ECS::FEntity GetSceneFolderOwner() const;
        NODISCARD uint32 GetEntityFolderID(ECS::FEntity Entity) const;
        NODISCARD FTreeNodeID FindFolderNode(uint32 FolderID) const;
        NODISCARD FString GetFolderPath(uint32 FolderID) const;
        NODISCARD FName MakeUniqueFolderName(uint32 ParentID) const;
        void BuildFolderNodes(FTreeListView& Tree);
        void CollectFolderEntities(uint32 FolderID, TVector<ECS::FEntity>& OutEntities, bool bRecursive) const;
        uint32 CreateSceneFolder(const FName& Name, uint32 ParentID);
        void RenameSceneFolder(uint32 FolderID, FStringView NewName);
        void DeleteSceneFolder(uint32 FolderID, bool bDeleteContents);
        void MoveFolderIntoFolder(uint32 FolderID, uint32 NewParentID);

        // Folder 0 unfiles the entities, and any parented to another entity are detached first.
        void MoveEntitiesToFolder(const TVector<ECS::FEntity>& Entities, uint32 FolderID);

        void SelectFolderContents(uint32 FolderID);
        // True for a folder with entities in it or in its subfolders, all of which pass.
        NODISCARD bool AreFolderContentsAll(uint32 FolderID, TFunctionRef<bool(ECS::FEntity)> Predicate) const;
        void DrawFolderContextMenu(uint32 FolderID);
        void DrawMoveToFolderMenuItems(const TVector<ECS::FEntity>& Entities);
        void DrawNewFolderButton(float ButtonSize);
        void BeginFolderTransaction();
        void RecordSceneFolderSnapshot();
        void PrunePendingFolderRemovals();
        void BeginDestroyTransaction(const TVector<ECS::FEntity>& Doomed) override;
        void EndTransaction(FName Name) override;

        void AcceptContentBrowserPayload(ECS::FEntity DropTarget, bool bAttachToTarget);

        // The viewport as one drop target, moving a live preview of what a drag places; true while a drag hovers it.
        bool DrawViewportDropTarget();

        void HandleNewEntityDrop(const DragDrop::FPayload& Payload, ECS::FEntity DropTarget, bool bAttachToTarget, const FTransform* SpawnTransform = nullptr);
        void DecorateNewEntity(const DragDrop::FPayload& Payload, ECS::FEntity Entity);

        // An untransacted preview of what Payload places, replaced by a transacted drop on release.
        void SpawnPlacementPreview(const DragDrop::FPayload& Payload);
        void DestroyPlacementPreview();

        // Tab switches the wheel between turning and scaling the placement preview, Ctrl taking coarser steps.
        void HandlePlacementInput();

        void DrawPlacementAdjustment(const FViewportHit& Hit) const;
        NODISCARD FQuat GetPlacementRotation() const;

        void RebuildPropertyTables(FDetails& Panel, ECS::FEntity Entity);

        // False once any table's component moved or went, as a swap remove from another entity does to it.
        NODISCARD bool AreDetailsTablesCurrent(const FDetails& Panel) const;

        // The entity the panel is locked to, otherwise the last selected one. Null when it is gone.
        NODISCARD ECS::FEntity GetDetailsEntity(const FDetails& Panel) const;
        NODISCARD static TVector<ECS::FEntity> GetDetailsTargets(const FDetails& Panel);

        // Every panel rebuilds its tables before it next draws, without touching the old ones.
        void MarkDetailsDirty();
        // Empties and unlocks every panel, for a world whose entity handles no longer mean anything.
        void DropDetails();

        struct FDetailsWindowRequest
        {
            ECS::FEntity Entity = ECS::NullEntity;
            ImRect       Beside;
        };

        // Opens a floating panel locked to the entity before the next frame draws.
        void RequestDetailsWindow(const FDetailsWindowRequest& Request) { DetailsWindowRequest = Request; }
        void ProcessDetailsWindows();
        NODISCARD FName MakeDetailsWindowName(const FDetails& Panel) const;

        void DrawDetailsPanel(FDetails& Panel);
        void DrawEntityProperties(FDetails& Panel);
        void DrawComponentList(FDetails& Panel);

        // One search box over the whole panel, matching a component by title and otherwise filtering into its table.
        void DrawComponentSearchBar(FDetails& Panel);

        void DrawComponentHeader(FDetails& Panel, FComponentTableEntry& Entry);
        void DrawStaticMeshCollisionHint(ECS::FEntity Entity, const SStaticMeshComponent& MeshComponent);
        void DrawAddCollisionMenuItem(ECS::FEntity Entity);
        void AddMeshCollisionTransacted(const TVector<ECS::FEntity>& Entities);

        // Null when nothing is copied, or it is a type only the editor adds and a target has none.
        NODISCARD const FComponentClipboard* GetPasteableComponent(const TVector<ECS::FEntity>& Targets) const;
        // Gives each target the copied values, and the component first where it has none, as one undo step.
        void PasteComponent(const FComponentClipboard& Clipboard, const TVector<ECS::FEntity>& Targets);
        void DrawPasteComponentMenuItem(ECS::FEntity Entity);

        void BuildSocketPickerData(ECS::FEntity Entity, FSocketEditContext& Out);

        void RemoveComponent(ECS::FEntity Entity, const CStruct* ComponentType);

        void ProcessComponentEditRequests();

        void ProvidePropertyContexts();

        // Runs the script buttons pressed since the last frame, each as one undo step over the whole level.
        void ProcessScriptButtonRequests();

        // Keyed after the panel is drawn, since a sequence rebinding may add and destroy entities.
        virtual IPropertyKeyer* GetPropertyKeyer() const { return nullptr; }
        void SyncKeyControls(FDetails& Panel);
        void DrawKeyControl(ECS::FEntity Entity, const CStruct* Component, FStringView Path);
        void ProcessPropertyKeyRequests();

        void OnPostPropertyChangeEvent(const FDetails& Panel, const FPropertyChangedEvent& Event);
        void RecordPrefabOverrideSnapshot(const TVector<ECS::FEntity>& Entities);

        // What can be done with the placed prefab copy Entity belongs to, shared by every entity menu. Nothing for a plain entity.
        void DrawPrefabInstanceMenuItems(ECS::FEntity Entity);
        void DrawPrefabChangesMenu(ECS::FEntity InstanceRoot, bool bEditable);
        void ApplyPrefabChangesFromMenu(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes);
        NODISCARD TStrongObjectPtr<CPrefab> GetEditablePrefabSource(ECS::FEntity InstanceRoot, FString& OutError) const;
        void OnPrefabInstanceRewritten();

        void PushRenameEntityModal(ECS::FEntity Entity);
        void RenameEntityTransacted(ECS::FEntity Entity, FStringView NewName);
        void PushAddTagModal(ECS::FEntity Entity);
        void DrawTagSection(ECS::FEntity Entity);

        // Wraps the transaction, the creation hook, selection and dirty marking that every spawn shares.
        ECS::FEntity SpawnEntityTransacted(FName Name, FName TransactionLabel, const TFunction<void(ECS::FEntity)>& Decorate, const FTransform* SpawnTransform = nullptr);

        void CreateEntity();
        void CreateEntityWithComponent(const CStruct* Component);
        void CreatePrimitiveEntity(CStaticMesh* PrimitiveMesh, const char* DisplayName);

        // The whole selection when Entity is part of a multi-selection, otherwise just Entity.
        TVector<ECS::FEntity> GetComponentEditTargets(ECS::FEntity Entity);

        void ApplyAddComponentToTargets(const TVector<ECS::FEntity>& Targets, CStruct* PickedMetaType);

        // True on a click; with OutDragging set, rows also drag out as new entities and it reports whether one is.
        bool DrawAddableComponentList(const ImGuiTextFilter& Filter, const TVector<ECS::FEntity>& Targets, CStruct*& OutMetaType, CStruct*& OutStruct, bool* OutDragging = nullptr);

        // The entity clipboard, mirrored on the registry as FCopiedTag.
        void AddEntityToCopies(ECS::FEntity Entity);
        void ClearCopies() const;
        void CopyEntity(ECS::FEntity& To, ECS::FEntity From);


        // The gizmo, focus and entity clipboard shortcuts every scene editor shares, registered ahead of a tool's own.
        void RegisterSceneEditorActions();
        void CopySelection();
        void DuplicateSelection();
        void PasteCopies();
        void DeleteSelection();

        void DrawCameraControls(float ButtonSize);
        void DrawViewportOptions(float ButtonSize);
        void DrawSnapSettingsPopup();
        void UpdateCameraPreview();
        void DrawCameraPreviewOverlay(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize);

        CWorld*                                 ObservedWorld = nullptr;
        THashSet<ECS::FEntity>                  SelectedEntities;
        ECS::FEntity                            LastSelectedEntity = ECS::NullEntity;

        THashMap<uint32, CComponentVisualizer*> VisualizerCache;
        SIZE_T                                  CachedVisualizerCount = ~(SIZE_T)0;
        TVector<ECS::FEntity>                   VisualizerEntityScratch;
        TVector<FVisualizerBinding>             VisualizerBindingScratch;
        FVisualizerInteractionState             VisualizerInteraction;

        FOutliner                               Outliner;
        ImGuiTextFilter                         AddEntityComponentFilter;
        FPlacement                              Placement;
        FDetails                                Details;
        TVector<TUniquePtr<FDetails>>           DetailsWindows;
        FDetailsWindowRequest                   DetailsWindowRequest;
        TQueue<FComponentDestroyRequest>        ComponentDestroyRequests;
        TVector<FScriptButtonRequest>           ScriptButtonRequests;
        TVector<FPropertyKeyRequest>            PropertyKeyRequests;
        TQueue<ECS::FEntity>                    EntityDestroyRequests;

        FPropertyEditContext                    PropertyContext;
        FAnimGraphEditContext                   AnimGraphCtx;
        FSocketEditContext                      SocketCtx;
        FWorldEditContext                       WorldCtx;
        FEntityPickContext                      PickCtx;

        // Owned by the tool rather than the modal lambda, which cannot hold state across frames.
        FFixedString                            TextModalBuffer;

        FGizmoSettings                          GizmoSettings;
        FTransformGizmo                         Gizmo;

        // Shared by every view's gizmo, since they all move the same selection.
        FEntityGizmoDrag                        GizmoDrag;

        FCameraPreview                          CameraPreview;

        // Authored rather than derived each frame, since re-deriving a rotation snaps 179 to a gimbal-equivalent triple.
        FVector3                                CameraEulerDegrees = FVector3(0.0f);
        FQuat                                   CameraEulerRotationSource = FQuat::Identity();
    };
}
