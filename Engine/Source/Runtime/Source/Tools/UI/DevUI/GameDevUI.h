#pragma once

#include "Core/Delegates/Delegate.h"
#include "Tools/UI/DevelopmentToolUI.h"
#include "Tools/UI/DevUI/DevConsole.h"
#include "Tools/UI/DevUI/UIInspector.h"

namespace Lumina
{
    // A game build's developer overlay, the console over the game's viewport and every world's OnDebugGui windows while it is open.
    class FGameDevUI : public IDevelopmentToolUI
    {
    public:

        void Initialize(const FUpdateContext& UpdateContext) override;
        void Deinitialize(const FUpdateContext& UpdateContext) override;
        void OnEndFrame(const FUpdateContext& UpdateContext) override;

        bool IsOpen() const { return Console.IsOpen(); }
        void SetOpen(bool bInOpen) { Console.SetOpen(bInOpen); }

        // The inspector for the pages on screen, which can be used with the mouse while the console is open too.
        void Inspect(FStringView Selector);

        // Saves the next presented frame, overlay included, under the project's Saved/Screenshots.
        RUNTIME_API void RequestScreenshot();

    private:

        // A closed overlay still draws, so ImGui is told to leave the mouse, keyboard and cursor to the game.
        void ApplyImGuiInputFlags();

        void RunPendingExecLines();

        // The -exec lines the console cannot express, wait with seconds and keydown or keyup with a key name. False for any other line.
        bool RunExecDirective(FStringView Name, FStringView Value);
        void FinishPendingScreenshot();

        FDevConsole      Console;
        FUIInspector     Inspector;
        // Lines from -exec, run one a frame once a game world has had time to come up.
        TVector<FString> PendingExecLines;
        FDelegateHandle  ExecPumpHandle;
        double           ExecWaitSeconds = 0.0;
        int32            FramesWithGameWorld = 0;
        uint64           PendingScreenshotTicket = 0;
        bool             bScreenshotPending = false;
        bool             bInspecting = false;
        // Off by default, so closing the overlay hides every script's debug window with it.
        bool             bKeepScriptWindowsVisible = false;
    };
}
