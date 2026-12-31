#include "RuntimePCH.h"
#include "GameDevUI.h"

#if USING(WITH_DEV_UI)

#include "Containers/StringFormat.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Application/Application.h"
#include "Core/Engine/Engine.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Object/Class.h"
#include "Core/Windows/Window.h"
#include "Core/Windows/WindowInput.h"
#include "Events/Event.h"
#include "Input/InputViewport.h"
#include "Paths/Paths.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/RenderManager.h"
#include "Tools/Image/ImageWrite.h"
#include "Tools/UI/ImGui/ImGuiRenderer.h"
#include "World/World.h"
#include "World/WorldManager.h"

#include <imgui.h>

namespace Lumina
{
    namespace
    {
        // Long enough for the startup map's first frames to present, so an -exec screenshot shows the game rather than a black window.
        constexpr int32 kExecStartDelayFrames = 90;

        // The overlay is reached through the engine that owns it.
        FGameDevUI* GetGameDevUI()
        {
            return Global::GEngine != nullptr ? static_cast<FGameDevUI*>(Global::GEngine->GetDevelopmentToolsUI()) : nullptr;
        }

        void ScreenshotCommand()
        {
            if (FGameDevUI* DevUI = GetGameDevUI())
            {
                DevUI->RequestScreenshot();
            }
        }

        void ToggleCommand()
        {
            if (FGameDevUI* DevUI = GetGameDevUI())
            {
                DevUI->SetOpen(!DevUI->IsOpen());
            }
        }

        void InspectCommand(const FConsoleArgs& Args)
        {
            if (FGameDevUI* DevUI = GetGameDevUI())
            {
                DevUI->Inspect(Args.Text);
            }
        }

        void QuitCommand()
        {
            if (Global::GEngine != nullptr)
            {
                Global::GEngine->RequestExitGame();
            }
        }

        FString ScreenshotPath()
        {
            const FStringView ProjectPath = Global::GEngine->GetProjectPath();
            const FString Folder = ProjectPath.IsEmpty()
                ? Paths::GetEngineDirectory() + "/Saved/Screenshots"
                : FString(*Paths::Combine(ProjectPath, "Saved", "Screenshots"));
            Paths::CreateDirectories(FStringView(*Folder, Folder.Len()));

            const PlatformTime::FDateTime Now = PlatformTime::LocalNow();
            return Lumina::Format("{}/Screenshot_{:04}{:02}{:02}_{:02}{:02}{:02}.png", Folder,
                Now.Year, Now.Month, Now.Day, Now.Hour, Now.Minute, Now.Second);
        }
    }

    void FGameDevUI::Initialize(const FUpdateContext& UpdateContext)
    {
        IImGuiRenderer* ImGuiRenderer = Render().GetImGuiRenderer();

        // Game modules link their own ImGui, so each one is pointed at this context before its first widget call.
        FModuleManager::Get().NotifyImGuiReady(ImGuiRenderer->GetImGuiContext(), ImGuiRenderer->GetImPlotContext());

        FConsoleRegistry::Get().RegisterCommand(FConsoleCommand("screenshot", "Saves the next frame to the project's Saved/Screenshots.", &ScreenshotCommand));
        FConsoleRegistry::Get().RegisterCommand(FConsoleCommand("quit", "Closes the game.", &QuitCommand));
        FConsoleRegistry::Get().RegisterCommand(FConsoleCommand("DevUI.Toggle", "Opens or closes the developer overlay, as the grave key does.", &ToggleCommand));
        FConsoleRegistry::Get().RegisterCommand(FConsoleCommand("UI.Inspect", "Opens or closes the inspector, which shows the elements, styles, data, events and timings of the pages on screen. With a selector it opens on the first element that matches.", &InspectCommand));
        Console.Register(Global::GApp->GetEventProcessor());

        if (Global::GCommandLine != nullptr)
        {
            // Split on semicolons, as -exec="DebugDraw.Enabled false;screenshot" lists several lines.
            if (const TOptional<FFixedString> Exec = Global::GCommandLine->Get("exec"); Exec.IsSet())
            {
                FStringView Remaining(*(*Exec), Exec->Len());
                while (!Remaining.IsEmpty())
                {
                    const int32 Split = Remaining.Find(';');
                    const FStringView Line = Split == Constants::kIndexNone ? Remaining : Remaining.Left(Split);
                    if (!Line.IsEmpty())
                    {
                        PendingExecLines.Emplace(Line.GetData(), Line.Len());
                    }
                    Remaining = Split == Constants::kIndexNone ? FStringView() : Remaining.Mid(Split + 1);
                }
            }
            SetOpen(Global::GCommandLine->Has("devui"));
        }

        // With the input pump, so a scripted key reaches the game the way a real one does, ahead of the frame that reads it.
        if (!PendingExecLines.IsEmpty())
        {
            ExecPumpHandle = FCoreDelegates::Get().OnInputPumped.AddMember(this, &FGameDevUI::RunPendingExecLines);
        }

        ApplyImGuiInputFlags();
    }

    void FGameDevUI::Deinitialize(const FUpdateContext& UpdateContext)
    {
        FCoreDelegates::Get().OnInputPumped.Remove(ExecPumpHandle);
        Console.Unregister(Global::GApp->GetEventProcessor());
        ApplyImGuiInputFlags();
    }

    void FGameDevUI::Inspect(FStringView Selector)
    {
        bInspecting = !Selector.IsEmpty() || !bInspecting;
        Inspector.Seek(Selector);
        if (!bInspecting)
        {
            Inspector.End();
        }
    }

