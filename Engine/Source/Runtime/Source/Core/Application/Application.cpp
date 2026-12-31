#include "RuntimePCH.h"
#include "Application.h"
#include "Assets/AssetManager/AssetManager.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Engine/Engine.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Windows/Window.h"
#include "Core/Windows/WindowTypes.h"
#include "Events/Event.h"
#include "FileSystem/FileSystem.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "Paths/Paths.h"
#include "Log/Log.h"
#include "Renderer/RenderManager.h"
#include "Core/Diagnostics/BenchmarkRun.h"
#include "Core/Console/ConsoleVariable.h"

namespace Lumina
{
    RUNTIME_API FApplication* Global::GApp;

    namespace
    {
        // Takes -cvars=Name=Value,Name=Value after every module has registered its variables.
        void ApplyCommandLineConsoleVariables()
        {
            const TOptional<FFixedString> List = Global::GCommandLine != nullptr ? Global::GCommandLine->Get("cvars") : NullOpt;
            if (!List.IsSet())
            {
                return;
            }

            FStringView Remaining(*(*List), List->Len());
            while (!Remaining.IsEmpty())
            {
                const int32 Comma = Remaining.Find(',');
                const FStringView Entry = Comma == Constants::kIndexNone ? Remaining : Remaining.Left(Comma);
                Remaining = Comma == Constants::kIndexNone ? FStringView() : Remaining.Mid(Comma + 1);

                const int32 Equals = Entry.Find('=');
                const FStringView Name  = Entry.Mid(0, Equals);
                const FStringView Value = Equals == Constants::kIndexNone ? FStringView() : Entry.Mid(Equals + 1);
                if (Equals != Constants::kIndexNone && FConsoleRegistry::Get().SetValueFromString(Name, Value))
                {
                    LOG_DISPLAY("Console variable {} set to {} from the command line.", Name, Value);
                }
                else
                {
                    LOG_WARN("-cvars entry '{}' is not Name=Value for a registered console variable.", Entry);
                }
            }
        }
    }

    FApplication::FApplication() = default;
    FApplication::~FApplication() = default;

