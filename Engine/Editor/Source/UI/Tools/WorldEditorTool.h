#pragma once

#define USE_IMGUI_API
#include <imgui.h>
#include "AutoCollapse.h"
#include "EditorTool.h"
#include "FSceneEditorTool.h"
#include "NavMeshEditMode.h"
#include "SimulationGrab.h"
#include "WorldEditorMode.h"
#include "Core/Delegates/Delegate.h"
#include "Core/Object/Class.h"
#include "Events/MouseCodes.h"
#include "Input/InputAction.h"
#include "Input/InputMode.h"
#include "Input/InputViewport.h"
#include "Memory/Memory.h"
#include "Physics/Ray/RayCast.h"
#include "Renderer/ViewVolume.h"
#include "Settings/EditorSettings.h"
#include "Tools/UI/ImGui/Widgets/TreeListView.h"
#include "UI/Properties/PropertyTable.h"
#include "UI/Widgets/CategorizedPicker.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Systems/EntitySystem.h"

namespace Lumina
{
    class CPrefab;
    class CStaticMesh;
    class IRenderScene;

    DECLARE_MULTICAST_DELEGATE(FOnGamePreview);

    class EDITOR_API FWorldEditorTool : public FSceneEditorTool, public IEditorModeContext
    {
        using Super = FSceneEditorTool;

    public:

        LUMINA_SINGLETON_EDITOR_TOOL(FWorldEditorTool)

        FWorldEditorTool(IEditorToolContext* Context, CWorld* InWorld);
        ~FWorldEditorTool() noexcept override = default;
        LE_NO_COPYMOVE(FWorldEditorTool);

        void OnInitialize() override;
        void OnDeinitialize(const FUpdateContext& UpdateContext) override;
        void Update(const FUpdateContext& UpdateContext) override;
        bool OnEvent(FEvent& Event) override;
        void OnSave() override;
        void SetWorld(CWorld* InWorld) override;
        bool IsUnsavedDocument() override;
        TVector<FString> GetUnsavedItemLabels() override;
        void DiscardUnsavedEdits() override;
        NODISCARD bool IsAssetEditorTool() const override;

        // Shows NewWorld in place of the current one, whose unsaved edits are dropped since its teardown empties it.
        void OpenWorld(CWorld* NewWorld);
        bool ShouldGenerateThumbnailOnSave() const override { return true; }
        FName GetToolName() const override;
        const char* GetTitlebarIcon() const override;
        void GetDefaultCameraPose(FVector3& OutLocation, FVector3& OutTarget) const override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;
        void DrawToolMenu(const FUpdateContext& UpdateContext) override;
        void DrawHelpMenu() override;
        void DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize) override;
        void DrawViewModeExtraItems() override;
        bool IsViewportPlaying() const override;
        void PersistGizmoSettings() override;
        void EndGizmoDrag() override;
        void DrawViewportToolbarPlayControls(float ButtonSize) override;
        void DrawViewportToolbarModeSelector(float ButtonSize) override;
        void DrawViewportPanel(const FUpdateContext& UpdateContext) override;

        // The ejected flycam is the editor's camera, so it gets the grid, view gizmo and F-to-focus back.
        NODISCARD bool HasEditorCameraControl() const override { return FEditorTool::HasEditorCameraControl() || (Play.Ejected.bActive && HasWorld()); }

