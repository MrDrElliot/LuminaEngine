#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Delegates/Delegate.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "Events/EventProcessor.h"
#include "Tools/UI/DevUI/UIInspector.h"

struct ImGuiInputTextCallbackData;

namespace Lumina
{
    class CWorld;

    // The console that drops down over a game viewport, in a packaged game and in the editor's play viewport alike.
    class RUNTIME_API FDevConsole
    {
    public:

        FDevConsole();
        FDevConsole(const FDevConsole&) = delete;
        FDevConsole& operator=(const FDevConsole&) = delete;

        // Joins the input chain, taking input ahead of the game while open and the toggle key only after the game passes on it.
        void Register(FEventProcessor& Processor);
        void Unregister(FEventProcessor& Processor);

        bool IsOpen() const { return bOpen; }
        void SetOpen(bool bInOpen);

        // The line being typed.
        FStringView GetInput() const { return InputBuffer; }

        // Draws along the top of the rectangle the world's viewport fills, while open, and the page inspector whenever that is on.
        void Draw(const FVector2& Min, const FVector2& Size, CWorld* World, bool* bKeepScriptWindowsVisible = nullptr);

    private:

        // Runs the lines typed since the last pump, and closes a console nobody drew since then.
        void Tick();


        struct FCaptureLayer : IEventHandler
        {
            FDevConsole* Owner = nullptr;
            bool OnEvent(FEvent& Event) override;
        };

        struct FToggleLayer : IEventHandler
        {
            FDevConsole* Owner = nullptr;
            bool OnEvent(FEvent& Event) override;
        };

        struct FPendingLine
        {
            FString Line;
            CWorld* World = nullptr;
        };

        void DrawLog();
        void DrawInput();
        void DrawSuggestions();
        void Submit(CWorld* World);
        static int InputCallback(ImGuiInputTextCallbackData* Data);
        int HandleInputCallback(ImGuiInputTextCallbackData* Data);
        // Console variable and command names containing Text, ignoring case, with those starting with it first.
        void GatherMatches(FStringView Text, TVector<FString>& Out) const;
        // What the matches are for, which is the text typed before Tab filled in one of them.
        FStringView GetStem(FStringView Word) const { return !Completed.IsEmpty() && Word == Completed ? FStringView(Stem) : Word; }

        static constexpr int32 kInputCapacity = 256;
        char                 InputBuffer[kInputCapacity] = {};
        TVector<FString>     History;
        TVector<FPendingLine> Pending;
        FString              Stem;
        FString              Completed;
        FDelegateHandle      PumpHandle;
        FCaptureLayer        Capture;
        FToggleLayer         Toggle;
        FUIInspector         Inspector;
        // An index into History while walking it with the arrow keys, or -1 at a fresh line.
        int32                HistoryPosition = -1;
        // How far down the console has slid, from 0 closed to 1 open.
        float                Drop = 0.0f;
        bool                 bOpen = false;
        bool                 bFocusInput = false;
        bool                 bDrawnSinceTick = false;
        bool                 bScrollToBottom = true;
    };
}
