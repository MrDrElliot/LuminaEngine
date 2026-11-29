#pragma once

#include "imgui.h"

// Lets one key press do one thing. A handler asks Consume(Key) instead of reading the key directly, so the
// first one to run in the frame claims the press and every later one sees nothing; frame order is priority.
// Escape is the main user: each press backs out of one thing (stop a drag, clear a handle, cancel a picker,
// deselect, stop play). Editor actions take part too: an Immediate one claims its key when it fires in
// Update, and an AfterViewport one fires at the end of the viewport only if nothing claimed its key first.
// ImGui's keyboard is global, so this is too, which lets edit modes use it without being handed the tool.
namespace Lumina::EditorKeyRouter
{
    namespace Detail
    {
        // Frame number + 1 on which each named key was last claimed, so zero-initialized means never.
        inline int ClaimedFrame[ImGuiKey_NamedKey_COUNT] = {};

        // The last frame a popup was open or a drag-and-drop was in flight, both of which ImGui cancels on Escape itself.
        inline int ImGuiEscapeStateFrame = -10;

        inline int* Slot(ImGuiKey Key)
        {
            if (Key < ImGuiKey_NamedKey_BEGIN || Key >= ImGuiKey_NamedKey_END)
            {
                return nullptr;
            }
            return &ClaimedFrame[Key - ImGuiKey_NamedKey_BEGIN];
        }
    }

    inline bool IsClaimed(ImGuiKey Key)
    {
        const int* Frame = Detail::Slot(Key);
        return Frame != nullptr && *Frame == ImGui::GetFrameCount() + 1;
    }

    // Marks Key as used this frame, for a handler that has already decided to act on it.
    inline void Claim(ImGuiKey Key)
    {
        if (int* Frame = Detail::Slot(Key))
        {
            *Frame = ImGui::GetFrameCount() + 1;
        }
    }

    // True once per frame: when Key was pressed this frame and nobody has claimed it yet. Claims it.
    inline bool Consume(ImGuiKey Key, bool bRepeat = false)
    {
        if (IsClaimed(Key) || !ImGui::IsKeyPressed(Key, bRepeat))
        {
            return false;
        }
        Claim(Key);
        return true;
    }

    // ImGui handles some Escapes itself inside NewFrame, before any of our code runs: it closes the top popup,
    // and cancels a drag-and-drop in flight (an Outliner or Content Browser drag, for example). By the time a
    // handler looks, the popup or drag is already gone and the press looks unused. Noting the state each frame
    // lets a handler see one was there a frame ago and leave the press alone.
    inline void NoteImGuiEscapeState()
    {
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)
            || ImGui::IsDragDropActive())
        {
            Detail::ImGuiEscapeStateFrame = ImGui::GetFrameCount();
        }
    }

    // True when a press of Escape this frame was most likely already used by ImGui to close a popup or cancel a drag.
    inline bool DidImGuiHandleEscape()
    {
        return Detail::ImGuiEscapeStateFrame >= ImGui::GetFrameCount() - 1;
    }
}
