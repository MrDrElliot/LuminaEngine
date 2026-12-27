#pragma once

#include "imgui.h"
#include "Containers/Function.h"
#include "Containers/String.h"
#include "Core/Templates/Optional.h"

namespace Lumina
{
    // The editor's one open dialog, since ImGui allows only one modal chain at a time.
    class EDITOR_API FEditorModalManager
    {
    public:

        // DrawFunction returns true to close it. While another dialog is open only that one can ask for the next, by closing as it does.
        void CreateDialogue(const FString& Title, ImVec2 Size, TMoveOnlyFunction<bool()> DrawFunction, bool bBlocking = true, bool bCloseable = true);

        // Runs Action on the first frame with no dialog open, which is how one dialog leads to the next.
        void RunWhenFree(TMoveOnlyFunction<void()> Action) { PendingAction = Move(Action); }

        NODISCARD bool HasModal() const { return Active.IsSet(); }

        // A non-blocking modal is a plain window, so the tool behind it still looks focused unless this is asked.
        NODISCARD bool IsModalFocused() const { return Active.IsSet() && (Active->bBlocking || Active->bFocused); }

        // Runs the open modal's teardown while the tools it draws for still exist.
        void Dismiss();

        void DrawDialogue();

    private:

        struct FModal
        {
            FString                     Title;
            ImVec2                      Size;
            ImVec2                      OpenPos;
            TMoveOnlyFunction<bool()>   Draw;
            bool                        bBlocking = true;
            bool                        bCloseable = true;
            bool                        bOpen = true;
            bool                        bFocused = false;
        };

        void DrawBlocking();
        void DrawWindow();

        // Draws the dialog in the window just begun, and returns true when it is done.
        NODISCARD bool DrawContents();

        // Closes the dialog and shows the one it asked for, if any.
        void CloseActive();

        TOptional<FModal>           Active;
        TOptional<FModal>           Next;
        TMoveOnlyFunction<void()>   PendingAction;
        bool                        bDrawingActive = false;
    };
}