        void BeginModeTransaction() override { BeginTransaction(); }
        void EndModeTransaction(const char* Name) override { EndTransaction(FName(Name)); }
        void BeginModeCreationTransaction() override { BeginCreationTransaction(); }
        void BeginModeObjectTransaction(CObject* Object, const FObjectSnapshotCommand::FSerializer& Serializer) override;
        void RunModeObjectTransaction(const char* Name, CObject* Object, const FObjectSnapshotCommand::FSerializer& Serializer, const TFunction<void()>& Edit) override { RunObjectTransacted(FName(Name), Object, Edit, Serializer); }
        void RecordModeCommand(TUniquePtr<IUndoableCommand> Command) override { RecordCommand(Move(Command)); }
        void BeginModeComponentTransaction(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType) override { BeginComponentTransaction(Entities, ComponentType); }
        void AbortModeTransaction() override { AbortTransaction(); }
        FGizmoSettings GetModeGizmoSettings() const override { return GizmoSettings; }
        void SetModeGizmoHovered(bool bHovered) override { EditorCamera.SetGizmoHovered(bHovered); }
        const TVector<FEditorAction>* GetModeActions() const override;
        ECS::FEntity GetModeSelectionFocus() const override { return GetLastSelectedEntity(); }
        void SetModeSelection(ECS::FEntity Entity) override { SetSingleSelectedEntity(Entity); }

        // Each viewport mode's display name in picker order, with the active one's index.
        TVector<FString> GetModeNames(int32& OutActive) const;
        // False when no viewport mode goes by that display name.
        bool SetActiveModeByName(FStringView Name);

