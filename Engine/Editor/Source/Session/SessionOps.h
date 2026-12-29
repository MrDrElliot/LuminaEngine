#pragma once

#include "Assets/AssetValidator.h"
#include "Containers/Function.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Containers/StringView.h"
#include "Containers/Vector.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "GUID/GUID.h"
#include "Memory/SmartPtr.h"
#include "World/ECS/Registry.h"
#include "World/WorldContext.h"

namespace Lumina
{
    class CEdNodeGraph;
    class IUndoableCommand;
    class CObject;
    class CPrefab;
    class CStruct;
    class FProperty;
    class CWorld;
    class IEditorToolContext;
    struct FPrefabInstanceChange;
}

/**
 * The editor session as something outside the editor can drive, the way AssetOps and SceneOps already
 * expose asset and scene policy.
 *
 * Every entry point answers in plain types, so a caller never names FEditorUI, FWorldEditorTool or any
 * other UI class and is not broken by the editor rearranging them. An agent endpoint was reaching through
 * GEditorEngine and casting to the concrete UI in six different files before this existed.
 */
namespace Lumina::Global
{
    // What every SessionOps entry point reports when no world editor is open.
    EDITOR_API extern const char* const GNoSceneEditor;
}

namespace Lumina::SessionOps
{
    // What AssetOps takes to route an asset operation through the open editor. Null when there is no UI.
    NODISCARD EDITOR_API IEditorToolContext* GetToolContext();

    //~ The scene the editor is showing.

    NODISCARD EDITOR_API bool HasSceneEditor();

    // Points the scene, entity and undo calls below at another scene tab, such as a prefab editor; empty restores the world editor.
    EDITOR_API bool SetSceneTarget(FStringView TabName, FString& OutError);

    // Null with a reason when no world editor is open.
    NODISCARD EDITOR_API ECS::FRegistry* GetSceneRegistry(FString& OutError);
    NODISCARD EDITOR_API CWorld* GetSceneWorld(FString& OutError);

    // True while a play or simulate session is running, which most mutations refuse to run during.
    NODISCARD EDITOR_API bool IsSimulating();

    // Whether the scene the mutation calls target is the one playing; another scene tab, such as a prefab, never is.
    NODISCARD EDITOR_API bool IsSceneTargetSimulating();

    //~ Play session.

    struct FPlayState
    {
        bool    bPlaying = false;
        bool    bPaused  = false;
        bool    bEjected = false;

        // Package path of the world on show, empty when it has never been saved.
        FString World;
    };

    NODISCARD EDITOR_API bool GetPlayState(FPlayState& Out, FString& OutError);

    EDITOR_API bool StartPlay(FString& OutError);

    // Reads standalone, listen or client. Empty is a listen server, or standalone in a project with no networking, which refuses the other two.
    NODISCARD EDITOR_API bool ParsePlayNetMode(FStringView NetMode, ENetMode& OutMode, FString& OutError);

    // Applies to the next StartPlay.
    EDITOR_API bool SetPlayNetwork(int32 NumPlayers, FStringView NetMode, FString& OutError);
    EDITOR_API bool StopPlay(FString& OutError);

    // Adds one more player to the running session on the next update.
    EDITOR_API bool AddPlayer(FString& OutError);

    //~ Viewport modes, such as Select, Terrain and Foliage.

    EDITOR_API bool GetEditorModes(TVector<FString>& OutModes, FString& OutActive, FString& OutError);
    EDITOR_API bool SetEditorMode(FStringView Name, FString& OutError);
    EDITOR_API bool SetPaused(bool bPaused, FString& OutError);
    NODISCARD EDITOR_API bool IsPaused(FString& OutError);

    // Runs a paused game for one frame, or pauses a running one.
    EDITOR_API bool StepFrame(FString& OutError);

    //~ Scene mutation, each snapshotting for undo the way the editor's own tools do.

    EDITOR_API bool RunTransacted(FName Label, const TFunction<void()>& Mutate, FString& OutError, TVector<ECS::FEntity> Edited = {});
    EDITOR_API bool RunCreationTransacted(FName Label, const TFunction<void()>& Mutate, FString& OutError);
    // Adds a step of its own to the transaction a Run call has open, for state the scene snapshot does not hold.
    EDITOR_API void RecordCommand(TUniquePtr<IUndoableCommand> Command);
    EDITOR_API bool RunDestroyTransacted(FName Label, const TVector<ECS::FEntity>& Doomed,
        const TFunction<void()>& Mutate, FString& OutError);
    // Runs the target editor's own setup on an entity created inside RunCreationTransacted, as its create menu would.
    EDITOR_API void AdoptCreatedEntity(ECS::FEntity Entity);

