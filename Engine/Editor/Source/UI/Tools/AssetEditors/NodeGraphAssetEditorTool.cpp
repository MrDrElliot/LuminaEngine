#include "EditorPCH.h"
#include "NodeGraphAssetEditorTool.h"

#include "imgui.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"

namespace Lumina
{
    FNodeGraphAssetEditorTool::FNodeGraphAssetEditorTool(IEditorToolContext* Context, CObject* InAsset, CClass* InGraphClass, FName InGraphObjectName)
        : FAssetEditorTool(Context, *InAsset->GetName(), InAsset)
        , GraphClass(InGraphClass)
        , GraphObjectName(InGraphObjectName)
    {
    }

    void FNodeGraphAssetEditorTool::OnInitialize()
    {
        FAssetEditorTool::OnInitialize();

        CreateToolWindow(GetGraphWindowName(), [this](bool)
        {
            if (NodeGraph)
            {
                NodeGraph->DrawGraph();
            }
        });
        CreateToolWindow(GetDetailsWindowName(), [this](bool) { DrawDetails(); });

        NodeGraph = Cast<CEdNodeGraph>(Asset->GetPackage()->LoadObjectByName(GraphObjectName));
        if (NodeGraph == nullptr)
        {
            NodeGraph = NewObject<CEdNodeGraph>(GraphClass, Asset->GetPackage(), GraphObjectName);
        }

        OnGraphCreated(NodeGraph.Get());
        NodeGraph->Initialize();
        NodeGraph->SetTransactionManager(&GetTransactionManager());

        NodeGraph->SetNodeSelectedCallback([this](CEdGraphNode* Node)
        {
            if (Node == SelectedNode)
            {
                return;
            }

            SelectedNode = Node;
            if (Node != nullptr)
            {
                GetPropertyTable()->SetObject(Node, Node->GetClass());
            }
            else
            {
                GetPropertyTable()->SetObject(Asset.Get(), Asset->GetClass());
            }
        });

        NodeGraph->SetPreNodeDeletedCallback([this](const CEdGraphNode* Node)
        {
            if (Node == SelectedNode)
            {
                SelectedNode = nullptr;
                GetPropertyTable()->SetObject(nullptr, nullptr);
            }
        });
    }

    void FNodeGraphAssetEditorTool::OnDeinitialize(const FUpdateContext& UpdateContext)
    {
        if (NodeGraph)
        {
            NodeGraph->Shutdown();
            NodeGraph = nullptr;
        }
    }

    void FNodeGraphAssetEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::Update(UpdateContext);

        if (NodeGraph != nullptr && NodeGraph->NeedsCompile())
        {
            Compile(false);
        }
    }

    void FNodeGraphAssetEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        SplitDockingLayoutLeftRight(InDockspaceID, GetGraphWindowName(), GetDetailsWindowName(), 0.30f);
    }

    void FNodeGraphAssetEditorTool::DrawToolMenu(const FUpdateContext& UpdateContext)
    {
        if (ImGui::MenuItem(LE_ICON_RECEIPT_TEXT " Compile"))
        {
            Compile();
        }
    }

    void FNodeGraphAssetEditorTool::OnSave()
    {
        Compile();
        FAssetEditorTool::OnSave();
    }

    bool FNodeGraphAssetEditorTool::CompileNodeGraph(bool& bOutSucceeded, FString& OutLog)
    {
        bOutSucceeded = Compile();
        OutLog = CompileLog;
        return true;
    }

    bool FNodeGraphAssetEditorTool::Compile(bool bMarkPackageDirty)
    {
        if (!Asset.IsValid() || NodeGraph == nullptr)
        {
            return false;
        }

        CompileLog.Reset();
        bCompileFailed = !CompileGraph(NodeGraph.Get(), CompileLog);
        NodeGraph->MarkCompiled();

        if (!bCompileFailed && bMarkPackageDirty)
        {
            NotifyAssetDataChanged();
        }

        OnGraphCompiled(!bCompileFailed);
        return !bCompileFailed;
    }

    void FNodeGraphAssetEditorTool::DrawDetails()
    {
        DrawCompileLog();
        GetPropertyTable()->DrawTree();
    }

    void FNodeGraphAssetEditorTool::DrawCompileLog() const
    {
        if (CompileLog.IsEmpty())
        {
            return;
        }

        ImGui::PushStyleColor(ImGuiCol_Text, bCompileFailed ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", *CompileLog);
        ImGui::PopStyleColor();
        ImGui::Separator();
    }
}
