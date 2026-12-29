#include "EditorPCH.h"

#include "Session/SessionOps.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Containers/Algorithm.h"
#include "Core/Progress/SlowTask.h"
#include "Paths/Paths.h"
#include "Core/Application/Application.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/CoreEditorDelegates.h"
#include "Core/Object/Package/Package.h"
#include "Networking/NetBackend.h"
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
        bool IsUnderFolder(FStringView Path, FStringView Folder)
        {
            return Folder.IsEmpty() || Paths::IsAtOrUnder(Path, Folder);
        }

        // Each package under Folder once, with engine content only where it can be written.
        TVector<FFixedString> GatherPackagePaths(FStringView Folder, bool bWritableOnly)
        {
            const bool bEngineContentAllowed = !bWritableOnly || !Paths::IsInstalledBuild();
            THashSet<FName> Seen;
            TVector<FFixedString> PackagePaths;
            for (const FAssetDataPtr& Data : FAssetRegistry::Get().FindByPredicate([](const FAssetData&) { return true; }))
            {
                const FStringView Path(*Data->Path, Data->Path.Len());
                if ((bEngineContentAllowed || !Path.StartsWith("/Engine/")) && IsUnderFolder(Path, Folder) && Seen.TryAdd(FName(Path)))
                {
                    PackagePaths.Add(Data->Path);
                }
            }
            Algo::Sort(PackagePaths, [](const FFixedString& A, const FFixedString& B) { return FStringView(*A, A.Len()) < FStringView(*B, B.Len()); });
            return PackagePaths;
        }

        FEditorToolHost* FindHost()
        {
            return Global::GEditorEngine != nullptr ? Global::GEditorEngine->GetToolHost() : nullptr;
        }

        FEditorToolHost* RequireHost(FString& OutError)
        {
            FEditorToolHost* Host = FindHost();
            if (Host == nullptr)
            {
                OutError = "The editor has no tools running.";
            }
            return Host;
        }

        FEditorUI* RequireUI(FString& OutError)
        {
            FEditorUI* UI = FEditorUI::Get();
            if (UI == nullptr)
            {
                OutError = "This needs the editor window, and the editor is running headless.";
            }
            return UI;
        }

        FWorldEditorTool* FindSceneEditor()
        {
            FEditorToolHost* Host = FindHost();
            return Host != nullptr ? Host->FindTool<FWorldEditorTool>() : nullptr;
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
            FEditorToolHost* Host = FindHost();
            if (Host == nullptr || Host->GetSceneTargetTab().IsEmpty())
            {
                return RequireSceneEditor(OutError);
            }

            const FString& TargetTab = Host->GetSceneTargetTab();
            FEditorTool* Tool = Host->FindTab(TargetTab, OutError);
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

        // A player added to the session plays in its own window, whose world can be read and driven but has no undo history.
        CWorld* PlayedWorldOf(FEditorTool* Tool)
        {
            CWorld* World = Tool != nullptr && Tool->AsSceneEditor() == nullptr ? Tool->GetWorld() : nullptr;
            return World != nullptr && World->IsGameWorld() ? World : nullptr;
        }

        CWorld* FindTargetedPlayerWorld()
        {
            FEditorToolHost* Host = FindHost();
            if (Host == nullptr || Host->GetSceneTargetTab().IsEmpty())
            {
                return nullptr;
            }
            FString Ignored;
            return PlayedWorldOf(Host->FindTab(Host->GetSceneTargetTab(), Ignored));
        }

        FEditorTool* FindUndoTarget(FStringView Tab, FString& OutError)
        {
            if (Tab.IsEmpty())
            {
                return RequireSceneTarget(OutError);
            }

            FEditorToolHost* Host = RequireHost(OutError);
            return Host != nullptr ? Host->FindTab(Tab, OutError) : nullptr;
        }
    }

    bool SetSceneTarget(FStringView TabName, FString& OutError)
    {
        if (TabName.IsEmpty())
        {
            if (FEditorToolHost* Host = FindHost())
            {
                Host->SetSceneTargetTab(FString());
            }
            return true;
        }

        FEditorToolHost* Host = RequireHost(OutError);
        FEditorTool* Tool = Host != nullptr ? Host->FindTab(TabName, OutError) : nullptr;
        if (Tool == nullptr)
        {
            return false;
        }
        if (Tool->AsSceneEditor() == nullptr && PlayedWorldOf(Tool) == nullptr)
        {
            OutError = Lumina::Format("'{}' is neither a scene editor nor a player's window.", TabName);
            return false;
        }
        Host->SetSceneTargetTab(FString(TabName.GetData(), TabName.Len()));
        return true;
    }

    IEditorToolContext* GetToolContext()
    {
        return FindHost();
    }

    bool HasSceneEditor()
    {
        return FindSceneEditor() != nullptr;
    }

    ECS::FRegistry* GetSceneRegistry(FString& OutError)
    {
        if (CWorld* Played = FindTargetedPlayerWorld())
        {
            return &Played->GetEntityRegistry();
        }
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        return Tool != nullptr ? &Tool->GetSceneEntityRegistry() : nullptr;
    }

    CWorld* GetSceneWorld(FString& OutError)
    {
        if (CWorld* Played = FindTargetedPlayerWorld())
        {
            return Played;
        }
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
        if (FindTargetedPlayerWorld() != nullptr)
        {
            return true;
        }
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

    bool ParsePlayNetMode(FStringView NetMode, ENetMode& OutMode, FString& OutError)
    {
        const bool bNetworked = NetBackends::IsAvailable();
        if (NetMode.IsEmpty())            { OutMode = bNetworked ? ENetMode::ListenServer : ENetMode::Standalone; }
        else if (NetMode == "standalone") { OutMode = ENetMode::Standalone; }
        else if (NetMode == "listen")     { OutMode = ENetMode::ListenServer; }
        else if (NetMode == "client")     { OutMode = ENetMode::Client; }
        else
        {
            OutError = "NetMode must be standalone, listen or client.";
            return false;
        }

        if (OutMode != ENetMode::Standalone && !bNetworked)
        {
            OutError = "This project has no networking, so it can only play standalone. Enable the Networking plugin or add a CNetBackend class.";
            return false;
        }
        return true;
    }

    bool SetPlayNetwork(int32 NumPlayers, FStringView NetMode, FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        ENetMode Mode = ENetMode::Standalone;
        if (Tool == nullptr || !ParsePlayNetMode(NetMode, Mode, OutError))
        {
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

    bool AddPlayer(FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        if (!Tool->CanAddPlayer())
        {
            OutError = "A player can only be added while the game is playing.";
            return false;
        }
        Tool->RequestAddPlayer();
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

    bool StepFrame(FString& OutError)
    {
        FWorldEditorTool* Tool = RequireSceneEditor(OutError);
        if (Tool == nullptr)
        {
            return false;
        }
        Tool->StepPlaySession();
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

    FString FindPrefabPlacementRefusal(const CPrefab& Prefab)
    {
        const FSceneEditorTool* Tool = FindSceneTarget();
        return Tool != nullptr ? Tool->GetPrefabPlacementRefusal(Prefab) : FString();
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
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        return Tool != nullptr && Tool->ResyncPrefabInstance(InstanceRoot, OutError);
    }

    bool DetachPrefabInstance(ECS::FEntity InstanceRoot, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        return Tool != nullptr && Tool->DetachPrefabInstance(InstanceRoot, OutError);
    }

    bool ApplyPrefabChanges(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        return Tool != nullptr && Tool->ApplyPrefabChanges(InstanceRoot, Changes, OutError);
    }

    bool RevertPrefabChanges(ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes, FString& OutError)
    {
        FSceneEditorTool* Tool = RequireSceneTarget(OutError);
        return Tool != nullptr && Tool->RevertPrefabChanges(InstanceRoot, Changes, OutError);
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
        FEditorToolHost* Host = FindHost();
        FEditorTool* Owner = Host != nullptr ? Host->FindAssetEditor(Object) : nullptr;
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
        FEditorToolHost* Host = FindHost();
        if (Host == nullptr || !Functor)
        {
            return;
        }

        Host->ForEachTab([&Functor](const FEditorToolHost::FTabInfo& Tab)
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
            FEditorToolHost* Host = RequireHost(OutError);
            FEditorTool* Tool = Host != nullptr ? Host->FindTab(Tab, OutError) : nullptr;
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
        FEditorToolHost* Host = RequireHost(OutError);
        FEditorTool* Tool = Host != nullptr ? Host->FindTab(Tab, OutError) : nullptr;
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
        FEditorToolHost* Host = FindHost();
        FEditorTool* Tool = Host != nullptr && Asset != nullptr ? Host->FindAssetEditor(Asset) : nullptr;
        if (Tool != nullptr && Graph != nullptr)
        {
            Tool->AdoptNodeGraph(Graph);
        }
    }

    CWorld* GetTabWorld(FStringView Name, FString& OutError)
    {
        FEditorToolHost* Host = RequireHost(OutError);
        FEditorTool* Tool = Host != nullptr ? Host->FindTab(Name, OutError) : nullptr;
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
        FEditorUI* UI = FEditorUI::Get();
        if (UI == nullptr || !UI->BrowseToFolder(Folder, Search))
        {
            OutError = "The content browser is not open.";
            return false;
        }
        return true;
    }

    bool CloseTab(FStringView Name, bool bDiscardUnsaved, FString& OutError)
    {
        FEditorToolHost* Host = RequireHost(OutError);
        return Host != nullptr && Host->CloseTab(Name, bDiscardUnsaved, OutError);
    }

    TVector<FString> GetDirtyPackagePaths()
    {
        FEditorToolHost* Host = FindHost();
        TVector<FString> Paths;
        for (CPackage* Package : Host != nullptr ? Host->GatherUnsavedPackages() : FEditorEngine::GatherDirtyPackages())
        {
            Paths.Emplace(*Package->GetPackagePath());
        }
        return Paths;
    }

    bool SaveAll(uint32& OutSaved, TVector<FString>& OutFailedPaths, FString& OutError)
    {
        OutSaved = 0;
        if (FEditorToolHost* Host = FindHost())
        {
            FEditorToolHost::FSaveAllResult Result = Host->SaveAllDirtyPackagesSilently();
            OutSaved = Result.Saved;
            OutFailedPaths = Move(Result.FailedPaths);
        }
        else
        {
            // With no editor tabs open, every change is a plain package write.
            Global::GEditorEngine->GetMaterialCompiles().FinishPendingRecompiles();
            for (CPackage* Package : FEditorEngine::GatherDirtyPackages())
            {
                if (CPackage::SavePackage(Package, Package->GetPackagePath()))
                {
                    ++OutSaved;
                }
                else
                {
                    OutFailedPaths.Emplace(*Package->GetPackagePath());
                }
            }
        }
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

        if (FEditorToolHost* Host = FindHost())
        {
            if (FEditorTool* Tool = Host->FindAssetEditor(Asset))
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
        FCoreEditorDelegates::OnAssetSaved.Broadcast(Asset);
        return true;
    }

    bool Quit(EQuitUnsaved Unsaved, FString& OutError)
    {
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

        if (FEditorUI* UI = FEditorUI::Get())
        {
            UI->QuitWithoutPrompt();
        }
        else
        {
            FApplication::RequestExit();
        }
        return true;
    }

    bool OpenAsset(const FGuid& AssetGUID, FString& OutTabId, FString& OutError, bool bDiscardUnsaved)
    {
        FEditorToolHost* Host = RequireHost(OutError);
        if (Host == nullptr)
        {
            return false;
        }

        // Another world would otherwise wait on a save prompt that no agent can answer.
        const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(AssetGUID);
        FWorldEditorTool* WorldEditor = Host->FindTool<FWorldEditorTool>();
        const CWorld* Shown = WorldEditor != nullptr ? WorldEditor->GetWorld() : nullptr;
        if (Data != nullptr && Data->AssetClass == CWorld::StaticClass()->GetName() && Shown != nullptr && WorldEditor->IsUnsavedDocument())
        {
            const bool bSameWorld = Shown->GetGUID() == AssetGUID;
            if (!bDiscardUnsaved && !bSameWorld)
            {
                OutError = Lumina::Format("'{}' has unsaved changes. Save it first, or pass bDiscardUnsaved to drop them.", Shown->GetName().ToString());
                return false;
            }
            if (bDiscardUnsaved && bSameWorld)
            {
                // Let go of entirely, or opening it would find the edited world still in memory and just show that again.
                WorldEditor->OpenWorld(NewObject<CWorld>(nullptr, "Transient World", FGuid::New(), OF_Transient).Get());
                Object::Internal::FlushPendingDestroys();
            }
            else if (bDiscardUnsaved)
            {
                WorldEditor->DiscardUnsavedEdits();
            }
        }

        Host->OpenAssetEditor(AssetGUID);

        CObject* Asset = FindObject<CObject>(AssetGUID);
        FEditorTool* Tool = Asset != nullptr ? Host->FindAssetEditor(Asset) : nullptr;
        if (Tool == nullptr && Asset != nullptr && Asset->IsA<CWorld>())
        {
            Tool = Host->FindTool<FWorldEditorTool>();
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

    FResaveReport ResavePackages(FStringView Folder, bool bForce, bool bDryRun)
    {
        FResaveReport Report;
        const TVector<FFixedString> PackagePaths = GatherPackagePaths(Folder, true);
        const int32 CurrentVersion = Global::GPackageFileLuminaVersion.FileVersion;

        FScopedSlowTask Task((float)PackagePaths.Num(), "Resave Assets", "Checking package versions...");
        for (const FFixedString& Path : PackagePaths)
        {
            Task.EnterProgressFrame(1.0f, *Path);
            ++Report.Checked;

            TVector<uint8> Binary;
            FPackageHeader Header{};
            if (!CPackage::ReadPackageContainer(Path, Binary, Header))
            {
                Report.Failed.Emplace(*Path);
                continue;
            }
            if (!bForce && Header.Version >= CurrentVersion)
            {
                continue;
            }
            if (bDryRun)
            {
                Report.Resaved.Emplace(*Path);
                continue;
            }

            CPackage* Package = CPackage::LoadPackage(Path);
            const bool bLoaded = Package != nullptr && Package->FullyLoad();
            Global::GEditorEngine->GetMaterialCompiles().FinishPendingRecompiles();
            if (!bLoaded || !CPackage::SavePackage(Package, Path))
            {
                LOG_ERROR("Could not resave '{}', saved by package version {}.", *Path, Header.Version);
                Report.Failed.Emplace(*Path);
                continue;
            }
            Report.Resaved.Emplace(*Path);
        }

        LOG_INFO("Resave {} {} of {} packages in package version {}, and {} failed.",
            bDryRun ? "would rewrite" : "rewrote", Report.Resaved.Num(), Report.Checked, CurrentVersion, Report.Failed.Num());
        return Report;
    }

    TVector<FAssetIssue> ValidateAssets(FStringView Folder, bool bLoad, int32& OutChecked)
    {
        TVector<FAssetIssue> Issues;
        const auto AddIssue = [&Issues](FStringView Path, EAssetIssueSeverity Severity, FString Message)
        {
            Issues.Add({ FString(Path), Severity, Move(Message) });
        };

        FAssetRegistry& Registry = FAssetRegistry::Get();
        for (const FAssetGuidClash& Clash : Registry.GetGuidClashes())
        {
            const FStringView First(*Clash.FirstPath, Clash.FirstPath.Len());
            const FStringView Second(*Clash.SecondPath, Clash.SecondPath.Len());
            if (IsUnderFolder(First, Folder) || IsUnderFolder(Second, Folder))
            {
                AddIssue(First, EAssetIssueSeverity::Error,
                    Lumina::Format("Shares the GUID {} with {}, so neither loads. Delete the stale copy or duplicate it.", Clash.GUID, Second));
            }
        }

        const int32 CurrentVersion = Global::GPackageFileLuminaVersion.FileVersion;
        const TVector<FFixedString> PackagePaths = GatherPackagePaths(Folder, false);
        OutChecked = PackagePaths.Num();

        THashSet<FName> LoadedPackages;
        TOptional<FAssetValidatorSet> Validators;
        if (bLoad)
        {
            Validators.Emplace();
        }
        FScopedSlowTask Task((float)PackagePaths.Num(), "Validate Assets", "Checking packages...");
        for (const FFixedString& Path : PackagePaths)
        {
            Task.EnterProgressFrame(1.0f, *Path);
            const FStringView PathView(*Path, Path.Len());

            TVector<uint8> Binary;
            FPackageHeader Header{};
            if (!CPackage::ReadPackageContainer(Path, Binary, Header))
            {
                AddIssue(PathView, EAssetIssueSeverity::Error, "The file could not be read as a package.");
                continue;
            }
            if (Header.Version > CurrentVersion)
            {
                AddIssue(PathView, EAssetIssueSeverity::Error,
                    Lumina::Format("Saved in package version {}, newer than the {} this engine reads.", Header.Version, CurrentVersion));
                continue;
            }
            if (Header.Version < CurrentVersion)
            {
                AddIssue(PathView, EAssetIssueSeverity::Warning,
                    Lumina::Format("Saved in package version {} of {}. assets.resave updates it.", Header.Version, CurrentVersion));
            }

            const FAssetDataPtr Data = Registry.GetAssetByPath(PathView);
            if (Data != nullptr)
            {
                for (const FAssetDependency& Dependency : Data->Dependencies)
                {
                    // Primitive meshes and the default font are made in code, so they live in memory and never in the registry.
                    const bool bResolves = Registry.GetAssetByGUID(Dependency.TargetGUID) != nullptr
                        || Registry.GetTextAssetByGUID(Dependency.TargetGUID) != nullptr
                        || FindObject<CObject>(Dependency.TargetGUID) != nullptr;
                    if (!bResolves)
                    {
                        const bool bBreaksLoad = LoadsWithReferrer(Dependency.Type);
                        AddIssue(PathView, bBreaksLoad ? EAssetIssueSeverity::Error : EAssetIssueSeverity::Warning,
                            Lumina::Format("Its {} reference to {} names no asset.", LexToString(Dependency.Type), Dependency.TargetGUID));
                    }
                }
            }

            if (bLoad)
            {
                CPackage* Package = CPackage::LoadPackage(Path);
                if (Package == nullptr || !Package->FullyLoad())
                {
                    AddIssue(PathView, EAssetIssueSeverity::Error, "It failed to load.");
                    continue;
                }
                LoadedPackages.TryAdd(FName(PathView));

                if (CObject* Asset = Data != nullptr ? FindObject<CObject>(Data->AssetGUID) : nullptr)
                {
                    Issues.Append(Validators->Check(*Asset));
                }
            }
        }

        if (bLoad)
        {
            Global::GEditorEngine->GetMaterialCompiles().FinishPendingRecompiles();
            for (TObjectIterator<CMaterial> It; It; ++It)
            {
                CMaterial* Material = *It;
                CPackage* Package = Material->GetPackage();
                if (Package == nullptr || !Material->HasCompileFailed())
                {
                    continue;
                }
                const FFixedString PackagePath = Package->GetPackagePath();
                const FStringView PackagePathView(*PackagePath, PackagePath.Len());
                if (LoadedPackages.Contains(FName(PackagePathView)))
                {
                    AddIssue(PackagePathView, EAssetIssueSeverity::Error, Lumina::Format("{} fails to compile.", Material->GetName().ToString()));
                }
            }
        }

        LOG_INFO("Validated {} packages under '{}' and found {} issues.", OutChecked, Folder.IsEmpty() ? FStringView("everything") : Folder, Issues.Num());
        return Issues;
    }
}
