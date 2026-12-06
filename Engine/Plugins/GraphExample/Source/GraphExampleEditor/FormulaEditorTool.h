#pragma once

#include "Formula.h"
#include "FormulaGraph.h"
#include "UI/Tools/AssetEditors/NodeGraphAssetEditorTool.h"

namespace Lumina
{
    // The base supplies the canvas, the details panel, undo, save and the compile on every change.
    class FFormulaEditorTool : public FNodeGraphAssetEditorTool
    {
    public:

        LUMINA_EDITOR_TOOL(FFormulaEditorTool)

        FFormulaEditorTool(IEditorToolContext* Context, CObject* InAsset)
            : FNodeGraphAssetEditorTool(Context, InAsset, CFormulaGraph::StaticClass())
        {
        }

        const char* GetTitlebarIcon() const override { return LE_ICON_CALCULATOR; }

    protected:

        bool CompileGraph(CEdNodeGraph* Graph, FString& OutLog) override
        {
            return static_cast<CFormulaGraph*>(Graph)->Compile(*GetAsset<CFormula>(), OutLog);
        }
    };
}