    int32 FApplication::Run()
    {
        LUMINA_PROFILE_SCOPE();

        ASSERT(Global::GEngine);

        LOG_TRACE("Initializing Lumina");

        InitializeCObjectSystem();
        Paths::InitializePaths();

        // A headless dedicated server has no window, no input viewport and no rendering surface.
        if (!Global::GIsHeadless)
        {
            CreateApplicationWindow();
        }

        EventProcessor.RegisterEventHandler(&FInputViewportRegistry::Get(), (int32)EInputLayer::Viewport);

        #if !WITH_EDITOR
        if (!Global::GIsHeadless)
        {
            PrimaryViewport = MakeUnique<FInputViewport>();
            const FUIntVector2 WinExtent = MainWindow->GetExtent();
            PrimaryViewport->SetWindowRect(0, 0, int(WinExtent.x), int(WinExtent.y));
            PrimaryViewport->SetRenderTargetSize(WinExtent.x, WinExtent.y);

            FInputViewportRegistry::Get().Register(PrimaryViewport.get());
            FInputViewportRegistry::Get().SetActiveViewport(PrimaryViewport.get());
            FInputViewportRegistry::Get().SetHoveredViewport(PrimaryViewport.get());
        }
        #endif

        auto ShutdownApplication = [this]
        {
            Global::GEngine->Shutdown();

            if (PrimaryViewport)
            {
                FInputViewportRegistry::Get().Unregister(PrimaryViewport.get());
                PrimaryViewport.reset();
            }
        };

        if (!Global::GEngine->Init())
        {
            LOG_ERROR("Engine startup failed.");
            ShutdownApplication();
            return 1;
        }

        ApplyCommandLineConsoleVariables();
        Benchmark::Start();

        // A present finishes on a worker the next frame joins, and the editor's layout settles over its first few frames.
        constexpr int32 FramesBeforeWindowShows = 6;
        const bool bPackageCheck = IsPackageCheck();
        int32 FramesUntilWindowShows = Global::GIsHeadless || bPackageCheck ? 0 : FramesBeforeWindowShows;

        // Long enough for the map to have ticked and drawn, and for a server to have finished opening it.
        constexpr int32 FramesInPackageCheck = 30;
        int32 PackageCheckFrames = 0;

        bool bEngineWantsExit = false;
        while(!bEngineWantsExit)
        {
            LUMINA_PROFILE_FRAME();

            Global::GEngine->MarkLoopStart();

            if (!Global::GIsHeadless)
            {
                // Waiting later than this costs a whole frame of input latency.
                FRenderManager* RenderManager = TryRender();
                if (RenderManager)
                {
                    RenderManager->WaitForFrameSlot();
                }

                {
                    LUMINA_PROFILE_SECTION("Pump Window Messages");
                    MainWindow->ProcessMessages();
                }
                if (RenderManager)
                {
                    RenderManager->MarkInputRead();
                }
                FCoreDelegates::Get().OnInputPumped.Broadcast();
            }

            bool bApplicationWantsExit = ShouldExit();

            // Evaluate input actions from the events just pumped, before anything reads them this frame.
            if (!Global::GIsHeadless)
            {
                LUMINA_PROFILE_SECTION("Input Begin Frame");
                FInputViewportRegistry::Get().BeginFrame(Global::GEngine->GetDeltaTime());
            }

            bEngineWantsExit = !Global::GEngine->Update(bApplicationWantsExit);

            if (FramesUntilWindowShows > 0 && --FramesUntilWindowShows == 0)
            {
                MainWindow->Show();
                OnMainWindowShown.Broadcast();
            }

            // A timed run ends itself, so the loop exits on the frame count rather than on a kill.
            if (Benchmark::IsActive() && !Benchmark::Tick(Global::GEngine->GetDeltaTime()))
            {
                bEngineWantsExit = true;
            }

            if (bPackageCheck && ++PackageCheckFrames == FramesInPackageCheck)
            {
                RequestedExitCode = Global::GEngine->HasOpenMap() ? 0 : 1;
                bEngineWantsExit = true;
            }

            if (!Global::GIsHeadless)
            {
                FInputViewportRegistry::Get().EndFrame();
            }
        }

        LOG_TRACE("Shutting down Lumina");

        ShutdownApplication();

        return RequestedExitCode;
    }

    void FApplication::WindowResized(FWindow* Window, const FUIntVector2& Extent)
    {
        if (!Window->IsWindowMinimized())
        {
            Global::GEngine->SetEngineViewportSize(Extent);

            if (PrimaryViewport)
            {
                PrimaryViewport->SetWindowRect(0, 0, int(Extent.x), int(Extent.y));
                PrimaryViewport->SetRenderTargetSize(Extent.x, Extent.y);
            }
        }
    }

    bool FApplication::IsPackageCheck()
    {
        return Global::GCommandLine != nullptr && Global::GCommandLine->Has("packagecheck");
    }

    void FApplication::RequestExit(int32 ExitCode)
    {
        if (Global::GApp != nullptr)
        {
            Global::GApp->bExitRequested = true;
            Global::GApp->RequestedExitCode = Global::GApp->RequestedExitCode != 0 ? Global::GApp->RequestedExitCode : ExitCode;
        }
    }

    void FApplication::CancelExit()
    {
        if (Global::GApp == nullptr)
        {
            return;
        }

        Global::GApp->bExitRequested = false;
        if (Global::GApp->MainWindow)
        {
            Global::GApp->MainWindow->CancelClose();
        }
    }

