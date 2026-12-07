#include "EditorPCH.h"

#include "Session/SessionOps.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Object/Package/Package.h"
#include "World/World.h"
#include "LuminaEditor.h"
#include "UI/EditorUI.h"
#include "UI/Tools/EditorTool.h"
#include "UI/Tools/FSceneEditorTool.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"
#include "UI/Tools/WorldEditorTool.h"

namespace Lumina::Global
{
    const char* const GNoSceneEditor = "No world editor is open.";
}

namespace Lumina::SessionOps
{
    namespace
    {
        FEditorUI* FindUI()
        {
            return Global::GEditorEngine != nullptr
                ? static_cast<FEditorUI*>(Global::GEditorEngine->GetDevelopmentToolsUI())
                : nullptr;
        }

        FEditorUI* RequireUI(FString& OutError)
        {
            FEditorUI* UI = FindUI();
            if (UI == nullptr)
            {
                OutError = "The editor UI is not running.";
            }
            return UI;
        }

        FWorldEditorTool* FindSceneEditor()
        {
            FEditorUI* UI = FindUI();
            return UI != nullptr ? UI->FindTool<FWorldEditorTool>() : nullptr;
        }

        FWorldEditorTool* RequireSceneEditor(FString& OutError)
        {
            FWorldEditorTool* Tool = FindSceneEditor();
            if (Tool == nullptr)
            {
                OutError = Global::GNoSceneEditor;
            }
            return Tool;
        }

        FSceneEditorTool* RequireSceneTarget(FString& OutError)
        {
            FEditorUI* UI = FindUI();
            if (UI == nullptr || UI->GetSceneTargetTab().IsEmpty())
            {
                return RequireSceneEditor(OutError);
            }

            const FString& TargetTab = UI->GetSceneTargetTab();
            FEditorTool* Tool = UI->FindTab(TargetTab, OutError);
            FSceneEditorTool* Scene = Tool != nullptr ? Tool->AsSceneEditor() : nullptr;
            if (Scene == nullptr)
            {
                // Never falls back, since a closed target would otherwise send the edit to a different scene.
                OutError = Lumina::Format("The targeted scene tab '{}' is no longer open.", TargetTab);
            }
            return Scene;
        }

        FSceneEditorTool* FindSceneTarget()
        {
            FString Ignored;
            return RequireSceneTarget(Ignored);
        }

        FEditorTool* FindUndoTarget(FStringView Tab, FString& OutError)
        {
            if (Tab.IsEmpty())
            {
                return RequireSceneTarget(OutError);
            }

            FEditorUI* UI = RequireUI(OutError);
            return UI != nullptr ? UI->FindTab(Tab, OutError) : nullptr;
        }
    }

    bool SetSceneTarget(FStringView TabName, FString& OutError)
    {
        if (TabName.IsEmpty())
        {
            if (FEditorUI* UI = FindUI())
            {
                UI->SetSceneTargetTab(FString());
            }
            return true;
        }

        FEditorUI* UI = RequireUI(OutError);
        FEditorTool* Tool = UI != nullptr ? UI->FindTab(TabName, OutError) : nullptr;
        if (Tool == nullptr)
        {
            return false;
        }
        if (Tool->AsSceneEditor() == nullptr)
        {
            OutError = Lumina::Format("'{}' is not a scene editor.", TabName);
            return false;
        }
        UI->SetSceneTargetTab(FString(TabName.GetData(), TabName.Len()));
        return true;
    }

    FString GetSceneTarget()
    {
        FEditorUI* UI = FindUI();
        return UI != nullptr ? UI->GetSceneTargetTab() : FString();
    }

    IEditorToolContext* GetToolContext()
    {
        return FindUI();
    }

    bool HasSceneEditor()
    {
        return FindSceneEditor() != nullptr;
    }

    ECS::FRegistry* GetSceneRegistry(FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        return Tool != nullptr ? &Tool->GetSceneEntityRegistry() : nullptr;
    }

    CWorld* GetSceneWorld(FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        return Tool != nullptr ? Tool->GetSceneWorld() : nullptr;
    }

    bool IsSimulating()
    {
        FWorldEditorTool* Tool = FindSceneEditor();
        return Tool != nullptr && Tool->HasSimulatingWorld();
    }

