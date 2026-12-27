#include "EditorToolModal.h"

#include "UI/SlowTaskModal.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"

namespace Lumina
{
    namespace
    {
        // The main viewport can be on another monitor, so anchor to the one containing the click.
        ImVec2 ModalAnchorCenter(ImVec2 ClickPos)
        {
            if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
            {
                const ImGuiPlatformIO& PlatformIO = ImGui::GetPlatformIO();
                for (int i = 0; i < PlatformIO.Monitors.Size; ++i)
                {
                    const ImGuiPlatformMonitor& Monitor = PlatformIO.Monitors[i];
                    if (ClickPos.x >= Monitor.WorkPos.x && ClickPos.x < Monitor.WorkPos.x + Monitor.WorkSize.x
                        && ClickPos.y >= Monitor.WorkPos.y && ClickPos.y < Monitor.WorkPos.y + Monitor.WorkSize.y)
                    {
                        return ImVec2(Monitor.WorkPos.x + Monitor.WorkSize.x * 0.5f, Monitor.WorkPos.y + Monitor.WorkSize.y * 0.5f);
                    }
                }
            }
            return ImGui::GetMainViewport()->GetCenter();
        }

        // A zero height keeps the width and fits the content every frame, so a short form has no empty tail.
        void SetNextModalSize(const ImVec2& Size)
        {
            if (Size.y <= 0.0f)
            {
                ImGui::SetNextWindowSize(ImVec2(Size.x, 0.0f), ImGuiCond_Always);
            }
            else
            {
                ImGui::SetNextWindowSize(Size, ImGuiCond_Appearing);
            }
        }

        bool WantsEscapeClose(bool bCloseable)
        {
            return bCloseable && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGuiX::ConsumeKeyPress(ImGuiKey_Escape);
        }
    }

    void FEditorModalManager::CreateDialogue(const FString& Title, ImVec2 Size, TMoveOnlyFunction<bool()> DrawFunction, bool bBlocking, bool bCloseable)
    {
        if (Active.IsSet() && !bDrawingActive)
        {
            return;
        }

        TOptional<FModal>& Slot = Active.IsSet() ? Next : Active;
        Slot.Emplace(FModal
        {
            .Title = Title, .Size = Size, .OpenPos = ImGui::GetMousePos(), .Draw = Move(DrawFunction), .bBlocking = bBlocking, .bCloseable = bCloseable,
        });
    }

    void FEditorModalManager::Dismiss()
    {
        PendingAction = nullptr;
        Next.Reset();
        Active.Reset();
    }

    void FEditorModalManager::CloseActive()
    {
        Active.Reset();
        if (Next.IsSet())
        {
            Active.Emplace(Move(*Next));
            Next.Reset();
        }
    }

    void FEditorModalManager::DrawDialogue()
    {
        if (Active.IsSet() && Active->bBlocking)
        {
            DrawBlocking();
        }
        else
        {
            if (Active.IsSet())
            {
                DrawWindow();
            }

            // With no blocking modal in the way, the slow-task popup owns the root modal scope.
            SlowTaskModal::Render();
        }

        if (PendingAction && !Active.IsSet())
        {
            TMoveOnlyFunction<void()> Action = Move(PendingAction);
            PendingAction = nullptr;
            Action();
        }
    }

    bool FEditorModalManager::DrawContents()
    {
        const bool bEscape = WantsEscapeClose(Active->bCloseable);
        bDrawingActive = true;
        const bool bDone = Active->Draw() || !Active->bOpen || bEscape;
        bDrawingActive = false;
        if (!bDone)
        {
            Next.Reset();
        }
        return bDone;
    }

    void FEditorModalManager::DrawBlocking()
    {
        ImGui::OpenPopup(*Active->Title);
        ImGui::SetNextWindowPos(ModalAnchorCenter(Active->OpenPos), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        SetNextModalSize(Active->Size);

        if (ImGui::BeginPopupModal(*Active->Title, Active->bCloseable ? &Active->bOpen : nullptr, ImGuiWindowFlags_NoCollapse))
        {
            const bool bDone = DrawContents();

            // ImGui allows only one modal chain, so sibling modals would close each other every frame.
            SlowTaskModal::Render();

            if (bDone)
            {
                ImGui::CloseCurrentPopup();
                CloseActive();
            }
            ImGui::EndPopup();
        }
        else if (!Active->bOpen)
        {
            // Without this teardown OpenPopup re-opens the modal every frame, blocking input invisibly.
            Active.Reset();
        }
    }

    void FEditorModalManager::DrawWindow()
    {
        ImGui::SetNextWindowPos(ModalAnchorCenter(Active->OpenPos), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        SetNextModalSize(Active->Size);

        const bool bVisible = ImGui::Begin(*Active->Title, Active->bCloseable ? &Active->bOpen : nullptr, ImGuiWindowFlags_NoCollapse);
        Active->bFocused = bVisible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (bVisible && DrawContents())
        {
            CloseActive();
        }
        ImGui::End();
    }
}
