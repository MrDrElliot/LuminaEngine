#include "ToolWindowRequests.h"

#include <imgui.h>
#include <imgui_internal.h>

namespace Lumina
{
    void FToolWindowRequests::Float(FString WindowName, const FVector2& Position, const FVector2& Size)
    {
        PendingFloat = { .WindowName = Move(WindowName), .Position = Position, .Size = Size };
    }

    void FToolWindowRequests::Apply()
    {
        if (!FocusTarget.IsEmpty())
        {
            ApplyFocus();
            FocusTarget.Reset();
        }
        if (!PendingFloat.WindowName.IsEmpty())
        {
            ApplyFloat();
        }
    }

    void FToolWindowRequests::ApplyFocus()
    {
        const ImGuiWindow* Window = ImGui::FindWindowByName(*FocusTarget);
        if (Window == nullptr)
        {
            return;
        }

        if (Window->DockNode != nullptr && Window->DockNode->TabBar != nullptr)
        {
            Window->DockNode->TabBar->NextSelectedTabId = Window->TabId;
        }
        ImGui::SetWindowFocus(*FocusTarget);
    }

    void FToolWindowRequests::ApplyFloat()
    {
        ImGuiWindow* Window = ImGui::FindWindowByName(*PendingFloat.WindowName);
        ImGuiDockNode* Root = Window != nullptr && Window->DockNode != nullptr ? ImGui::DockNodeGetRootNode(Window->DockNode) : nullptr;
        const bool bInMainLayout = Root != nullptr && Root->IsDockSpace();

        // The undock lands in the next NewFrame, so the placement waits a frame for it.
        if (bInMainLayout && !PendingFloat.bUndockQueued)
        {
            ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), Window);
            PendingFloat.bUndockQueued = true;
            return;
        }

        const ImVec2 Position(PendingFloat.Position.x, PendingFloat.Position.y);
        const ImVec2 Size(PendingFloat.Size.x, PendingFloat.Size.y);
        PendingFloat = {};

        if (Window == nullptr || bInMainLayout)
        {
            return;
        }

        // An always-tab-bar window floats in a node of its own, and the node owns the placement.
        if (Root != nullptr)
        {
            ImGui::DockBuilderSetNodePos(Root->ID, Position);
            ImGui::DockBuilderSetNodeSize(Root->ID, Size);
            return;
        }

        ImGui::SetWindowPos(Window, Position, ImGuiCond_Always);
        ImGui::SetWindowSize(Window, Size, ImGuiCond_Always);
    }
}
