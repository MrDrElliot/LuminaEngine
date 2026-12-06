#pragma once

#include "UI/Tools/AssetEditors/AssetEditorTool.h"

namespace Lumina
{
    class CEdGraphNode;

    // An asset editor whose document is one node graph, with a canvas, a details panel that follows the selected node, and a compile on every change.
    class EDITOR_API FNodeGraphAssetEditorTool : public FAssetEditorTool
    {
    public:

        // The graph is the GraphClass object of this name in the asset's package, made on the first open.
        FNodeGraphAssetEditorTool(IEditorToolContext* Context, CObject* InAsset, CClass* InGraphClass, FName InGraphObjectName = "NodeGraph");

        bool IsSingleWindowTool() const override { return false; }
        void OnInitialize() override;
        void OnDeinitialize(const FUpdateContext& UpdateContext) override;
        void Update(const FUpdateContext& UpdateContext) override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;
        void DrawToolMenu(const FUpdateContext& UpdateContext) override;
        void OnSave() override;

        CEdNodeGraph* GetActiveNodeGraph() override { return NodeGraph.Get(); }
        bool CompileNodeGraph(bool& bOutSucceeded, FString& OutLog) override;

    protected:

        // Saved dock layouts are keyed by these, so a tool that had its own names before keeps them.
        virtual const char* GetGraphWindowName() const { return "Graph"; }
        virtual const char* GetDetailsWindowName() const { return "Details"; }

        // Runs before the graph initializes, for a graph that has to know its asset first.
        virtual void OnGraphCreated(CEdNodeGraph* Graph) {}

        // Turns the canvas into the asset's runtime data, returning false with the reasons in OutLog when it cannot.
        virtual bool CompileGraph(CEdNodeGraph* Graph, FString& OutLog) = 0;

        virtual void OnGraphCompiled(bool bSucceeded) {}

        virtual void DrawDetails();

        // A compile that follows an edit leaves the package alone, since the edit already dirtied it.
        bool Compile(bool bMarkPackageDirty = true);

        void DrawCompileLog() const;

        TStrongObjectPtr<CEdNodeGraph> NodeGraph;

    private:

        CClass*       GraphClass = nullptr;
        FName         GraphObjectName;
        CEdGraphNode* SelectedNode = nullptr;
        FString       CompileLog;
        bool          bCompileFailed = false;
    };
}