    bool IsSceneTargetSimulating()
    {
        FWorldEditorTool* World = FindSceneEditor();
        return World != nullptr && FindSceneTarget() == static_cast<FSceneEditorTool*>(World) && World->HasSimulatingWorld();
    }

    bool GetPlayState(FPlayState& Out, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }

        Out.bPlaying = Tool->HasSimulatingWorld();
        Out.bPaused  = Out.bPlaying && Tool->IsPlaySessionPaused();
        Out.bEjected = Tool->IsEjectedFromPlay();

        // The play world is transient, so a session names the world it was started from.
        CWorld* World = Out.bPlaying && Tool->GetPIESourceWorld() != nullptr ? Tool->GetPIESourceWorld() : Tool->GetSceneWorld();
        if (World != nullptr && World->GetPackage() != nullptr)
        {
            Out.World = FString(*World->GetPackage()->GetPackagePath());
        }
        return true;
    }

    bool StartPlay(FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        if (!Tool->StartPlayInEditor())
        {
            OutError = "Play could not start, either a session is already running or the world is unsaved.";
            return false;
        }
        return true;
    }

    bool SetPlayNetwork(int32 NumPlayers, FStringView NetMode, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }

        ENetMode Mode;
        if (NetMode == "standalone")     { Mode = ENetMode::Standalone; }
        else if (NetMode == "listen")    { Mode = ENetMode::ListenServer; }
        else if (NetMode == "client")    { Mode = ENetMode::Client; }
        else
        {
            OutError = "NetMode must be standalone, listen or client.";
            return false;
        }

        Tool->SetPlayNetwork(NumPlayers, Mode);
        return true;
    }

    bool StopPlay(FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->StopAllSimulations();
        return true;
    }

    bool GetEditorModes(TVector<FString>& OutModes, FString& OutActive, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        int32 Active = 0;
        OutModes  = Tool->GetModeNames(Active);
        OutActive = (Active >= 0 && Active < OutModes.Num()) ? OutModes[Active] : FString();
        return true;
    }

    bool SetEditorMode(FStringView Name, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        if (!Tool->SetActiveModeByName(Name))
        {
            OutError = Lumina::Format("No viewport mode is named '{}'.", Name);
            return false;
        }
        return true;
    }

    bool SetPaused(bool bPaused, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->SetPlaySessionPaused(bPaused);
        return true;
    }

    bool IsPaused(FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        return Tool != nullptr && Tool->IsPlaySessionPaused();
    }

    bool RunTransacted(FName Label, const TFunction<void()>& Mutate, FString& OutError, TVector<ECS::FEntity> Edited)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->RunTransacted(Label, Mutate, Move(Edited));
        return true;
    }

    void RecordCommand(TUniquePtr<IUndoableCommand> Command)
    {
        FString Ignored;
        FSceneEditorTool* Tool = RequireSceneTarget(Ignored);
        if (Tool != nullptr)
        {
            Tool->RecordCommand(Move(Command));
        }
    }

    bool RunCreationTransacted(FName Label, const TFunction<void()>& Mutate, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->RunCreationTransacted(Label, Mutate);
        return true;
    }

    bool RunDestroyTransacted(FName Label, const TVector<ECS::FEntity>& Doomed,
        const TFunction<void()>& Mutate, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->RunDestroyTransacted(Label, Doomed, Mutate);
        return true;
    }

    bool ReparentEntity(ECS::FEntity Entity, ECS::FEntity NewParent, bool bKeepWorldTransform, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        return Tool != nullptr && Tool->ReparentEntityTransacted(Entity, NewParent, bKeepWorldTransform, &OutError);
    }

    bool AddComponent(const TVector<ECS::FEntity>& Targets, CStruct* ComponentType, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->AddComponentTransacted(Targets, ComponentType);
        return true;
    }

    bool SelectEntities(const TVector<ECS::FEntity>& Entities, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->SelectEntities(Entities);
        return true;
    }

    void AdoptSpawnedSubtree(ECS::FEntity Root)
    {
        if (FSceneEditorTool* Tool = FindSceneTarget())
        {
            Tool->AdoptSpawnedSubtree(Root);
        }
    }

    ECS::FEntity DuplicateEntity(ECS::FEntity Source)
    {
        FSceneEditorTool* Tool = FindSceneTarget();
        return Tool != nullptr ? Tool->DuplicateEntityForScene(Source) : ECS::NullEntity;
    }

    bool ResyncPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool != nullptr)
        {
            Tool->ResyncPrefabInstance(InstanceRoot);
        }
        return Tool != nullptr;
    }

    bool DetachPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool != nullptr)
        {
            Tool->DetachPrefabInstance(InstanceRoot);
        }
        return Tool != nullptr;
    }

    TStrongObjectPtr<CPrefab> CreatePrefabFromSelection(FStringView Folder, FStringView Name, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return nullptr;
        }
        FFixedString Error;
        TStrongObjectPtr<CPrefab> Prefab = Tool->CreatePrefabFromSelection(Folder, Name, Error);
        OutError = FString(*Error);
        return Prefab;
    }

    void AdoptCreatedEntity(ECS::FEntity Entity)
    {
        if (FSceneEditorTool* Tool = FindSceneTarget())
        {
            Tool->AdoptCreatedEntity(Entity);
        }
    }

    bool RunComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType, const TFunction<void()>& Mutate, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->RunComponentTransacted(Label, Entity, ComponentType, Mutate);
        return true;
    }

    bool RemoveComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->RemoveComponentTransacted(Label, Entity, ComponentType);
        return true;
    }

    bool RunObjectTransacted(CObject* Object, FName Label, const TFunction<void()>& Mutate, FProperty* EditedProperty)
    {
        FEditorUI* UI = FindUI();
        FEditorTool* Owner = UI != nullptr ? UI->FindAssetEditor(Object) : nullptr;
        if (Owner == nullptr)
        {
            return false;
        }
        Owner->RunObjectTransacted(Label, Object, Mutate);
        if (EditedProperty != nullptr)
        {
            Owner->OnExternalPropertyEdit(Object, EditedProperty);
        }
        return true;
    }

    bool HasUndoTarget(FStringView Tab, FString& OutError)
    {
        return FindUndoTarget(Tab, OutError) != nullptr;
    }

    FUndoState GetUndoState(FStringView Tab)
    {
        FUndoState State;
        FString Ignored;
        if (FEditorTool* Tool = FindUndoTarget(Tab, Ignored))
        {
            const FName Undo = Tool->PeekUndoLabel();
            const FName Redo = Tool->PeekRedoLabel();
            if (!Undo.IsNone()) { State.NextUndo = Undo.ToString(); }
            if (!Redo.IsNone()) { State.NextRedo = Redo.ToString(); }
        }
        return State;
    }

    int32 Undo(int32 Steps, FStringView Tab)
    {
        FString Ignored;
        FEditorTool* Tool = FindUndoTarget(Tab, Ignored);
        int32 Applied = 0;
        for (int32 Index = 0; Tool != nullptr && Index < Steps && Tool->Undo(); ++Index)
        {
            ++Applied;
        }
        return Applied;
    }

    int32 Redo(int32 Steps, FStringView Tab)
    {
        FString Ignored;
        FEditorTool* Tool = FindUndoTarget(Tab, Ignored);
        int32 Applied = 0;
        for (int32 Index = 0; Tool != nullptr && Index < Steps && Tool->Redo(); ++Index)
        {
            ++Applied;
        }
        return Applied;
    }

    void ForEachTab(const TFunction<void(const FTabInfo&)>& Functor)
    {
        FEditorUI* UI = FindUI();
        if (UI == nullptr || !Functor)
        {
            return;
        }

        UI->ForEachTab([&Functor](const FEditorUI::FTabInfo& Tab)
        {
            FTabInfo Out;
            Out.Name      = Tab.Name;
            Out.Id        = Tab.Id;
            Out.AssetGuid = Tab.AssetGuid;
            Out.bUnsaved  = Tab.bUnsaved;
            Out.bFocused  = Tab.bFocused;
            Out.bClosable = Tab.bClosable;
            Functor(Out);
        });
    }

    bool FocusTab(FStringView Name, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        return UI != nullptr && UI->FocusTab(Name, OutError);
    }

    void ForEachToolPanel(const TFunction<void(const FToolPanelInfo&)>& Functor)
    {
        FString Error;
        FEditorUI* UI = RequireUI(Error);
        if (UI == nullptr)
        {
            return;
        }

        UI->ForEachToolPanel([&](FStringView Name, bool bOpen)
        {
            Functor(FToolPanelInfo{ FString(Name), bOpen });
        });
    }

    bool OpenToolPanel(FStringView Name, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        return UI != nullptr && UI->OpenToolPanel(Name, OutError);
    }

    bool CloseToolPanel(FStringView Name, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        return UI != nullptr && UI->CloseToolPanel(Name, OutError);
    }

    namespace
    {
        CEdNodeGraph* FindTabGraph(FStringView Tab, FString& OutError, FEditorTool** OutTool = nullptr)
        {
            FEditorUI* UI = RequireUI(OutError);
            FEditorTool* Tool = UI != nullptr ? UI->FindTab(Tab, OutError) : nullptr;
            if (OutTool != nullptr)
            {
                *OutTool = Tool;
            }
            if (Tool == nullptr)
            {
                return nullptr;
            }

            CEdNodeGraph* Graph = Tool->GetActiveNodeGraph();
            if (Graph == nullptr)
            {
                OutError = Lumina::Format("Tab '{}' shows no node graph.", Tab);
            }
            return Graph;
        }
    }

    CEdNodeGraph* FindTabNodeGraph(FStringView Tab, const TVector<int64>& GraphPath, FString& OutError)
    {
        FEditorTool* Tool = nullptr;
        CEdNodeGraph* Graph = FindTabGraph(Tab, OutError, &Tool);
        for (int64 NodeID : GraphPath)
        {
            CEdGraphNode* Node = Graph != nullptr ? Graph->FindNode(NodeID) : nullptr;
            CEdNodeGraph* Inner = Node != nullptr ? Node->GetEnterableSubGraph() : nullptr;
            if (Graph != nullptr && Inner == nullptr)
            {
                OutError = Lumina::Format("Node {} is not a node with a canvas inside it.", NodeID);
            }
            Graph = Inner;
        }

        // A canvas never opened has no history of its own until the tab adopts it, so its edits would not undo.
        if (Graph != nullptr && !GraphPath.IsEmpty())
        {
            Tool->AdoptNodeGraph(Graph);
        }
        return Graph;
    }

    bool CompileGraph(FStringView Tab, bool& bOutSucceeded, FString& OutLog, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        FEditorTool* Tool = UI != nullptr ? UI->FindTab(Tab, OutError) : nullptr;
        if (Tool == nullptr)
        {
            return false;
        }

        if (!Tool->CompileNodeGraph(bOutSucceeded, OutLog))
        {
            OutError = Lumina::Format("Tab '{}' has no graph that compiles.", Tab);
            return false;
        }
        return true;
    }

    bool GetGraphView(FStringView Tab, FGraphView& Out, FString& OutError)
    {
        CEdNodeGraph* Graph = FindTabGraph(Tab, OutError);
        if (Graph == nullptr)
        {
            return false;
        }

        ImVec2 Min, Max;
        Out.bDrawn    = Graph->GetVisibleCanvasRect(Min, Max, Out.Zoom);
        Out.MinX      = Min.x;
        Out.MinY      = Min.y;
        Out.MaxX      = Max.x;
        Out.MaxY      = Max.y;
        Out.NodeCount = Graph->Nodes.Num();

        for (const TStrongObjectPtr<CEdGraphNode>& Node : Graph->Nodes)
        {
            const bool bInside = Node->GetNodeX() >= Min.x && Node->GetNodeX() <= Max.x
                && Node->GetNodeY() >= Min.y && Node->GetNodeY() <= Max.y;
            if (Out.bDrawn && !bInside)
            {
                Out.Offscreen.Add(Node->GetNodeID());
            }
        }
        return true;
    }

    bool FrameGraph(FStringView Tab, const TVector<int64>& Nodes, FString& OutError)
    {
        CEdNodeGraph* Graph = FindTabGraph(Tab, OutError);
        if (Graph == nullptr)
        {
            return false;
        }

        for (int64 NodeID : Nodes)
        {
            if (Graph->FindNode(NodeID) == nullptr)
            {
                OutError = Lumina::Format("Node {} is not on the canvas tab '{}' shows.", NodeID, Tab);
                return false;
            }
        }

        // A canvas only navigates while it draws, so a tab in the background would never apply it.
        if (!FocusTab(Tab, OutError))
        {
            return false;
        }

        Graph->QueueFrameNodes(Nodes);
        return true;
    }

    bool ArrangeGraph(FStringView Tab, FString& OutError)
    {
        CEdNodeGraph* Graph = FindTabGraph(Tab, OutError);
        if (Graph == nullptr || !FocusTab(Tab, OutError))
        {
            return false;
        }

        Graph->TidyGraph();
        return true;
    }

    bool CopyGraphNodes(FStringView Tab, const TVector<int64>& GraphPath, const TVector<int64>& Nodes, FString& OutText, FString& OutError)
    {
        CEdNodeGraph* Graph = FindTabNodeGraph(Tab, GraphPath, OutError);
        if (Graph == nullptr)
        {
            return false;
        }

        for (int64 NodeID : Nodes)
        {
            if (Graph->FindNode(NodeID) == nullptr)
            {
                OutError = Lumina::Format("Node {} is not on the canvas tab '{}' shows.", NodeID, Tab);
                return false;
            }
        }

        OutText = Graph->CopyToClipboard(Nodes);
        if (OutText.IsEmpty())
        {
            OutError = "Nothing to copy, since the entry and output nodes cannot be copied.";
            return false;
        }
        return true;
    }

    bool PasteGraphNodes(FStringView Tab, const TVector<int64>& GraphPath, FStringView Text, float X, float Y, TVector<int64>& OutNodes, FString& OutError)
    {
        CEdNodeGraph* Graph = FindTabNodeGraph(Tab, GraphPath, OutError);
        if (Graph == nullptr)
        {
            return false;
        }

        FNodeGraphEditScope Scope(Graph, "Paste Nodes");
        for (const auto& [ExportedID, Node] : Graph->PasteText(Text, ImVec2(X, Y)))
        {
            OutNodes.Add(Node->GetNodeID());
        }
        if (OutNodes.IsEmpty())
        {
            OutError = "The text held no nodes this graph accepts.";
            return false;
        }
        return true;
    }

    void AdoptNodeGraph(CObject* Asset, CEdNodeGraph* Graph)
    {
        FEditorUI* UI = FindUI();
        FEditorTool* Tool = UI != nullptr && Asset != nullptr ? UI->FindAssetEditor(Asset) : nullptr;
        if (Tool != nullptr && Graph != nullptr)
        {
            Tool->AdoptNodeGraph(Graph);
        }
    }

    CWorld* GetTabWorld(FStringView Name, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        FEditorTool* Tool = UI != nullptr ? UI->FindTab(Name, OutError) : nullptr;
        if (Tool == nullptr)
        {
            return nullptr;
        }

        if (Tool->GetWorld() == nullptr)
        {
            OutError = Lumina::Format("'{}' has no world to capture.", Name);
        }
        return Tool->GetWorld();
    }

    bool FloatTab(FStringView Name, const FVector2& ScreenPosition, const FVector2& Size, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        return UI != nullptr && UI->FloatTab(Name, ScreenPosition, Size, OutError);
    }

    bool BrowseContentFolder(FStringView Folder, FStringView Search, FString& OutError)
    {
        FEditorUI* UI = FindUI();
        if (UI == nullptr || !UI->BrowseToFolder(Folder, Search))
        {
            OutError = "The content browser is not open.";
            return false;
        }
        return true;
    }

    bool CloseTab(FStringView Name, bool bDiscardUnsaved, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        return UI != nullptr && UI->CloseTab(Name, bDiscardUnsaved, OutError);
    }

    TVector<FString> GetDirtyPackagePaths()
    {
        TVector<FString> Paths;
        if (FEditorUI* UI = FindUI())
        {
            for (CPackage* Package : UI->GatherUnsavedPackages())
            {
                Paths.Emplace(*Package->GetPackagePath());
            }
        }
        return Paths;
    }

    bool SaveAll(uint32& OutSaved, TVector<FString>& OutFailedPaths, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        if (UI == nullptr)
        {
            return false;
        }

        FEditorUI::FSaveAllResult Result = UI->SaveAllDirtyPackagesSilently();
        OutSaved = Result.Saved;
        OutFailedPaths = Move(Result.FailedPaths);
        if (!OutFailedPaths.IsEmpty())
        {
            OutError = Lumina::Format("{} package(s) failed to save.", OutFailedPaths.Num());
            return false;
        }
        return true;
    }

    bool SaveAsset(CObject* Asset, FString& OutError)
    {
        CPackage* Package = Asset != nullptr ? Asset->GetPackage() : nullptr;
        if (Package == nullptr)
        {
            OutError = "That asset has no package to save.";
            return false;
        }

        if (FEditorUI* UI = FindUI())
        {
            if (FEditorTool* Tool = UI->FindAssetEditor(Asset))
            {
                Tool->OnSave();
                if (Package->IsDirty())
                {
                    OutError = Lumina::Format("{}'s editor refused to save it.", Package->GetPackagePath());
                    return false;
                }
                return true;
            }
        }

        if (!CPackage::SavePackage(Package, Package->GetPackagePath()))
        {
            OutError = Lumina::Format("Could not save {}.", Package->GetPackagePath());
            return false;
        }

        FAssetRegistry::Get().AssetSaved(Asset);
        return true;
    }

    bool Quit(EQuitUnsaved Unsaved, FString& OutError)
    {
        FEditorUI* UI = RequireUI(OutError);
        if (UI == nullptr)
        {
            return false;
        }

        if (Unsaved == EQuitUnsaved::Save)
        {
            uint32 Saved = 0;
            TVector<FString> Failed;
            if (!SaveAll(Saved, Failed, OutError))
            {
                return false;
            }
        }
        else if (Unsaved == EQuitUnsaved::Refuse)
        {
            const TVector<FString> Dirty = GetDirtyPackagePaths();
            if (!Dirty.IsEmpty())
            {
                OutError = Lumina::Format("{} package(s) have unsaved changes.", Dirty.Num());
                return false;
            }
        }

        // Shutting down under a live play session tears its world down out of order.
        if (IsSimulating())
        {
            FString StopError;
            (void)StopPlay(StopError);
        }

        UI->QuitWithoutPrompt();
        return true;
    }

    bool OpenAsset(const FGuid& AssetGUID, FString& OutTabId, FString& OutError, bool bDiscardUnsaved)
    {
        FEditorUI* UI = RequireUI(OutError);
        if (UI == nullptr)
        {
            return false;
        }

        // Another world would otherwise wait on a save prompt that no agent can answer.
        const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(AssetGUID);
        FWorldEditorTool* WorldEditor = UI->FindTool<FWorldEditorTool>();
        const CWorld* Shown = WorldEditor != nullptr ? WorldEditor->GetWorld() : nullptr;
        if (Data != nullptr && Data->AssetClass == CWorld::StaticClass()->GetName() && Shown != nullptr
            && Shown->GetGUID() != AssetGUID && WorldEditor->IsUnsavedDocument())
        {
            if (!bDiscardUnsaved)
            {
                OutError = Lumina::Format("'{}' has unsaved changes. Save it first, or pass bDiscardUnsaved to drop them.", Shown->GetName().ToString());
                return false;
            }
            WorldEditor->DiscardUnsavedEdits();
        }

        UI->OpenAssetEditor(AssetGUID);

        CObject* Asset = FindObject<CObject>(AssetGUID);
        FEditorTool* Tool = Asset != nullptr ? UI->FindAssetEditor(Asset) : nullptr;
        if (Tool == nullptr && Asset != nullptr && Asset->IsA<CWorld>())
        {
            Tool = UI->FindTool<FWorldEditorTool>();
        }

        if (Tool == nullptr)
        {
            OutError = "No editor opened for that asset.";
            return false;
        }

        // The window name carries its id after a "###", which is what a caller addresses a tab by.
        const FString Full(*Tool->GetToolName());
        const int32 Hash = Full.Find("###");
        OutTabId = Hash == Constants::kIndexNone ? Full : Full.Mid(Hash + 3);
        return true;
    }
}