        void OnEntityDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnEntityScriptChanged(ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Hides the grid, billboards, AABBs and gizmos so the viewport shows what a runtime camera would.
        void ToggleGameViewMode();
        void SetGameViewMode(bool bEnabled);
        // True while the main view leaves out the editor marks.
        NODISCARD bool IsGameView() const;
        NODISCARD bool OffersGameView() const override { return true; }
        void EditHoveredView(TFunctionRef<void(SSceneViewSettings&)> Edit) override;

        // Swaps in a transient world holding the shadow range demo, discarding whatever world was open.
        void OpenShadowRangeDemo();

        void PushSaveAsAssetModal();
        void PushCreatePrefabFromSelectionModal();
        void PushCreatePrefabModalForEntity(ECS::FEntity Entity);

        // The modal's Create button, also reached from agent tools so both take one path.
        TStrongObjectPtr<CPrefab> CreatePrefabFromSelection(FStringView Folder, FStringView Name, FFixedString& OutError);
        TStrongObjectPtr<CPrefab> CreatePrefabFromRoots(const TVector<ECS::FEntity>& Roots, const FVector3& Pivot, FStringView Folder, FStringView Name, FFixedString& OutError);
        TVector<ECS::FEntity> GatherPrefabSelectionRoots() const;

        // Puts the entities under a new one at Pivot without moving them; call inside a transaction.
        ECS::FEntity GroupEntities(const TVector<ECS::FEntity>& Entities, FName Name, const FVector3& Pivot);

        // Load, unload and open for a level instance, shared by the outliner and viewport menus.
        void DrawLevelInstanceMenuItems(ECS::FEntity Entity);

        // The assign or change dropdown is always offered, Remove Script only when a script is present.
        void DrawScriptAttachMenuItems(ECS::FEntity Entity);
        void DrawAddComponentMenu(ECS::FEntity Entity);
        void AttachScriptToEntity(ECS::FEntity Entity, const FString& ScriptClass);
        void RemoveScriptFromEntity(ECS::FEntity Entity);

        FOnGamePreview& GetOnPreviewStartRequestedDelegate() { return OnGamePreviewStartRequested; }
        FOnGamePreview& GetOnPreviewStopRequestedDelegate() { return OnGamePreviewStopRequested; }
        FOnGamePreview& GetOnAddPlayerRequestedDelegate() { return OnAddPlayerRequested; }

        static constexpr int32 MaxPlayers = 4;

        // Another client can join only a networked play session, since a standalone one has no server to join.
        NODISCARD bool CanAddPlayer() const { return Play.bRunning && Play.Settings.NetMode != ENetMode::Standalone; }

        // Starts one more client on the next update, in its own window.
        void RequestAddPlayer() { Play.bAddPlayerRequested = CanAddPlayer(); }

        NODISCARD int32 GetPIEPlayerCount() const { return Play.Settings.NumPlayers; }
        NODISCARD CWorld* GetPIESourceWorld() const { return Play.SourceWorld.Get(); }

        // A play world for PlayerIndex, where player zero hosts a listen server and clients target the chosen server.
        CWorld* StartPlayerWorld(CWorld* Source, int32 PlayerIndex) const;

        bool HasSimulatingWorld() const { return Play.bSimulating || Play.bRunning; }
        void StopAllSimulations();

        // Play in editor for a caller outside the tool; false when a session is already running.
        bool StartPlayInEditor();

        // Players clamps to 1..MaxPlayers, and every player past the first is a client of player one.
        void SetPlayNetwork(int32 NumPlayers, ENetMode NetMode);

        bool IsPlaySessionPaused() const;
        void SetPlaySessionPaused(bool bPause);
        NODISCARD bool IsEjectedFromPlay() const { return Play.Ejected.bActive; }
        void SetEjectedFromPlay(bool bEject);
        void TickEjectState();

        void DrawSimulationControls(float ButtonSize);
        void DrawPauseResumeButton(const ImVec2& ButtonSize);
        void DrawAddPlayerButton(const ImVec2& ButtonSize);
        void DrawEjectButton(const ImVec2& ButtonSize);

        // Shift and a left drag while simulating springs the grabbed body toward the cursor, as the physics asset editor does.
        void UpdateSimulationGrab(bool bInViewportHovered);
        bool IsSimulationGrabActive() const { return SimulationGrab.IsActive(); }

        void GroupSelectedEntities();
        void DropSelectionToFloor();

        // The selection takes the editor camera's placement, or only its rotation with bRotationOnly.
        void AlignSelectionToView(bool bRotationOnly);
        void AlignViewToSelection();

        void OpenTransformDialog();
        void ApplyTransformDialog();
        void FrameAllEntities();
        void CopyTransformFromLastSelected();
        void PasteTransformToSelection();
        void SaveCameraBookmark(int32 Slot);
        void RecallCameraBookmark(int32 Slot);
        void DrawCursorWorldPositionOverlay(ImVec2 ViewportOrigin, ImVec2 ViewportSize, const SCameraComponent& Camera);
        void DrawEntityDebugOverlay(ImVec2 ViewportOrigin, ImVec2 ViewportSize, const SCameraComponent& Camera);
        void DrawOffscreenSelectionIndicators(ImVec2 ViewportOrigin, ImVec2 ViewportSize, const SCameraComponent& Camera);

    protected:

        void OnPostUndoRedo() override;

        // Undo is blocked during play, since its transactions target the editor's source world.
        bool AllowsUndoRedo() const override;

        void OnSelectionChanged() override { Details.bDirty = true; }
        CPackage* GetScenePackage() const override;
        NODISCARD bool SupportsSceneFolders() const override { return true; }
        void DrawOutlinerWorldSelector() override;
        void HandleOutlinerEmptyAreaDrop() override;
        void DrawOutlinerEntityMenu(ECS::FEntity Entity) override;
        void HandlePrefabContentDrop(FStringView VirtualPath, ECS::FEntity DropTarget, bool bAttachToTarget, const FTransform* SpawnTransform = nullptr) override;
        void OnDropSpawnedEntity(ECS::FEntity Entity) override;

        void SetWorldPlayInEditor(bool bShouldPlay);
        void SetWorldNewSimulate(bool bShouldSimulate);
        void DrawPlaySettingsPopup();

        // Starts the game in its own process against this project, with no editor around it.
        void LaunchStandalone();

        void RebindRegistryObservers();
        void UnbindRegistryObservers();

        // Points the outliner, details and selection at NewWorld without touching the viewport or play; null follows World.
        void SetObservedWorld(CWorld* NewWorld);

        // Drops everything tied to OldWorld and rebinds to NewWorld, keeping the source world so play can still restore the source map.
        void OnWorldTraveled(CWorld* OldWorld, CWorld* NewWorld);

        // Raised mid world tick, so it only flags and Update ends play at FrameStart.
        void OnGameQuitRequested() { Play.bQuitRequested = true; }

        // A drop onto a folder row files entities, reparents a folder, or spawns a dropped asset into it.
        void HandleOutlinerFolderDrop(uint32 FolderID) override;

        // Switches the world between one package and one file per entity, as an undo step the next save carries out.
        void ConvertEntityStorage();

        void DrawWorldSettings(bool bFocused);
        void DrawSystemsPanel(bool bFocused);
        void DrawSelectedSystemDetails(const CWorld::FSystemInfo& Info, const TVector<FSystemScheduleEntry>& Schedule);

        void OnPlayEditBegin(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType) override;
        void OnPlayEditEnd(bool bKeep) override;

        // The extra views for what the tool is doing now, since editing and playing each keep their own.
        NODISCARD virtual SViewportLayoutSettings& GetViewportLayout();
        virtual void OnViewportLayoutEdited();

        // An extra pane's camera and the renderer view it draws into, kept in step with the layout's pane list.
        struct FViewportPaneState
        {
            FTransformGizmo             Gizmo;
            TUniquePtr<FInputViewport>  Input;
            TWeakObjectPtr<CWorld>      CaptureWorld;
            const IRenderScene*         CaptureRenderer = nullptr;
            int32                       CaptureHandle = -1;
            FUIntVector2                CaptureSize = FUIntVector2(0u);
            // The size the pane last asked for and when it changed, so a drag reallocates once it ends.
            FUIntVector2                WantedSize = FUIntVector2(0u);
            double                      WantedSinceSeconds = 0.0;
            FVector3                    Position = FVector3(0.0f);
            float                       Yaw = 0.0f;
            float                       Pitch = 0.0f;
            float                       Speed = 10.0f;
            float                       OrthoWidth = 40.0f;
            ImVec2                      PressPosition = ImVec2(0.0f, 0.0f);
            ImVec2                      HeaderMax = ImVec2(0.0f, 0.0f);
            ImVec2                      RightPressPosition = ImVec2(0.0f, 0.0f);
            float                       LookTravel = 0.0f;
            bool                        bContextMenuPending = false;
            bool                        bPlaced = false;
            bool                        bLooking = false;
            bool                        bPanning = false;
            bool                        bClickArmed = false;
            int32                       DrawnFrame = 0;
            // The layout's name for this view, kept as others come and go.
            int32                       Slot = 0;
        };

        NODISCARD FViewportPaneState* FindViewportPane(int32 Slot);

    private:

        // The extra views beside the main one, or slid over it from a strip at the edge.
        struct FViewportColumn
        {
            FAutoCollapse   Collapse;
            float           ShareBeforeDrag = 0.0f;
            bool            bHovered = false;
            bool            bResizing = false;
        };

        // The selection gizmo in one view, where holding Ctrl while moving snaps vertices together.
        EGizmoPhase TickViewGizmo(FTransformGizmo& ViewGizmo, const FVisualizerView& View, bool bEnabled, const FVector3& CameraRide = FVector3(0.0f));

        // Moves the anchor vertex onto the closest one of any unselected mesh, when there is one near it on screen.
        void SnapGizmoToVertex(const FVisualizerView& View, FGizmoDelta& Delta);
        void DrawVertexSnapGuides(const FVisualizerView& View);

        void DrawViewportLayoutButton(float ButtonSize);
        void SyncViewportPanes(SViewportLayoutSettings& Layout);
        void DrawViewportColumn(const FUpdateContext& UpdateContext, SViewportLayoutSettings& Layout, const TInlineVector<int32, 4>& Slots);
        NODISCARD bool TickCollapsedColumn(const ImVec2& StripSize, bool bRight);
        void DrawColumnSplitter(SViewportLayoutSettings& Layout, const ImVec2& Size, float PanelStart, float Span);
        void DrawPoppedOutPane(SViewportLayoutSettings& Layout, int32 Slot);
        // Fills the current window with one extra view.
        void DrawViewportPane(SViewportLayoutSettings& Layout, int32 Slot);
        // Opened by name inside whichever view asked, since a popup belongs to the window it opens in.
        void DrawEntityContextMenu();
        void ReleaseViewportPane(FViewportPaneState& Pane);
        void StopViewportPaneInput(FViewportPaneState& Pane);
        void ReleaseViewportPaneCapture(FViewportPaneState& Pane);
        void TickViewportPanes();
        NODISCARD static IRenderScene* GetViewportPaneRenderer(const FViewportPaneState& Pane);
        void PlaceViewportPaneCamera(FViewportPaneState& Pane);
        void TickViewportPaneCamera(FViewportPaneState& Pane, EViewportPaneKind Kind, bool bHovered, const ImVec2& Size);
        bool BuildViewportPaneView(const FViewportPaneState& Pane, EViewportPaneKind Kind, float Aspect, FViewVolume& OutView) const;
        ECS::FEntity PickInViewportPane(const FViewportPaneState& Pane, const ImVec2& Local, const ImVec2& Size) const;
        // Returns the header's lower right corner, inside which a click belongs to its widgets.
        ImVec2 DrawViewportPaneHeader(SViewportLayoutSettings& Layout, int32 Slot, const ImVec2& Origin);

        enum class ETransformDialogOrder : uint8 { Pre, Post };

        // One delta composed once and multiplied onto each selected entity, before or after its own transform.
        struct FTransformDialogState
        {
            FVector3                Translate = FVector3(0.0f);
            FVector3                RotateDegrees = FVector3(0.0f);
            FVector3                Scale = FVector3(1.0f);
            ETransformDialogOrder   Order = ETransformDialogOrder::Post;
        };

        struct FSelectionBox
        {
            bool    bActive = false;
            ImVec2  Start;
            ImVec2  Current;
        };

        struct FPlayInEditorSettings
        {
            int32       NumPlayers = 1;

            // Client runs a hidden dedicated server for its players unless they connect to an external one.
            ENetMode    NetMode = ENetMode::Standalone;
            bool        bExternalServer = false;
            char        ExternalHost[256] = "127.0.0.1";
            int32       ExternalPort = 7777;

            // A separate game process reads assets off disk, so it opens the edited map only once saved.
            bool        bStandaloneCurrentMap = true;
            bool        bStandaloneSaveFirst = true;
            bool        bStandaloneBuild = true;
        };

        // A running game or simulation in the viewport, and what stopping it goes back to.
        struct FPlaySession
        {
            // An eject spawns a free-fly editor camera into the running play world, which possess reverses.
            struct FEjected
            {
                struct FInputModes
                {
                    EInputMode          Input = EInputMode::Game;
                    EMouseMode          Mouse = EMouseMode::Normal;
                };

                bool                    bActive = false;
                bool                    bRestoreGameView = false;
                ECS::FEntity            Camera = ECS::NullEntity;

                // The game's own, since the flycam's look capture rewrites the shared context while ejected.
                TOptional<FInputModes>  InputModes;
            };

            FPlayInEditorSettings       Settings;

            // The edited world, swapped back into the viewport when play stops.
            TStrongObjectPtr<CWorld>    SourceWorld;

            // What was defined before play, put back when it stops so input a game defines while running goes with the session.
            FInputDefinitions           InputBefore;

            // Tracked apart from EditorEntity, so play can restore the editor world even if travel swaps it mid-session.
            ECS::FEntity                SourceEditorEntity = ECS::NullEntity;

            // The hidden server world FWorldManager owns for a dedicated-server play session, null otherwise.
            CWorld*                     DedicatedServer = nullptr;

            FEjected                    Ejected;

            // What the open play-time edit touched, copied into the editor's level when it ends if that is enabled.
            TVector<ECS::FEntity>       EditedEntities;
            CStruct*                    EditedType = nullptr;

            bool                        bRunning = false;
            bool                        bSimulating = false;
            bool                        bQuitRequested = false;
            bool                        bAddPlayerRequested = false;

            // Set by Shift+Escape or the Escape action and consumed at the end of Update, since stopping tears the play world down mid-dispatch otherwise.
            bool                        bStopRequested = false;
        };

        // Holding Ctrl while moving the gizmo pulls a vertex of the selection onto the closest one of another mesh.
        struct FVertexSnap
        {
            static constexpr float      kPixelRadius = 16.0f;

            bool                        bAnchored = false;
            bool                        bApplied = false;
            FVector3                    AnchorLocal = FVector3(0.0f);
            FVector3                    TargetWorld = FVector3(0.0f);

            // Latched until Ctrl is released once it served a command chord such as Ctrl+D, so it cannot also mean vertex snap.
            bool                        bCtrlConsumedByChord = false;
        };

        struct FSystemsPanel
        {
            ImGuiTextFilter             Filter;
            FName                       Selected;

            // Refreshed on a timer, since gathering the list configures every system class.
            TVector<CWorld::FSystemInfo> Infos;
            const CWorld*               GatheredFrom = nullptr;
            double                      GatheredAt = 0.0;
        };

        void RegisterEditorActions();

        // Selection mode is always first; a new mode is added by appending to EditorModes here.
        void RegisterEditorModes();

        NODISCARD IWorldEditorMode* GetActiveMode() const;

        // Also clears any half-finished gizmo or vertex snap left by the previous mode.
        void SetActiveMode(int32 NewIndex);

        // A mode holds handles into the world it entered, so every world swap exits it first and re-enters it after.
        void ExitActiveMode();
        void EnterActiveMode();

        bool CanDuplicateEntity(ECS::FEntity Entity) const override;
        bool CanDeleteEntity(ECS::FEntity Entity) const override;
        bool AllowCameraPreview() const override { return !IsGameView(); }
        void PersistCameraPreviewScale() override;

        static constexpr int32                  NumCameraBookmarks = 9;

        // RebindToWorld swaps World without touching observers, so the connected registry is tracked to unbind that one.
        ECS::FRegistry*                         ObservedRegistry = nullptr;

        FPlaySession                            Play;
        FOnGamePreview                          OnGamePreviewStartRequested;
        FOnGamePreview                          OnGamePreviewStopRequested;
        FOnGamePreview                          OnAddPlayerRequested;
        FDelegateHandle                         WorldTraveledHandle;
        FDelegateHandle                         GameQuitHandle;
        FSimulationGrab                         SimulationGrab;

        TVector<TUniquePtr<IWorldEditorMode>>   EditorModes;
        int32                                   ActiveModeIndex = 0;

        TUniquePtr<FPropertyTable>              WorldSettingsPropertyTable;
        FSystemsPanel                           Systems;

        FCategorizedPicker                      ScriptAttachPicker;
        FCategorizedPicker                      ComponentAttachPicker;

        // The folder a content-browser drop files its spawned entity into, set for one drop.
        uint32                                  PendingAssetDropFolder = 0;

        FTransformDialogState                   TransformDialog;
        FSelectionBox                           SelectionBox;

        // How far a Shift drag has carried the camera, which the drag must not count as cursor movement.
        FVector3                                GizmoCameraRide = FVector3(0.0f);

        TVector<FViewportPaneState>             ViewportPanes;
        FViewportColumn                         ViewportColumn;

        TOptional<FTransform>                   CopiedTransform;
        TOptional<FTransform>                   CameraBookmarks[NumCameraBookmarks];

        bool                                    bDrawEntityDebugInfo = false;

        FVertexSnap                             VertexSnap;
    };
}
