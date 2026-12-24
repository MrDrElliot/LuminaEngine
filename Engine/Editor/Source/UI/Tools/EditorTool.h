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
#include "Tools/UI/ImGui/ImViewGuizmo.h"
#include "Transactions/EditorTransaction.h"
#include "Transactions/ObjectSnapshotCommand.h"
#include "World/ECS/Entity.h"
#include "imgui.h"
#include "imgui_internal.h"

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
    struct SViewportLayoutSettings;
    class IEditorToolContext;
    struct SCameraComponent;
    struct STransformComponent;
}

namespace Lumina
{
    enum class EEditorCameraMode : uint8
    {
        Free,
        Orbit,
    };

    struct FEditorCameraState
    {
        EEditorCameraMode   Mode = EEditorCameraMode::Free;
        float               Speed = 50.0f;
        float               SpeedScale = 1.0f;
        FVector3            Velocity = FVector3(0.0f);

        // Degrees on +Z forward; a middle-drag pan moves OrbitTarget and ResetOrbitPan returns it to OrbitAnchor.
        FVector3            OrbitTarget = FVector3(0.0f);
        FVector3            OrbitAnchor = FVector3(0.0f);
        float               OrbitDistance = 5.0f;
        float               OrbitYaw = 0.0f;
        float               OrbitPitch = -15.0f;

        bool                bWasLooking = false;

        // A right press is the context-menu tap until the pointer travels, since capturing on press hides the release.
        bool                bRightLookArmed = false;
        float               RightLookTravel = 0.0f;

        // The Alt+LMB tumble pivot is latched for the whole drag, since recomputing it each frame crawls toward the camera.
        bool                bFreeOrbitActive = false;
        bool                bFreeOrbitPivotValid = false;
        FVector3            FreeOrbitPivot = FVector3(0.0f);
        float               FreeOrbitDistance = 10.0f;

        // A press with no camera modifier belongs to selection and the gizmo until it is released.
        bool                bLeftMouseDownPrev = false;
        bool                bLeftGestureBlocked = false;
        bool                bGizmoHovered = false;
        bool                bLeftDragGesture = false;

        bool                bHasLastFocusPoint = false;
        FVector3            LastFocusPoint = FVector3(0.0f);

        bool                bViewGizmoActive = false;
        FVector3            ViewGizmoPivot = FVector3(0.0f);

        // Ortho width is rebuilt from the view distance each frame, so toggling keeps the framing at the pivot.
        bool                bOrthographic = false;
        float               OrthoFreeDistance = 10.0f;

        bool                bFocusInterp = false;
        float               FocusInterpRate = 12.0f;
        FVector3            FocusFreePosition = FVector3(0.0f);
        FQuat               FocusFreeRotation = FQuat(1.0f, 0.0f, 0.0f, 0.0f);
        FVector3            FocusOrbitTarget = FVector3(0.0f);
        float               FocusOrbitDistance = 5.0f;
    };

    // How a tool window is set up beyond its name and contents.
    struct FToolWindowOptions
    {
        bool                bDisableScrolling = false;
        // Unset keeps the style's padding.
        TOptional<ImVec2>   Padding;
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
        NODISCARD virtual bool ShouldOpenDocked() const { return true; }
        NODISCARD virtual bool IsAssetEditorTool() const { return false; }
        NODISCARD virtual bool HasLostAsset() const { return false; }
        NODISCARD virtual FFixedString GetAssetVirtualPath() const { return {}; }

        // The name's content hash rather than its index, since an ImGui dock class has to mean the same thing next session.
        NODISCARD uint64 GetID() const { return GetToolName().GetStableHash(); }

        NODISCARD ImGuiID CalculateDockspaceID() const;
        NODISCARD ImGuiID GetCurrentDockspaceID() const { return CurrDockspaceID; }
        NODISCARD ImGuiID GetPrevDockspaceID() const { return PrevDockspaceID; }
        NODISCARD ImGuiID GetDesiredDockID() const { return DesiredDockID; }
        NODISCARD ImGuiWindowClass* GetWindowClass() { return &ToolWindowsClass; }
        NODISCARD FFixedString GetToolWindowName(const FString& Name) const { return GetToolWindowName(*Name, CurrDockspaceID); }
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
        void BeginOutsideChange() { BeginTransaction(); }
        void EndOutsideChange(FName Label) { EndTransaction(Label); }

        void TickEditorCamera(double DeltaTime);
        auto& GetCameraState(this auto& Self) { return Self.CameraState; }
        void SetCameraMode(EEditorCameraMode Mode);
        NODISCARD bool IsEditorCameraOrthographic() const { return CameraState.bOrthographic; }
        void SetEditorCameraOrthographic(bool bOrthographic);
        NODISCARD float GetEditorViewDistance() const;
        void SetOrbitTarget(const FVector3& Target, float Distance = -1.0f);
        void ResetOrbitPan();
        void MoveEditorCameraBy(const FVector3& Delta);
        NODISCARD bool IsEditorCameraGestureActive() const { return CameraState.bLeftDragGesture; }

