#include "RuntimePCH.h"
#include "Application.h"
#include "Assets/AssetManager/AssetManager.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Engine/Engine.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Windows/SplashScreen.h"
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

    int32 FApplication::Run([[maybe_unused]] int argc, [[maybe_unused]] char** argv)
    {
        LUMINA_PROFILE_SCOPE();

        ASSERT(Global::GEngine);

        LOG_TRACE("Initializing Lumina");

        PreInitStartup();

        // Up before anything slow, and closed once the main window shows its first frame.
        Splash::Show();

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

            Shutdown();
        };

        if (!Global::GEngine->Init())
        {
            LOG_ERROR("Engine startup failed.");
            Splash::Hide();
            ShutdownApplication();
            return 1;
        }

        ApplyCommandLineConsoleVariables();
        Benchmark::Start();

        Splash::SetStatus("Getting things ready...");

        bool bEngineWantsExit = false;
        
        // Skipping a few early frames gives us a more stable first-visible frame.
        int32 FramesBeforeShow = 6;
        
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

                MainWindow->ProcessMessages();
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
                FInputViewportRegistry::Get().BeginFrame(Global::GEngine->GetDeltaTime());
            }

            bEngineWantsExit = !Global::GEngine->Update(bApplicationWantsExit);

            // Shown only once the first frame is presented, so startup never shows a white, unpainted window.
            // A frame's present runs on a worker that the next FrameEnd joins, so the second Update is the first after a finished present.
            if (FramesBeforeShow > 0 && !Global::GIsHeadless && --FramesBeforeShow == 0)
            {
                // Main window first, so the desktop never shows through between the two.
                MainWindow->Show();
                Splash::Hide();
            }

            // A timed run ends itself, so the loop exits on the frame count rather than on a kill.
            if (Benchmark::IsActive() && !Benchmark::Tick(Global::GEngine->GetDeltaTime()))
            {
                bEngineWantsExit = true;
            }

            if (!Global::GIsHeadless)
            {
                FInputViewportRegistry::Get().EndFrame();
            }
        }

        LOG_TRACE("Shutting down Lumina");

        // Still open when the engine exits before its first shown frame.
        Splash::Hide();

        ShutdownApplication();

        return 0;
    }

    void FApplication::Shutdown()
    {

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

    void FApplication::RequestExit()
    {
        if (Global::GApp != nullptr)
        {
            Global::GApp->bExitRequested = true;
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

    void FApplication::PreInitStartup()
    {
        InitializeCObjectSystem();

        Paths::InitializePaths();
    }

    bool FApplication::CreateApplicationWindow()
    {
        (void)FWindow::OnWindowResized.AddMember(this, &FApplication::WindowResized);

        // The editor draws its own title bar, so it asks for a window without one.
        MainWindow = new FWindow(FWindowSpecs{ .bShowTitlebar = !WITH_EDITOR });

        (void)MainWindow->OnKey.AddMember(this, &FApplication::ForwardKey);
        (void)MainWindow->OnChar.AddMember(this, &FApplication::ForwardChar);
        (void)MainWindow->OnMouseButton.AddMember(this, &FApplication::ForwardMouseButton);
        (void)MainWindow->OnMouseMove.AddMember(this, &FApplication::ForwardMouseMove);
        (void)MainWindow->OnScroll.AddMember(this, &FApplication::ForwardScroll);
        (void)MainWindow->OnFileDrop.AddMember(this, &FApplication::ForwardFileDrop);
        (void)MainWindow->OnCloseRequested.AddMember(this, &FApplication::ForwardClose);

        Windowing::SetPrimaryWindowHandle(MainWindow);

        return true;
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
