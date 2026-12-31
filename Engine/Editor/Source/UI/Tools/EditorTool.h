#pragma once

#include "EditorAction.h"
#include "Containers/Function.h"
#include "Containers/Optional.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Reflection/Type/ObjectReferenceVisitor.h"
#include "Events/EventProcessor.h"
#include "Memory/SmartPtr.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/Gizmo/ViewGizmo.h"
#include "Transactions/EditorTransaction.h"
#include "Transactions/ObjectSnapshotCommand.h"
#include "World/ECS/Entity.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "Tools/Camera/EditorCamera.h"
#include "Tools/Camera/SpeedScaleOverlay.h"
#include "ViewportPanel.h"

namespace Lumina
{
    class CEdNodeGraph;
    class CPackage;
    class CViewportCameraSettings;
    class CStruct;
    class CWorld;
    class FInputContext;
    class FInputViewport;
    class FProperty;
    class FSceneEditorTool;
    class FUpdateContext;
    class IEditorToolContext;
    struct FVisualizerView;
    struct SCameraComponent;
    struct SSceneViewSettings;
    struct STransformComponent;
}

namespace Lumina
{
    // How a tool window is set up beyond its name and contents.
    struct FToolWindowOptions
    {
        bool                bDisableScrolling = false;
        // Unset keeps the style's padding.
        TOptional<ImVec2>   Padding;
        // Opens as a floating window with a close button next to this, rather than joining the tool's docked panels.
        TOptional<ImRect>   FloatBeside;
    };

    // Which component visualizers the viewport draws.
    struct FVisualizerOptions
    {
        THashSet<const CStruct*>    HiddenTypes;
        bool                        bVisible = true;
        bool                        bHandles = true;
        bool                        bWholeHierarchy = false;
    };

    // Where a tool's own window sits, and the dockspace inside it that holds the tool's panels.
    struct FToolDocking
    {
        ImGuiID             DockID = 0;
        // Taken by the next frame's window, then cleared.
        ImGuiID             RequestedDockID = 0;
        // The dock node it sits in, or the tool's ID while it floats.
        ImGuiID             LocationID = 0;
        ImGuiID             PrevLocationID = 0;
        ImGuiID             DockspaceID = 0;
        ImGuiID             PrevDockspaceID = 0;
        // Shared by the panels, so those of one document cannot dock into another.
        ImGuiWindowClass    PanelClass;
        bool                bPlacedOnce = false;

        NODISCARD bool HasMoved() const { return PrevLocationID != 0 && PrevLocationID != LocationID; }
    };

    // Where a tool's window goes when it opens.
    enum class EToolPlacement : uint8
    {
        // Among the other tabs, or wherever it was last.
        Docked,
        // By itself, or wherever it was last.
        Floating,
        // By itself, wherever it was last.
        AlwaysFloating,
    };

    // The only writer of ImGui's NoMouse, NoKeyboard and NoMouseCursorChange flags, derived from who owns input this frame.
    EDITOR_API void SyncImGuiInputFlags();

    class EDITOR_API FEditorTool : public IEventHandler, public Scripting::IScriptReloadListener
    {
        friend class FEditorUI;
        friend class FEditorToolHost;

    public:

        static constexpr const char* ViewportWindowName = "Viewport";

        struct FToolWindow
        {
            FName                   Name;
            TFunction<void(bool)>   DrawFunction;
            bool                    bViewport = false;
            FToolWindowOptions      Options;
            // Cleared by a floating window's close button, for the tool to answer with CloseToolWindow.
            bool                    bOpen = true;
        };

        struct FViewportHit
        {
            FVector3        Location = FVector3(0.0f);
            FVector3        Normal = FVector3(0.0f, 1.0f, 0.0f);
            ECS::FEntity    Entity = ECS::NullEntity;
        };

        FEditorTool(IEditorToolContext* Context, const FString& DisplayName, CWorld* InWorld = nullptr);
        ~FEditorTool() override;
        LE_NO_COPYMOVE(FEditorTool);

        virtual void Initialize();
        virtual void Deinitialize(const FUpdateContext& UpdateContext);
        virtual void OnInitialize() = 0;
        virtual void OnDeinitialize(const FUpdateContext& UpdateContext) {}
        virtual void Update(const FUpdateContext& UpdateContext);
        virtual void EndFrame() {}
        void OnScriptsReloaded(const Scripting::FScriptReload& Reload) override {}

        // A tool is not a CObject, so whatever it holds outside the reflected graph is reported here; overrides call the base.
        virtual void VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func);