        // Viewport clicks yield to the camera while a gesture runs and while Alt is held over the viewport.
        NODISCARD bool ShouldSuppressViewportClickInput() const;

        // True when this tool, not the running game, drives the viewport camera and its gizmo, grid and focus companions.
        NODISCARD virtual bool HasEditorCameraControl() const;

        virtual void FocusViewportToEntity(ECS::FEntity Entity);

        void UpdateViewportInput(const FUpdateContext& UpdateContext);
        virtual void DrawViewport(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture);
        virtual void DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize);
        virtual void DrawViewportToolbar(const FUpdateContext& UpdateContext);

        // The extra panes shown beside the main view, or null for a tool that only has the main view.
        NODISCARD virtual SViewportLayoutSettings* GetViewportLayout() { return nullptr; }
        virtual void OnViewportLayoutEdited() {}

        // Draws extra pane Index into the current child window, which spans the pane.
        virtual void DrawViewportPane(const FUpdateContext& UpdateContext, int32 Index) {}

        // The panel area the world draws into, narrowed to the movie's aspect while one records so the edges are not cropped.
        static void GetViewportImageRect(ImVec2& OutMin, ImVec2& OutSize);

        // Drawn before the overlay, so ShouldSuppressViewportClickInput sees this frame's hover.
        void DrawViewGizmo(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize);
        void DrawProjectionToggle(const ImVec2& Position, float Radius);

        // A label-free bar showing the free camera's speed scale, Width wide with its top-right corner at TopRight.
        void DrawSpeedScaleIndicator(const ImVec2& TopRight, float Width, float Alpha = 1.0f);

        // One text line for the icons beside the bar.
        static float SpeedScaleIndicatorHeight() { return ImGui::GetTextLineHeight(); }

        // Centers the speed scale bar at the top of the viewport, level with the middle of the viewport toolbar.
        void DrawSpeedScaleOverlay(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize);
        NODISCARD virtual bool ShouldDrawViewGizmo() const { return true; }

        void DrawCameraModeSelector(float ItemWidth = 95.0f);
        void DrawGameFocusIndicator(ImVec2 ViewportSize);
        virtual void DrawWorldGrid();

        // False when the bar should not draw, such as while the game has input; End must be called either way.
        bool BeginViewportToolbarWindow(float& OutButtonSize);
        void EndViewportToolbarWindow();

        NODISCARD bool IsViewportFullscreen() const { return bViewportFullscreen; }
        void SetViewportFullscreen(bool bInFullscreen) { bViewportFullscreen = bInFullscreen; }
        void ToggleViewportFullscreen() { bViewportFullscreen = !bViewportFullscreen; }

        // Where the cursor meets the world from rendered depth, read through foliage and Ignored; false outside the viewport.
        bool TraceViewportPlacement(ImVec2 ScreenPos, FViewportHit& OutHit, TSpan<const ECS::FEntity> Ignored = {}) const;
        bool ScreenToPickerPixel(ImVec2 ScreenPos, uint32& OutX, uint32& OutY) const;
        bool BuildViewportRay(ImVec2 ScreenPos, FVector3& OutOrigin, FVector3& OutDirection) const;

        void DrawViewModeButton(float ButtonSize);
        void DrawViewModePopupContents();
        void DrawViewModeMenu();

        NODISCARD virtual bool DrawsViewModeInViewportToolbar() const { return false; }
        virtual void DrawViewModeExtraItems() {}

        void DrawSkeletonDebug();
        void DrawSkeletonNameLabels(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize);

        // A name pill beside a marker dot at a world position, for the current window's draw list.
        static void DrawViewportLabel(const FMatrix4& ViewProjection, const ImVec2& ViewportOrigin, const ImVec2& ViewportSize,
                                      const FVector3& WorldPosition, const char* Text, ImU32 AccentColor);
        void DrawSkeletonDebugMenuItems();

        void DrawMainToolbar(const FUpdateContext& UpdateContext);
        virtual void DrawToolMenu(const FUpdateContext& UpdateContext) {}

        void DrawDrawerContent(bool bFocused);

        void RegisterAction(FEditorAction Action) { EditorActions.Add(Move(Action)); }
        const TVector<FEditorAction>& GetRegisteredActions() const { return EditorActions; }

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

        // Screen-space rect of the viewport image, refreshed each frame by UpdateViewportInput.
        ImVec2                      ViewportScreenMin = ImVec2(0.0f, 0.0f);
        ImVec2                      ViewportScreenSize = ImVec2(0.0f, 0.0f);

        THashSet<const CStruct*>    HiddenVisualizerTypes;
        bool                        bShowComponentVisualizers = true;
        bool                        bVisualizerHandlesEnabled = true;
        bool                        bShowHierarchyVisualizers = false;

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
        virtual void OnPlayEditEnd() {}