    void FApplication::CreateApplicationWindow()
    {
        (void)FWindow::OnWindowResized.AddMember(this, &FApplication::WindowResized);

        // The editor draws its own title bar and opens filling the screen, while a game's window follows the player's settings.
        MainWindow = new FWindow(FWindowSpecs{ .bStartMaximized = WITH_EDITOR != 0, .bShowTitlebar = !WITH_EDITOR, .bStartHidden = true });

        (void)MainWindow->OnKey.AddMember(this, &FApplication::ForwardKey);
        (void)MainWindow->OnChar.AddMember(this, &FApplication::ForwardChar);
        (void)MainWindow->OnTextEdit.AddMember(this, &FApplication::ForwardTextEdit);
        (void)MainWindow->OnTouch.AddMember(this, &FApplication::ForwardTouch);
        (void)MainWindow->OnMouseButton.AddMember(this, &FApplication::ForwardMouseButton);
        (void)MainWindow->OnMouseMove.AddMember(this, &FApplication::ForwardMouseMove);
        (void)MainWindow->OnScroll.AddMember(this, &FApplication::ForwardScroll);
        (void)MainWindow->OnFileDrop.AddMember(this, &FApplication::ForwardFileDrop);
        (void)MainWindow->OnCloseRequested.AddMember(this, &FApplication::ForwardClose);

        Windowing::SetPrimaryWindowHandle(MainWindow);
    }

    void FApplication::ForwardKey(FWindow* /*Window*/, const FKeyInput& Input)
    {
        if (Input.bPressed)
        {
            EventProcessor.Dispatch<FKeyPressedEvent>(Input.Key, Input.bCtrl, Input.bShift, Input.bAlt,
                Input.bSuper, Input.bRepeat);
        }
        else
        {
            EventProcessor.Dispatch<FKeyReleasedEvent>(Input.Key, Input.bCtrl, Input.bShift, Input.bAlt, Input.bSuper);
        }
    }

    void FApplication::ForwardChar(FWindow* /*Window*/, uint32 Codepoint)
    {
        EventProcessor.Dispatch<FCharInputEvent>(Codepoint);
    }

    void FApplication::ForwardTextEdit(FWindow* /*Window*/, const FTextEditInput& Input)
    {
        EventProcessor.Dispatch<FTextEditEvent>(Input.Text, Input.Cursor);
    }

    void FApplication::ForwardTouch(FWindow* /*Window*/, const FTouchInput& Input)
    {
        EventProcessor.Dispatch<FTouchEvent>(Input.Finger, Input.Phase, Input.X, Input.Y);
    }

    void FApplication::ForwardMouseButton(FWindow* /*Window*/, const FMouseButtonInput& Input)
    {
        if (Input.bPressed)
        {
            EventProcessor.Dispatch<FMouseButtonPressedEvent>(Input.Button, Input.X, Input.Y);
        }
        else
        {
            EventProcessor.Dispatch<FMouseButtonReleasedEvent>(Input.Button, Input.X, Input.Y);
        }
    }

    void FApplication::ForwardMouseMove(FWindow* /*Window*/, const FMouseMoveInput& Input)
    {
        EventProcessor.Dispatch<FMouseMovedEvent>(Input.X, Input.Y, Input.DeltaX, Input.DeltaY);
    }

    void FApplication::ForwardScroll(FWindow* /*Window*/, const FMouseScrollInput& Input)
    {
        EventProcessor.Dispatch<FMouseScrolledEvent>(EMouseKey::Scroll, Input.Delta);
    }

    void FApplication::ForwardFileDrop(FWindow* /*Window*/, const TVector<FFixedString>& Paths,
        float MouseX, float MouseY)
    {
        EventProcessor.Dispatch<FFileDropEvent>(Paths, MouseX, MouseY);
    }

    void FApplication::ForwardClose(FWindow* /*Window*/)
    {
        RequestExit();
    }

    bool FApplication::ShouldExit() const
    {
        if (Global::GIsHeadless)
        {
            return bExitRequested;
        }
        return MainWindow->ShouldClose() || bExitRequested;
    }
}