    void FGameDevUI::RequestScreenshot()
    {
        PendingScreenshotTicket = Render().RequestWindowCapture();
        bScreenshotPending = true;
    }

    void FGameDevUI::ApplyImGuiInputFlags()
    {
        constexpr ImGuiConfigFlags PassThroughFlags = ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard | ImGuiConfigFlags_NoMouseCursorChange;
        ImGuiIO& IO = ImGui::GetIO();
        IO.ConfigFlags = Console.IsOpen() ? (IO.ConfigFlags & ~PassThroughFlags) : (IO.ConfigFlags | PassThroughFlags);
    }

    void FGameDevUI::OnEndFrame(const FUpdateContext& UpdateContext)
    {
        FinishPendingScreenshot();
        ApplyImGuiInputFlags();

        const ImGuiViewport* Main = ImGui::GetMainViewport();
        const FInputViewport* Active = FInputViewportRegistry::Get().GetActiveViewport();
        CWorld* World = Active != nullptr ? Active->GetWorld() : nullptr;
        const FVector2 Corner(Main->Pos.x, Main->Pos.y);
        const FVector2 Size(Main->Size.x, Main->Size.y);
        bInspecting = bInspecting && Inspector.DrawWindow(Corner, Size, World);
        Console.Draw(Corner, Size, World, &bKeepScriptWindowsVisible);

        if (!Console.IsOpen() && !bKeepScriptWindowsVisible)
        {
            return;
        }

        Global::GWorldManager->ForEachWorld([](CWorld& World)
        {
            if (World.IsGameWorld() && !World.IsSuspended())
            {
                World.GetDebug()->BroadcastDebugGui();
            }
        });
    }

    void FGameDevUI::RunPendingExecLines()
    {
        if (PendingExecLines.IsEmpty() || bScreenshotPending)
        {
            return;
        }

        bool bHasGameWorld = false;
        Global::GWorldManager->ForEachWorld([&bHasGameWorld](CWorld& World)
        {
            bHasGameWorld = bHasGameWorld || (World.IsGameWorld() && !World.IsSuspended());
        });
        FramesWithGameWorld = bHasGameWorld ? FramesWithGameWorld + 1 : 0;
        if (FramesWithGameWorld < kExecStartDelayFrames)
        {
            return;
        }

        if (ExecWaitSeconds > 0.0)
        {
            ExecWaitSeconds -= Global::GEngine->GetDeltaTime();
            return;
        }

        // One line a frame, so each sees the frame the line before it changed.
        const FString Line = Move(PendingExecLines[0]);
        PendingExecLines.RemoveAt(0);

        const FConsoleLineParts Parts = FConsoleRegistry::SplitLine(Line);
        if (RunExecDirective(Parts.Name, Parts.Value))
        {
            LOG_INFO("> {}", Parts.Line);
        }
        else
        {
            const FInputViewport* Active = FInputViewportRegistry::Get().GetActiveViewport();
            FConsoleRegistry::Get().ExecuteLine(Line, true, Active != nullptr ? Active->GetWorld() : nullptr);
        }
    }

    bool FGameDevUI::RunExecDirective(FStringView Name, FStringView Value)
    {
        if (Name == "wait")
        {
            ExecWaitSeconds = std::strtod(*FString(Value), nullptr);
            return true;
        }

        const bool bDown = Name == "keydown";
        if (!bDown && Name != "keyup")
        {
            return false;
        }

        // The reflected names are qualified, so W is matched as the tail of EKey::W.
        const FString Tail = Lumina::Format("::{}", Value);
        const TVector<TPair<FName, uint64>>& Keys = StaticEnum<EKey>()->Names;
        const auto Key = Algo::FindIf(Keys.begin(), Keys.end(), [&](const TPair<FName, uint64>& Entry)
        {
            const FString Qualified = Entry.Key.ToString();
            return Qualified == Value || Qualified.EndsWith(Tail);
        });

        FWindow* Window = Windowing::TryGetPrimaryWindowHandle();
        if (Key == Keys.end() || Window == nullptr)
        {
            LOG_WARN("-exec found no key named '{}', so '{}' did nothing.", Value, Name);
            return true;
        }

        FKeyInput Input;
        Input.Key      = static_cast<EKey>(Key->Value);
        Input.bPressed = bDown;
        Window->OnKey.Broadcast(Window, Input);
        return true;
    }

    void FGameDevUI::FinishPendingScreenshot()
    {
        FRenderManager::FWindowCapture Capture;
        if (!bScreenshotPending || !Render().TakeWindowCapture(PendingScreenshotTicket, Capture))
        {
            return;
        }
        bScreenshotPending = false;

        // The swapchain is BGRA and UI passes leave arbitrary alpha behind, which a PNG would show as holes.
        for (int32 Index = 0; Index + 3 < Capture.Pixels.Num(); Index += 4)
        {
            std::swap(Capture.Pixels[Index], Capture.Pixels[Index + 2]);
            Capture.Pixels[Index + 3] = 255;
        }

        const FString Path = ScreenshotPath();
        if (ImageWrite::WritePngFile(*Path, Capture.Width, Capture.Height, 4, Capture.Pixels.GetData(), Capture.Width * 4))
        {
            LOG_INFO("Saved screenshot ({}x{}) to {}", Capture.Width, Capture.Height, Path);
        }
        else
        {
            LOG_ERROR("Screenshot could not be written to {}", Path);
        }
    }
}

#endif