        NODISCARD virtual uint32 GetUniqueTypeID() const = 0;
        NODISCARD virtual char const* GetUniqueTypeName() const = 0;
        NODISCARD virtual FName GetToolName() const { return ToolName; }
        NODISCARD virtual const char* GetTitlebarIcon() const { return LE_ICON_CAR_WRENCH; }
        NODISCARD virtual bool IsSingleton() const { return false; }
        NODISCARD virtual bool IsSingleWindowTool() const { return false; }
        NODISCARD virtual EToolPlacement GetPlacement() const { return EToolPlacement::Docked; }

        // For a tool that edits a text file, where lines count from one.
        virtual void JumpToLine(int32 Line) {}
        NODISCARD virtual bool IsAssetEditorTool() const { return false; }
        NODISCARD virtual bool HasLostAsset() const { return false; }
        NODISCARD virtual FFixedString GetAssetVirtualPath() const { return {}; }

        // The name's content hash rather than its index, since an ImGui dock class has to mean the same thing next session.
        NODISCARD uint64 GetID() const { return GetToolName().GetStableHash(); }

        // The active edit mode's actions, which win a key both use, and then the tool's own.
        void ForEachAction(TFunctionRef<void(const FEditorAction&)> Visit) const;

        NODISCARD ImGuiID CalculateDockspaceID() const;
        void RequestDock(ImGuiID DockID) { Docking.RequestedDockID = DockID; }
        NODISCARD FFixedString GetToolWindowName(const FString& Name) const { return GetToolWindowName(*Name, Docking.DockspaceID); }
        NODISCARD static FFixedString GetToolWindowName(char const* ToolWindowName, ImGuiID InDockspaceID);
        virtual void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const;

        // Clears InDockspaceID's children and splits it into a left and right pane, with the right pane taking InRightFraction of the width.
        static void SplitDockingLayoutLeftRight(ImGuiID InDockspaceID, float InRightFraction, ImGuiID& OutLeftDockID, ImGuiID& OutRightDockID);
        static void SplitDockingLayoutLeftRight(ImGuiID InDockspaceID, const char* InLeftWindowName, const char* InRightWindowName, float InRightFraction);

        // A muted icon, title and hint centered in the space left in the current window, for a panel with nothing to show.
        static void DrawEmptyState(const char* Icon, const char* Title, const char* Hint);

        NODISCARD CWorld* GetWorld() const { return World.Get(); }
        NODISCARD bool HasWorld() const { return World != nullptr; }
        NODISCARD virtual FSceneEditorTool* AsSceneEditor() { return nullptr; }

        // Replaces the world, tearing the old one down and setting up a fresh editor context.
        virtual void SetWorld(CWorld* InWorld);

        // Repoints at a world whose lifetime is owned elsewhere, such as a play session's.
        virtual void RebindToWorld(CWorld* InWorld);

        virtual void SetupWorldForTool();
        virtual void GetDefaultCameraPose(FVector3& OutLocation, FVector3& OutTarget) const;
        virtual ECS::FEntity CreateFloorPlane(float YOffset = 0.0f, float ScaleX = 20.0f, float ScaleY = 20.0f);

        NODISCARD virtual CEdNodeGraph* GetActiveNodeGraph() { return nullptr; }

        // Binds a canvas of this tool's asset that it has not opened yet, so edits made there join its history.
        virtual void AdoptNodeGraph(CEdNodeGraph* Graph) {}

        // Compiles the graph this tool shows and reports the outcome, or returns false when it has no compile step.
        virtual bool CompileNodeGraph(bool& bOutSucceeded, FString& OutLog) { return false; }

        virtual void OnSave() {}
        NODISCARD virtual bool IsUnsavedDocument() { return false; }

        // Closing without saving, so the file stays the truth and nothing the tab changed is written by a later save.
        virtual void DiscardUnsavedEdits() {}

        // Names the unsaved items inside the document, for a save prompt to list.
        NODISCARD virtual TVector<FString> GetUnsavedItemLabels() { return {}; }

        NODISCARD virtual bool HasUnsavedFileChanges() { return false; }
        virtual bool SaveFileChanges() { OnSave(); return !HasUnsavedFileChanges(); }
        virtual bool ShouldGenerateThumbnailOnSave() const { return false; }
        virtual void GenerateThumbnail(CPackage* Package);

        // False when there was nothing to apply, or an open edit or the tool holds history back.
        bool Undo();
        bool Redo();
        NODISCARD FName PeekUndoLabel() const { return TransactionManager.PeekUndoName(); }
        NODISCARD FName PeekRedoLabel() const { return TransactionManager.PeekRedoName(); }

        void RunObjectTransacted(FName Label, CObject* Object, const TFunction<void()>& Mutate, const FObjectSnapshotCommand::FSerializer& Serializer = {});

        // A property set from outside the tool's panels, answered the way the tool answers its own panel edit.
        virtual void OnExternalPropertyEdit(CObject* Object, FProperty* Property) {}

        void DiscardUndoHistory() { ClearTransactionHistory(); }

