#include "UIInspectorEditorTool.h"

#include "Containers/Algorithm.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "UI/Tools/EditorToolContext.h"
#include "World/World.h"
#include "World/WorldManager.h"

#include <imgui_internal.h>

namespace Lumina
{
    void FUIInspectorEditorTool::OnInitialize()
    {
        Inspector.Focus.OpenSource = [this](FStringView Path, int32 Line)
        {
            ToolContext->OpenFileEditor(Path);
            if (FEditorTool* Editor = ToolContext->FindFileEditor(Path))
            {
                Editor->JumpToLine(Line);
            }
        };

        for (int32 Index = 0; Index < int32(EUIInspectorPanel::Count); ++Index)
        {
            const EUIInspectorPanel Panel = EUIInspectorPanel(Index);
            CreateToolWindow(FUIInspector::NameOf(Panel), [this, Panel](bool)
            {
                if (Panel == EUIInspectorPanel::Elements)
                {
                    Inspector.DrawToolbar();
                    ImGui::Separator();
                }
                Inspector.DrawPanel(Panel);
            });
        }
    }

    void FUIInspectorEditorTool::OnDeinitialize(const FUpdateContext& UpdateContext)
    {
        Inspector.End();
    }

    void FUIInspectorEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FEditorTool::Update(UpdateContext);

        TVector<CWorld*> Worlds;
        Global::GWorldManager->ForEachWorld([&](CWorld& Each) { Worlds.Add(&Each); });
        Algo::StableSort(Worlds, [](const CWorld* A, const CWorld* B) { return A->IsGameWorld() && !B->IsGameWorld(); });
        Inspector.Begin(Worlds);
    }

    void FUIInspectorEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);

        ImGuiID Top = 0;
        ImGuiID Bottom = 0;
        ImGuiID Left = 0;
        ImGuiID Right = 0;
        ImGui::DockBuilderSplitNode(InDockspaceID, ImGuiDir_Down, 0.4f, &Bottom, &Top);
        ImGui::DockBuilderSplitNode(Top, ImGuiDir_Left, 0.45f, &Left, &Right);

        const auto Place = [this](EUIInspectorPanel Panel, ImGuiID Node) { ImGui::DockBuilderDockWindow(*GetToolWindowName(FUIInspector::NameOf(Panel)), Node); };
        Place(EUIInspectorPanel::Elements, Left);
        Place(EUIInspectorPanel::Details, Right);
        for (const EUIInspectorPanel Panel : { EUIInspectorPanel::Speed, EUIInspectorPanel::Models, EUIInspectorPanel::Events, EUIInspectorPanel::Problems })
        {
            Place(Panel, Bottom);
        }
    }

    void FUIInspectorEditorTool::DrawHelpMenu()
    {
        DrawHelpTextRow("Elements", "Every page as a tree. Press Pick, then click something in the viewport to find it here. Right click an element for more.");
        DrawHelpTextRow("Details", "The rules behind each style, the box, computed values and data of the chosen element. Values can be changed, which lasts until the page loads again.");
        DrawHelpTextRow("Speed", "How long each update of the pages took and what made it necessary. Click a bar to look at that update.");
        DrawHelpTextRow("Models", "The data models of the page, whose values can be changed, and the elements that read them.");
        DrawHelpTextRow("Events", "The events sent to the page and who heard them.");
        DrawHelpTextRow("Problems", "What pages and sheets were warned about since the editor started.");
    }
}
