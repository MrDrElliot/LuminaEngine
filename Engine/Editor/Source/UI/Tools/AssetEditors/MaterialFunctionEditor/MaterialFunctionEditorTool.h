#pragma once

#include "Core/Object/ObjectHandleTyped.h"
#include "UI/Tools/AssetEditors/AssetEditorTool.h"

namespace Lumina
{
    class CEdGraphNode;
    class CMaterialFunctionGraph;

    // Editor for CMaterialFunction with no 3D preview, since it inlines into materials. Save syncs the signature and validates.
    class FMaterialFunctionEditorTool : public FAssetEditorTool
    {
    public:

        LUMINA_EDITOR_TOOL(FMaterialFunctionEditorTool)

        FMaterialFunctionEditorTool(IEditorToolContext* Context, CObject* InAsset);

        bool IsSingleWindowTool() const override { return false; }
        bool ShouldGenerateThumbnailOnSave() const override { return false; }
        const char* GetTitlebarIcon() const override { return LE_ICON_FUNCTION; }

        void OnInitialize() override;

        CEdNodeGraph* GetActiveNodeGraph() override;
        bool CompileNodeGraph(bool& bOutSucceeded, FString& OutLog) override;
        void OnDeinitialize(const FUpdateContext& UpdateContext) override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;

        void DrawToolMenu(const FUpdateContext& UpdateContext) override;
        void OnSave() override;

    private:

        void DrawGraphWindow();
        void DrawPropertiesWindow();
        void DrawSignatureWindow();

        // Sorts by SortPriority then name, and runs a throwaway validation compile to surface node errors.
        void CompileAndSyncSignature();

        TStrongObjectPtr<CMaterialFunctionGraph> NodeGraph;
        CEdGraphNode*                      SelectedNode = nullptr;
        FString                            CompilationLog;
        bool                               bHasErrors = false;
    };
}