        // Hides and locks the cursor to Viewport while it drags a camera, or gives it back.
        void SetViewportLookCapture(FInputViewport* Viewport, bool bCaptured);

        virtual bool AllowsUndoRedo() const { return true; }
        virtual void OnPreUndoRedo() {}
        virtual void OnPostUndoRedo() {}
        bool CanUndo() const { return TransactionManager.CanUndo(); }
        bool CanRedo() const { return TransactionManager.CanRedo(); }
        void ClearTransactionHistory();
        FTransactionManager& GetTransactionManager() { return TransactionManager; }

        FToolWindow* CreateToolWindow(FName InName, const TFunction<void(bool)>& DrawFunction, const FToolWindowOptions& Options = {});

        virtual void DrawHelpMenu() { DrawHelpTextRow("No Help Available", ""); }
        void DrawHelpTextRow(const char* Label, const char* Text) const;

        void TickEditorActions();

        FTransactionManager                 TransactionManager;
        IEditorToolContext*                 ToolContext = nullptr;
        FName                               ToolName;
        TVector<TUniquePtr<FToolWindow>>    ToolWindows;
        TStrongObjectPtr<CWorld>            World;
        ECS::FEntity                        EditorEntity;
        FEditorCameraState                  CameraState;
        TUniquePtr<FInputViewport>          InputViewport;

        // The location is the dock node the tool sits in, or its window ID while it floats.
        ImGuiID                             CurrDockID = 0;
        ImGuiID                             DesiredDockID = 0;
        ImGuiID                             CurrLocationID = 0;
        ImGuiID                             PrevLocationID = 0;
        ImGuiID                             CurrDockspaceID = 0;
        ImGuiID                             PrevDockspaceID = 0;
        ImGuiWindowClass                    ToolWindowsClass;
        bool                                bInitialDockApplied = false;

        // True while an undo or redo destroys and recreates entities, so destroy observers keep their caches.
        bool                                bRestoringTransaction = false;
        bool                                bViewportFocused = false;
        bool                                bViewportHovered = false;
        // The size the main view last asked the renderer for, held while a drag moves the panel.
        FUIntVector2                        RequestedViewportSize = FUIntVector2(0u);

        // An extra viewport pane is under the cursor, or one is flying its camera.
        bool                                bPaneHovered = false;
        bool                                bPaneLooking = false;
        bool                                bWorldGridEnabled = true;

        // True for the frame on the tool that owns keyboard focus, through Update and its windows, so only its shortcuts fire.
        bool                                bIsActiveTool = false;

    private:

        void Internal_CreateViewportTool();

        // What the mouse and keys ask of the editor camera this frame, resolved once and read by each mode.
        struct FCameraGestures
        {
            bool    bLook = false;
            bool    bPan = false;
            bool    bOrbit = false;
            double  WheelDelta = 0.0;

            NODISCARD bool IsCaptured() const { return bLook || bPan || bOrbit; }
        };

        FCameraGestures ResolveCameraGestures(const FInputContext& Raw, const CViewportCameraSettings& Settings, bool bAllowInput);
        void TickCameraFocusInterp(STransformComponent& Transform, const FCameraGestures& Gestures, double DeltaTime);
        void TickFreeCamera(STransformComponent& Transform, const FCameraGestures& Gestures, const FInputContext& Raw, const CViewportCameraSettings& Settings, double DeltaTime);
        void TickFreeCameraOrbit(STransformComponent& Transform, const FInputContext& Raw, const CViewportCameraSettings& Settings);
        void TickOrbitCamera(const STransformComponent& Transform, const FCameraGestures& Gestures, const FInputContext& Raw, const CViewportCameraSettings& Settings, bool bAllowInput);

        void ApplyOrbitTransform();
        void BeginEditorLookCapture();
        void EndEditorLookCapture();
        void DrawKeybindsMenu();
        bool CanApplyHistory() const;
        const SCameraComponent* FindViewCamera() const;

        TVector<FEditorAction>              EditorActions;
        ImViewGuizmo::Context               ViewGizmoContext;
        bool                                bAssetReadOnlyOnDisk = false;
        bool                                bViewGizmoOrthoHovered = false;
        bool                                bViewportFullscreen = false;
        // Screen Y where this frame's viewport toolbar ends, which the scene's corner debug text starts below.
        float                               ViewportToolbarBottom = 0.0f;
        // The same toolbar's top and right edges, so the speed scale bar can line up with its row and stay clear of it.
        float                               ViewportToolbarTop = 0.0f;
        float                               ViewportToolbarRight = 0.0f;
        // The speed scale bar shows while the scale changes and fades out once it settles.
        float                               SpeedScaleOverlayAlpha = 0.0f;
        float                               LastSeenSpeedScale = -1.0f;
        double                              LastSpeedScaleChangeTime = -1.0e9;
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
