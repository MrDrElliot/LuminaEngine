#pragma once

#include "Tools/UI/DevUI/UIInspector.h"
#include "UI/Tools/EditorTool.h"

namespace Lumina
{
    // Looks into the pages of every world that is open, playing ones first, and marks what it looks at in their viewports.
    class FUIInspectorEditorTool : public FEditorTool
    {
    public:

        LUMINA_SINGLETON_EDITOR_TOOL(FUIInspectorEditorTool)

        explicit FUIInspectorEditorTool(IEditorToolContext* Context)
            : FEditorTool(Context, "UI Inspector", nullptr)
        {}

        bool IsSingleWindowTool() const override { return false; }
        // Beside the viewport whose pages it shows, rather than in front of it.
        NODISCARD EToolPlacement GetPlacement() const override { return EToolPlacement::Floating; }
        const char* GetTitlebarIcon() const override { return LE_ICON_MAGNIFY; }

        void OnInitialize() override;
        void OnDeinitialize(const FUpdateContext& UpdateContext) override;
        void Update(const FUpdateContext& UpdateContext) override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;
        void DrawHelpMenu() override;

        NODISCARD FUIInspector& GetInspector() { return Inspector; }

    private:

        FUIInspector Inspector;
    };
}