        // Brackets an outside rewrite of this tool's world, such as a prefab pushing onto its instances, as one undo step.
        void BeginOutsideChange() { if (!bJoinsOutsideChanges) { BeginTransaction(); } }
        void EndOutsideChange(FName Label) { if (!bJoinsOutsideChanges) { EndTransaction(Label); } }

        NODISCARD FEditorCamera& GetCamera() { return EditorCamera; }

        // Viewport clicks yield to the camera while a gesture runs and while Alt is held over the viewport.
        NODISCARD bool ShouldSuppressViewportClickInput() const;

        // True when this tool, not the running game, drives the viewport camera and its gizmo, grid and focus companions.
        NODISCARD virtual bool HasEditorCameraControl() const;

        virtual void FocusViewportToEntity(ECS::FEntity Entity);

        void UpdateViewportInput(const FUpdateContext& UpdateContext);

        // Fills the current window with the main view, and with any extra panes a tool has beside it.
        virtual void DrawViewportPanel(const FUpdateContext& UpdateContext) { DrawMainView(UpdateContext); }
        void DrawMainView(const FUpdateContext& UpdateContext);
        virtual void DrawViewport(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture);
        virtual void DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize);
        virtual void DrawViewportToolbar(const FUpdateContext& UpdateContext);

        // The panel area the world draws into, narrowed to the movie's aspect while one records so the edges are not cropped.
        void GetViewportImageRect(ImVec2& OutMin, ImVec2& OutSize) const;

        // Drawn before the overlay, so ShouldSuppressViewportClickInput sees this frame's hover.
        void DrawViewGizmo(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize);

        NODISCARD virtual bool ShouldDrawViewGizmo() const { return true; }

        void DrawGameFocusIndicator(ImVec2 ViewportSize);
        virtual void DrawWorldGrid();

        // False when the bar should not draw, such as while the game has input; End must be called either way.
        bool BeginViewportToolbarWindow(float& OutButtonSize);
        void EndViewportToolbarWindow();

        NODISCARD bool IsViewportFullscreen() const { return ViewportPanel.bFullscreen; }
        void ToggleViewportFullscreen() { ViewportPanel.bFullscreen = !ViewportPanel.bFullscreen; }

        // Where the cursor meets the world from rendered depth, read through foliage and Ignored; false outside the viewport.
        bool TraceViewportPlacement(ImVec2 ScreenPos, FViewportHit& OutHit, TSpan<const ECS::FEntity> Ignored = {}) const;
        bool ScreenToPickerPixel(ImVec2 ScreenPos, uint32& OutX, uint32& OutY) const;
        bool BuildViewportRay(ImVec2 ScreenPos, FVector3& OutOrigin, FVector3& OutDirection) const;

        void DrawViewModeButton(float ButtonSize);
        void DrawViewModePopupContents();
        void DrawViewModeMenu();

        NODISCARD virtual bool DrawsViewModeInViewportToolbar() const { return false; }
        virtual void DrawViewModeExtraItems() {}

        // True for a tool whose views can hide their editor marks.
        NODISCARD virtual bool OffersGameView() const { return false; }

        // Changes what the view under the cursor shows, or the main view when no other one is.
        virtual void EditHoveredView(TFunctionRef<void(SSceneViewSettings&)> Edit);

        void DrawSkeletonDebug();
        void DrawSkeletonNameLabels(const FVisualizerView& View, const SSceneViewSettings& Shown) const;

        // A name pill beside a marker dot at a world position, for the current window's draw list.
        static void DrawViewportLabel(const FMatrix4& ViewProjection, const ImVec2& ViewportOrigin, const ImVec2& ViewportSize,
                                      const FVector3& WorldPosition, const char* Text, ImU32 AccentColor);
        // Shows the skeleton in the main view, with the options every view shares.
        void DrawSkeletonDebugMenuItems();
        void DrawSkeletonOptionItems();

        void DrawMainToolbar(const FUpdateContext& UpdateContext);
        virtual void DrawToolMenu(const FUpdateContext& UpdateContext) {}

        void DrawDrawerContent(bool bFocused);

        void RegisterAction(FEditorAction Action) { EditorActions.Add(Move(Action)); }

        // The active edit mode's keys, which win over the tool's own while the viewport is hovered.
        virtual const TVector<FEditorAction>* GetModeActions() const { return nullptr; }
        void DrawActionMenu(const char* MenuLabel, const char* Category);

        FTransform GetCameraSpawnTransform(float DistanceForward = 5.0f) const;

        FTransform GetDropSpawnTransform(CObject* Placed) const;

        // Hit lifted along its normal so Placed's mesh bounds, turned and scaled as given, rest on the surface.
        FTransform PlaceOnHit(const FViewportHit& Hit, CObject* Placed, const FQuat& Rotation = FQuat::Identity(), float Scale = 1.0f) const;

        void DrawDropPlacementMarker(const FViewportHit& Hit) const;
        CObject* LoadDroppedAsset(FStringView VirtualPath) const;

        // DropTarget is the entity under the drop, and bAttachToTarget whether the gesture meant to parent under it.
        ECS::FEntity HandleContentBrowserAssetDrop(FStringView VirtualPath, ECS::FEntity DropTarget, bool bAttachToTarget = false, const FTransform* SpawnTransform = nullptr);

        FVisualizerOptions          Visualizers;

    protected:

        // Play and Simulate run on a transient world that is discarded on stop, so only an editor world is transacted.
        NODISCARD virtual bool CanTransact() const;

        // Edited names the entities the step changes so only their files are rewritten, or is empty when it may change any of them.
        virtual void BeginTransaction(TVector<ECS::FEntity> Edited = {});

        // Only these entities' transforms, so grabbing the gizmo in a large level does not serialize the registry.
        void BeginTransformTransaction(const TVector<ECS::FEntity>& Entities);

        // Records only what is created, so it must not see anything destroyed.
        void BeginCreationTransaction();

        void BeginComponentTransaction(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType);
        void BeginRelationshipTransaction(const TVector<ECS::FEntity>& Seeds, ECS::FEntity NewParent = ECS::NullEntity);
        virtual void BeginDestroyTransaction(const TVector<ECS::FEntity>& Doomed);
        void RecordComponentSnapshot(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType);
        virtual void EndTransaction(FName Name);
        virtual void AbortTransaction();

        // A play world is never transacted, so these report its edits to a tool that wants to carry them elsewhere.
        virtual void OnPlayEditBegin(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType) {}
        virtual void OnPlayEditEnd(bool bKeep) {}

        virtual bool AllowsUndoRedo() const { return true; }
        virtual void OnPreUndoRedo() {}
        virtual void OnPostUndoRedo() {}
        bool CanUndo() const { return TransactionManager.CanUndo(); }
        bool CanRedo() const { return TransactionManager.CanRedo(); }
        void ClearTransactionHistory();
        FTransactionManager& GetTransactionManager() { return TransactionManager; }

        FToolWindow* CreateToolWindow(FName InName, const TFunction<void(bool)>& DrawFunction, const FToolWindowOptions& Options = {});
        // Never from a window's own DrawFunction, since the list being drawn would change.
        void CloseToolWindow(const FToolWindow* Window);

        virtual void DrawHelpMenu() { DrawHelpTextRow("No Help Available", ""); }
        void DrawHelpTextRow(const char* Label, const char* Text) const;

        void TickEditorActions();

        FTransactionManager                 TransactionManager;

        // Set while a step of this tool's own causes the outside change, which then belongs to that step.
        bool                                bJoinsOutsideChanges = false;
        IEditorToolContext*                 ToolContext = nullptr;
        FName                               ToolName;
        TVector<TUniquePtr<FToolWindow>>    ToolWindows;
        TStrongObjectPtr<CWorld>            World;
        ECS::FEntity                        EditorEntity;
        FEditorCamera                       EditorCamera{ World, EditorEntity };
        TUniquePtr<FInputViewport>          InputViewport;

        FToolDocking                        Docking;
        FViewportPanel                      ViewportPanel;

        // True while an undo or redo destroys and recreates entities, so destroy observers keep their caches.
        bool                                bRestoringTransaction = false;
        bool                                bWorldGridEnabled = true;

        // True for the frame on the tool that owns keyboard focus, through Update and its windows, so only its shortcuts fire.
        bool                                bIsActiveTool = false;

    private:

        void Internal_CreateViewportTool();

        // The editor's camera is what the viewport shows, so its gizmo and speed bar belong there.
        NODISCARD bool ShowsCameraControls() const;

        void DrawKeybindsMenu();
        bool CanApplyHistory() const;
        const SCameraComponent* FindViewCamera() const;

        TVector<FEditorAction>              EditorActions;
        FViewGizmo                          ViewGizmo;
        FSpeedScaleOverlay                  SpeedScaleOverlay;
        bool                                bAssetReadOnlyOnDisk = false;
    };
}

#define LUMINA_EDITOR_TOOL( TypeName ) \
static constexpr const char* s_uniqueTypeName = #TypeName; \
static constexpr uint32 s_toolTypeID = Lumina::Hash::FNV1a::GetHash32( #TypeName ); \
virtual char const* GetUniqueTypeName() const override { return s_uniqueTypeName; } \
virtual uint32 GetUniqueTypeID() const override final { return TypeName::s_toolTypeID; }

#define LUMINA_SINGLETON_EDITOR_TOOL( TypeName ) \
LUMINA_EDITOR_TOOL( TypeName ) \
virtual bool IsSingleton() const override final { return true; }
