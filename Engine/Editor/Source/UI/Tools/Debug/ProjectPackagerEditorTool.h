#pragma once
#include "Cooker/ProjectPackager.h"
#include "UI/Tools/EditorTool.h"

namespace Lumina
{
    // Picks what to package and shows the editor's package job, which carries on when this closes.
    class FProjectPackagerEditorTool : public FEditorTool
    {
    public:

        LUMINA_SINGLETON_EDITOR_TOOL(FProjectPackagerEditorTool)

        FProjectPackagerEditorTool(IEditorToolContext* Context)
            : FEditorTool(Context, "Package Project", nullptr)
        {}

        bool IsSingleWindowTool() const override { return true; }
        const char* GetTitlebarIcon() const override { return LE_ICON_PACKAGE_VARIANT; }

        void OnInitialize() override;
        void DrawHelpMenu() override;

    private:

        void DrawWindow(bool bIsFocused);
        void DrawProject();
        void DrawOptions();
        void DrawActions();
        void DrawChunks();
        void DrawLog();
        void Start(bool bBuildExecutable);

        // The output folder is empty until typed over, which follows the project and the server option.
        FPackageBuildOptions Options;
        int32                SelectedExtraFile      = -1;
        int32                SelectedExtraDirectory = -1;
        FString              StartError;
        bool                 bAutoScroll = true;
    };
}