    // Replaces the target scene's selection, as clicking the entities in its outliner would.
    EDITOR_API bool SelectEntities(const TVector<ECS::FEntity>& Entities, FString& OutError);

    // The outliner's reparent in the scene target, with that scene's rules, as one undo step. A null parent is the top level.
    EDITOR_API bool ReparentEntity(ECS::FEntity Entity, ECS::FEntity NewParent, bool bKeepWorldTransform, FString& OutError);

    // The add-component picker's apply in the scene target, for every target that lacks the component.
    EDITOR_API bool AddComponent(const TVector<ECS::FEntity>& Targets, CStruct* ComponentType, FString& OutError);

    // Why Prefab cannot be placed in the target scene, or empty when it can.
    NODISCARD EDITOR_API FString FindPrefabPlacementRefusal(const CPrefab& Prefab);

    // Makes a spawned subtree belong to the target scene as a content drop would; call inside RunCreationTransacted.
    EDITOR_API void AdoptSpawnedSubtree(ECS::FEntity Root);

    // Duplicates as the target editor's own Duplicate does; call inside RunCreationTransacted.
    NODISCARD EDITOR_API ECS::FEntity DuplicateEntity(ECS::FEntity Source);

    // The prefab menu's actions on a placed copy in the target scene, each its own undo step as the menu makes them.
    EDITOR_API bool ResyncPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError);
    EDITOR_API bool DetachPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError);
    EDITOR_API bool ApplyPrefabChanges(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes, FString& OutError);
    EDITOR_API bool RevertPrefabChanges(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes, FString& OutError);
    EDITOR_API TStrongObjectPtr<CPrefab> CreatePrefabFromSelection(FStringView Folder, FStringView Name, FString& OutError);
    // One component's undo step, recorded as a prefab override on a placed instance the way the inspector's edits are.
    EDITOR_API bool RunComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType,
        const TFunction<void()>& Mutate, FString& OutError);
    EDITOR_API bool RemoveComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType,
        FString& OutError);

    // Transacts through whichever open editor owns Object, returning false when none does so undo cannot see it.
    EDITOR_API bool RunObjectTransacted(CObject* Object, FName Label, const TFunction<void()>& Mutate,
        FProperty* EditedProperty = nullptr);

    //~ Undo, reported and driven against the world editor.

    struct FUndoState
    {
        // Empty when that direction has nothing left on the stack.
        FString NextUndo;
        FString NextRedo;
    };

    // An empty Tab means the scene target, and any other names a tab whose own history is used.
    NODISCARD EDITOR_API FUndoState GetUndoState(FStringView Tab = FStringView());

    // Steps actually taken, which stops early when the stack runs out.
    EDITOR_API int32 Undo(int32 Steps, FStringView Tab = FStringView());
    EDITOR_API int32 Redo(int32 Steps, FStringView Tab = FStringView());

    // False with a reason when Tab names no open tab, so a caller can tell a typo from an empty history.
    NODISCARD EDITOR_API bool HasUndoTarget(FStringView Tab, FString& OutError);

    //~ Open tabs.

    struct FTabInfo
    {
        FString Name;
        FString Id;
        FString AssetGuid;
        bool    bUnsaved  = false;
        bool    bFocused  = false;
        bool    bClosable = false;
    };

    EDITOR_API void ForEachTab(const TFunction<void(const FTabInfo&)>& Functor);
    EDITOR_API bool FocusTab(FStringView Name, FString& OutError);

    //~ Windows the Tools and File menus toggle, such as Profiler, Memory, Settings or a plugin's tool.

    struct FToolPanelInfo
    {
        FString Name;
        bool    bOpen = false;
    };

    EDITOR_API void ForEachToolPanel(const TFunction<void(const FToolPanelInfo&)>& Functor);
    EDITOR_API bool OpenToolPanel(FStringView Name, FString& OutError);
    EDITOR_API bool CloseToolPanel(FStringView Name, FString& OutError);

    //~ The node graph canvas a tab shows, such as a material or animation graph editor's.

    struct FGraphView
    {
        // False until the canvas has been drawn once, since the view only exists after a draw.
        bool  bDrawn = false;
        float MinX = 0.0f;
        float MinY = 0.0f;
        float MaxX = 0.0f;
        float MaxY = 0.0f;
        float Zoom = 1.0f;

        // Nodes whose position lies outside the visible rectangle.
        TVector<int64> Offscreen;
        int32          NodeCount = 0;
    };

    NODISCARD EDITOR_API bool GetGraphView(FStringView Tab, FGraphView& Out, FString& OutError);

    // The canvas a tab shows, or the nested one node ids in GraphPath lead into, which is how a tool reaches any graph, a plugin's included.
    NODISCARD EDITOR_API CEdNodeGraph* FindTabNodeGraph(FStringView Tab, const TVector<int64>& GraphPath, FString& OutError);

    // Runs the tab's own compile, failing for a tab whose graph has no compile step.
    EDITOR_API bool CompileGraph(FStringView Tab, bool& bOutSucceeded, FString& OutLog, FString& OutError);

    // Focuses the tab and frames these nodes on its next draw, or every node when the list is empty.
    EDITOR_API bool FrameGraph(FStringView Tab, const TVector<int64>& Nodes, FString& OutError);

    // Lays the canvas out by its links on the next draw, inputs left of what they feed, as one undo step.
    EDITOR_API bool ArrangeGraph(FStringView Tab, FString& OutError);

    // Ctrl+C on these nodes, or on the selection when empty, on the canvas GraphPath leads to, returning the clipboard text.
    EDITOR_API bool CopyGraphNodes(FStringView Tab, const TVector<int64>& GraphPath, const TVector<int64>& Nodes, FString& OutText, FString& OutError);

    // Ctrl+V of Text, or of the system clipboard when empty, at a point on the canvas GraphPath leads to, as one undo step.
    EDITOR_API bool PasteGraphNodes(FStringView Tab, const TVector<int64>& GraphPath, FStringView Text, float X, float Y, TVector<int64>& OutNodes, FString& OutError);

    // Hands a canvas of Asset to the editor that has Asset open, so a scripted edit there joins that editor's history.
    EDITOR_API void AdoptNodeGraph(CObject* Asset, CEdNodeGraph* Graph);
    EDITOR_API bool CloseTab(FStringView Name, bool bDiscardUnsaved, FString& OutError);
    // The world a tab renders, which for an asset editor is its own preview world.
    EDITOR_API CWorld* GetTabWorld(FStringView Name, FString& OutError);

    // Undocks a tab onto a screen rect over the next two frames, outside the main window as its own OS window.
    EDITOR_API bool FloatTab(FStringView Name, const FVector2& ScreenPosition, const FVector2& Size, FString& OutError);
    // Opens the asset or focuses its existing tab, reporting which tab it landed in. A world replacing an unsaved one needs bDiscardUnsaved.
    EDITOR_API bool OpenAsset(const FGuid& AssetGUID, FString& OutTabId, FString& OutError, bool bDiscardUnsaved = false);

    // Shows a content folder in the content browser, with Search in its search box (empty clears it).
    EDITOR_API bool BrowseContentFolder(FStringView Folder, FStringView Search, FString& OutError);

    //~ Saving and quitting.

    // Package paths with unsaved changes, skipping deleted assets still awaiting their destroy.
    NODISCARD EDITOR_API TVector<FString> GetDirtyPackagePaths();

    // Saves every dirty package as File > Save All does; false when any refused, which OutFailedPaths names.
    EDITOR_API bool SaveAll(uint32& OutSaved, TVector<FString>& OutFailedPaths, FString& OutError);

    // Through the asset's open editor when it has one, so edits still in its preview reach the file and its instances refresh.
    EDITOR_API bool SaveAsset(CObject* Asset, FString& OutError);

    enum class EQuitUnsaved : uint8
    {
        Refuse,
        Save,
        Discard,
    };

    // Stops any play session and exits without the unsaved-changes prompt, once Unsaved has settled every dirty package.
    EDITOR_API bool Quit(EQuitUnsaved Unsaved, FString& OutError);

    //~ Asset maintenance.

    struct FResaveReport
    {
        int32 Checked = 0;
        TVector<FString> Resaved;
        TVector<FString> Failed;
    };

    // Rewrites the packages under Folder (empty for all) that an older engine version saved, or every one with bForce.
    EDITOR_API FResaveReport ResavePackages(FStringView Folder, bool bForce, bool bDryRun);

    // What is wrong with the assets under Folder on disk. With bLoad it also loads each one, which finds failed materials and runs every CAssetValidator.
    EDITOR_API TVector<FAssetIssue> ValidateAssets(FStringView Folder, bool bLoad, int32& OutChecked);
}
