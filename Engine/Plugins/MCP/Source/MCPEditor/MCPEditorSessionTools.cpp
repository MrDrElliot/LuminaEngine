#include "MCPEditorSessionTools.h"

#include <cmath>

#include "Agent/AgentAssetResolve.h"
#include "Agent/AgentGameThread.h"
#include "Agent/AgentToolRegistry.h"
#include "Containers/Algorithm.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Engine/Engine.h"
#include "Core/Engine/EngineURL.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Threading/Thread.h"
#include "Core/Windows/Window.h"
#include "Core/Windows/WindowInput.h"
#include "FileSystem/FileSystem.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "Log/Log.h"
#include "MCPEditorModule.h"
#include "MCPTextMatch.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/RenderManager.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Session/SessionOps.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Tools/Screenshot/MovieCapture.h"
#include "Tools/Screenshot/ScreenshotCapture.h"
#include "UI/Tools/EditorToolContext.h"
#include "World/World.h"
#include "World/WorldManager.h"

namespace Lumina::MCP
{
    namespace MCPEditorSessionToolsInternal
    {
        constexpr const char* GNoWorldEditorSession = "No world editor is open.";
        constexpr int32 GMaxInputHoldMilliseconds = 5000;
        constexpr float GMaxScriptReloadTimeoutSeconds = 300.0f;

        void FillEditorPlayState(SPlayState& Out)
        {
            FString Error;
            SessionOps::FPlayState State;
            (void)SessionOps::GetPlayState(State, Error);

            Out.bPlaying = State.bPlaying;
            Out.bPaused  = State.bPaused;
            Out.World    = State.World;
            Out.bEjected = State.bEjected;

            const FInputViewportRegistry& Viewports = FInputViewportRegistry::Get();
            Out.bGameInputFocused = Viewports.IsGameInputFocused();
            switch (Viewports.GetActiveEffectiveMouseMode())
            {
            case EMouseMode::Normal:   Out.MouseMode = "Normal";   break;
            case EMouseMode::Hidden:   Out.MouseMode = "Hidden";   break;
            case EMouseMode::Captured: Out.MouseMode = "Captured"; break;
            }
            if (const FInputViewport* Active = Viewports.GetActiveViewport())
            {
                switch (Active->GetContext().GetInputMode())
                {
                case EInputMode::Game:      Out.InputMode = "Game";      break;
                case EInputMode::UI:        Out.InputMode = "UI";        break;
                case EInputMode::GameAndUI: Out.InputMode = "GameAndUI"; break;
                }
            }
        }

        const char* EditorLogLevelName(ELogLevel Level)
        {
            switch (Level)
            {
            case ELogLevel::Trace:    return "Trace";
            case ELogLevel::Debug:    return "Debug";
            case ELogLevel::Info:     return "Info";
            case ELogLevel::Warn:     return "Warn";
            case ELogLevel::Error:    return "Error";
            case ELogLevel::Critical: return "Critical";
            default:                  return "Off";
            }
        }

        bool ParseEditorLogLevel(const FString& Text, ELogLevel& OutLevel)
        {
            for (uint8 Index = 0; Index <= static_cast<uint8>(ELogLevel::Critical); ++Index)
            {
                const ELogLevel Level = static_cast<ELogLevel>(Index);
                if (EqualsIgnoreCase(FStringView(EditorLogLevelName(Level)), FStringView(Text)))
                {
                    OutLevel = Level;
                    return true;
                }
            }

            return false;
        }

        // Injected input only reaches the viewport that owns input, which the editor moves only while its window is foreground.
        bool FocusEditorGameViewport(bool& bOutFocused)
        {
            return Agent::FGameThreadGate::Run([&bOutFocused]()
            {
                FInputViewportRegistry& Viewports = FInputViewportRegistry::Get();
                FString SceneError;
                CWorld* World = SessionOps::GetSceneWorld(SceneError);
                Viewports.TakeGameFocus(World != nullptr ? Viewports.FindViewportForWorld(World) : nullptr);
                bOutFocused = Viewports.GetActiveViewport() != nullptr;
            }, Agent::FGameThreadGate::GetDefaultTimeoutMilliseconds()) == Agent::EGameThreadResult::Ran;
        }

        void FillEditorWindowState(FWindow& Window, SWindowState& Out)
        {
            const FUIntVector2 Extent = Window.GetExtent();
            Out.Width  = (int32)Extent.x;
            Out.Height = (int32)Extent.y;
            Window.GetWindowPosition(Out.X, Out.Y);
            Out.bMinimized = Window.IsWindowMinimized();
            Out.bMaximized = Window.IsWindowMaximized();
        }

        FString StepEditorHistory(const SEditorHistoryParams& In, SEditorHistoryResult& Out)
        {
            const bool bUndo = In.Action == EEditorHistoryAction::Undo;
            FString SessionError;
            const FStringView Tab(In.Tab);
            if (Tab.IsEmpty() && !SessionOps::HasSceneEditor())
            {
                return GNoWorldEditorSession;
            }

            if (!SessionOps::HasUndoTarget(Tab, SessionError))
            {
                return SessionError;
            }

            if (Tab.IsEmpty() && SessionOps::IsSceneTargetSimulating())
            {
                return bUndo ? "Undo is blocked while playing in editor." : "Redo is blocked while playing in editor.";
            }

            for (int32 Step = 0; Step < Math::Max(In.Steps, 1) && (bUndo ? SessionOps::Undo(1, Tab) : SessionOps::Redo(1, Tab)) > 0; ++Step)
            {
                ++Out.Applied;
            }

            const SessionOps::FUndoState Undo = SessionOps::GetUndoState(Tab);
            Out.NextUndo = Undo.NextUndo;
            Out.NextRedo = Undo.NextRedo;

            if (Out.Applied == 0)
            {
                return bUndo ? "Nothing to undo." : "Nothing to redo.";
            }

            const FString& Next = bUndo ? Out.NextUndo : Out.NextRedo;
            return {};
        }

        FString StartEditorPlay(const SEditorPlayParams& In, SPlayState& Out)
        {
            FString SessionError;
            if (In.Players > 0 || !In.NetMode.IsEmpty())
            {
                const int32 Players = In.Players > 0 ? In.Players : 1;
                if (!SessionOps::SetPlayNetwork(Players, In.NetMode, SessionError))
                {
                    return SessionError;
                }
            }

            if (!SessionOps::StartPlay(SessionError))
            {
                FillEditorPlayState(Out);
                return SessionError;
            }

            LOG_INFO("[MCP] An agent started play-in-editor.");
            FillEditorPlayState(Out);
            return {};
        }

        FString ControlEditorPlay(EEditorPlayAction Action, SPlayState& Out)
        {
            if (!SessionOps::IsSimulating())
            {
                FillEditorPlayState(Out);
                return "Nothing is playing.";
            }

            FString SessionError;
            if (Action == EEditorPlayAction::AddPlayer)
            {
                const bool bAdded = SessionOps::AddPlayer(SessionError);
                FillEditorPlayState(Out);
                return bAdded ? FString() : SessionError;
            }
            if (Action == EEditorPlayAction::Stop)
            {
                SessionOps::StopPlay(SessionError);
                LOG_INFO("[MCP] An agent stopped play-in-editor.");
                FillEditorPlayState(Out);
                return {};
            }

            if (Action == EEditorPlayAction::Step)
            {
                SessionOps::StepFrame(SessionError);
            }
            else
            {
                SessionOps::SetPaused(Action == EEditorPlayAction::Pause, SessionError);
            }
            FillEditorPlayState(Out);
            return {};
        }

        FString ListEditorTabs(SEditorTabsResult& Out)
        {
            SessionOps::ForEachTab([&Out](const SessionOps::FTabInfo& Tab)
            {
                STabInfo Info;
                Info.Name      = Tab.Name;
                Info.Id        = Tab.Id;
                Info.AssetGuid = Tab.AssetGuid;
                Info.bUnsaved  = Tab.bUnsaved;
                Info.bFocused  = Tab.bFocused;
                Info.bClosable = Tab.bClosable;
                Out.Tabs.Add(Move(Info));
            });

            FString Text;
            for (const STabInfo& Tab : Out.Tabs)
            {
                Text.Append(Lumina::Format("{}{}{}\n", Tab.Name, Tab.bFocused ? " (focused)" : "", Tab.bUnsaved ? " *" : ""));
            }

            return {};
        }

        FString FocusEditorTab(const SEditorTabsParams& In, SEditorTabsResult& Out)
        {
            FString Error;
            Out.bDone = SessionOps::FocusTab(FStringView(In.Tab), Error);
            if (!Out.bDone)
            {
                return Error + " Call editor.tabs List.";
            }

            return {};
        }

        void ListEditorTools(SEditorToolsResult& Out)
        {
            Out.Tools.Reset();
            SessionOps::ForEachToolPanel([&Out](const SessionOps::FToolPanelInfo& Panel)
            {
                SEditorToolInfo& Info = Out.Tools.EmplaceGetRef();
                Info.Name  = Panel.Name;
                Info.bOpen = Panel.bOpen;
            });
        }

        FString ControlEditorTools(const SEditorToolsParams& In, SEditorToolsResult& Out)
        {
            if (In.Action != EEditorToolsAction::List)
            {
                if (In.Name.IsEmpty())
                {
                    return "Set Name to a tool from editor.tools List.";
                }

                FString Error;
                const bool bOpen = In.Action == EEditorToolsAction::Open;
                Out.bDone = bOpen ? SessionOps::OpenToolPanel(FStringView(In.Name), Error)
                                  : SessionOps::CloseToolPanel(FStringView(In.Name), Error);
                if (!Out.bDone)
                {
                    return Error;
                }
                return {};
            }

            ListEditorTools(Out);
            FString Text;
            for (const SEditorToolInfo& Tool : Out.Tools)
            {
                Text.Append(Lumina::Format("{}{}\n", Tool.Name, Tool.bOpen ? " (open)" : ""));
            }
            return {};
        }

        FString CloseEditorTab(const SEditorTabsParams& In, SEditorTabsResult& Out)
        {
            FString Error;
            Out.bDone = SessionOps::CloseTab(FStringView(In.Tab), In.bDiscardUnsaved, Error);
            if (!Out.bDone)
            {
                return Error;
            }

            return {};
        }

        FString FloatEditorTab(const SEditorTabsParams& In, SEditorTabsResult& Out)
        {
            if (In.Width <= 0 || In.Height <= 0)
            {
                return "Width and Height have to be positive.";
            }

            FString Error;
            Out.bDone = SessionOps::FloatTab(FStringView(In.Tab), FVector2((float)In.X, (float)In.Y),
                                             FVector2((float)In.Width, (float)In.Height), Error);
            if (!Out.bDone)
            {
                return Error;
            }
            return {};
        }

        FString TargetEditorTab(const SEditorTabsParams& In, SEditorTabsResult& Out)
        {
            FString Error;
            Out.bDone = SessionOps::SetSceneTarget(FStringView(In.Tab), Error);
            if (!Out.bDone)
            {
                return Error + " Call editor.tabs List.";
            }

            return {};
        }

        FString OpenEditorAsset(const FString& Asset, bool bDiscardUnsaved, SEditorOpenResult& Out)
        {
            const TOptional<FGuid> Guid = Agent::ParseAssetGuid(FStringView(Asset));
            if (!Guid.IsSet())
            {
                return Lumina::Format("'{}' is neither a GUID nor an asset path.", Asset);
            }

            FString Error;
            if (!SessionOps::OpenAsset(*Guid, Out.Tab, Error, bDiscardUnsaved))
            {
                return Error;
            }

            return {};
        }

        FString OpenEditorFile(const FString& Path, SEditorOpenResult& Out)
        {
            IEditorToolContext* Tools = SessionOps::GetToolContext();
            if (Tools == nullptr)
            {
                return "The editor UI is not running.";
            }
            if (!VFS::Exists(FStringView(*Path, Path.Len())))
            {
                return Lumina::Format("No file at '{}'.", Path);
            }
            Tools->OpenFileEditor(FStringView(*Path, Path.Len()));
            Out.Tab = Path;
            return {};
        }

        FString OpenEditorLevel(const FString& Level, bool bDiscardUnsaved, SEditorOpenResult& Out)
        {
            if (Global::GEngine == nullptr)
            {
                return "The engine is not running.";
            }

            const FURL Url = FURL::Parse(FStringView(*Level, Level.Len()));
            Out.Map = Url.Map;

            // With nothing playing there is no game to travel, so the level opens for editing instead of booting a second world.
            if (Global::GWorldManager == nullptr || Global::GWorldManager->GetPrimaryGameContext() == nullptr)
            {
                const FString AssetPath = Url.Map.EndsWith(".lasset") ? Url.Map : Url.Map + ".lasset";
                const TOptional<FGuid> Guid = Agent::ParseAssetGuid(FStringView(AssetPath));
                if (!Guid.IsSet())
                {
                    return Lumina::Format("No world asset at '{}'.", Url.Map);
                }
                FString Error;
                if (!SessionOps::OpenAsset(*Guid, Out.Tab, Error, bDiscardUnsaved))
                {
                    return Error;
                }
                return {};
            }

            Global::GEngine->OpenLevel(Url);
            return {};
        }

        FString SendEditorText(FEditorInputState& State, const SEditorInputParams& In, SEditorInputResult& Out)
        {
            if (!FocusEditorGameViewport(Out.bGameInputFocused))
            {
                return "The game thread did not pick up the focus change in time.";
            }

            // ImGui releases the keyboard at the next frame start, so text sent this frame would be swallowed.
            Threading::Sleep(100);

            const FStringView Text(In.Text);
            int32 Typed = 0;
            for (int32 i = 0; i < Text.Len(); ++Typed)
            {
                State.Characters.Enqueue(DecodeUTF8Codepoint(Text, i));
            }
            return {};
        }

        FString SendEditorMouse(FEditorInputState& State, const SEditorInputParams& In, SEditorInputResult& Out)
        {
            const bool bPress   = In.Action == "Tap" || In.Action == "Press";
            const bool bRelease = In.Action == "Tap" || In.Action == "Release";
            const bool bMove    = In.Action == "Move" || bPress || bRelease;
            if (!bMove)
            {
                return "Action has to be Tap, Press, Release or Move.";
            }
            if (In.Button < 0 || In.Button > 7)
            {
                return "Button has to be 0 to 7, where 0 is left.";
            }

            if (!FocusEditorGameViewport(Out.bGameInputFocused))
            {
                return "The game thread did not pick up the focus change in time.";
            }

            Out.X = In.X;
            Out.Y = In.Y;
            const int32 HoldMilliseconds = Math::Max(In.HoldMilliseconds > 0 ? In.HoldMilliseconds : 40, 1);

            double WindowX = In.X;
            double WindowY = In.Y;
            (void)Agent::FGameThreadGate::Run([&]()
            {
                if (FInputViewport* Viewport = FInputViewportRegistry::Get().GetActiveViewport())
                {
                    Viewport->GetContext().ContextToWindow(In.X, In.Y, WindowX, WindowY);
                }
            }, Agent::FGameThreadGate::GetDefaultTimeoutMilliseconds());

            FMouseMoveInput Move;
            Move.X = (float)WindowX;
            Move.Y = (float)WindowY;
            State.Moves.Enqueue(Move);

            // The move has to land before the button, or the click resolves against the old position.
            Threading::Sleep(HoldMilliseconds);

            auto Send = [&](bool bPressed)
            {
                FMouseButtonInput Button;
                Button.Button   = static_cast<EMouseKey>(In.Button);
                Button.bPressed = bPressed;
                Button.X        = (float)WindowX;
                Button.Y        = (float)WindowY;
                State.Buttons.Enqueue(Button);
            };

            if (bPress)
            {
                Send(true);
            }

            // Both halves in one pump would leave the button Held before any press edge is evaluated.
            if (bPress && bRelease)
            {
                Threading::Sleep(HoldMilliseconds);
            }

            if (bRelease)
            {
                Send(false);
            }

            return {};
        }

        FString SendEditorKey(FEditorInputState& State, const SEditorInputParams& In, SEditorInputResult& Out)
        {
            const bool bPress   = In.Action == "Tap" || In.Action == "Press";
            const bool bRelease = In.Action == "Tap" || In.Action == "Release";
            if (!bPress && !bRelease)
            {
                return "Action has to be Tap, Press or Release.";
            }

            if (!FocusEditorGameViewport(Out.bGameInputFocused))
            {
                return "The game thread did not pick up the focus change in time.";
            }

            const int32 HoldMilliseconds = Math::Max(In.HoldMilliseconds > 0 ? In.HoldMilliseconds : 100, 1);

            // ImGui releases the keyboard at the next frame start, so a key sent this frame would be swallowed.
            Threading::Sleep(HoldMilliseconds);

            auto Send = [&](bool bPressed)
            {
                FKeyInput Input;
                Input.Key      = In.Key;
                Input.bPressed = bPressed;
                Input.bCtrl    = In.bCtrl;
                Input.bShift   = In.bShift;
                Input.bAlt     = In.bAlt;
                State.Keys.Enqueue(Input);
            };

            if (bPress)
            {
                Send(true);
            }

            // Both halves in one pump would leave the key Held before any action edge is evaluated.
            if (bPress && bRelease)
            {
                Threading::Sleep(HoldMilliseconds);
            }

            if (bRelease)
            {
                Send(false);
            }

            return {};
        }

        FString SendEditorGamepad(const SEditorInputParams& In, SEditorInputResult& Out)
        {
            const bool bPress   = In.Action == "Tap" || In.Action == "Press";
            const bool bRelease = In.Action == "Tap" || In.Action == "Release";
            const bool bAxis    = In.Action == "Axis";
            const bool bUnplug  = In.Action == "Unplug";
            if (!bPress && !bRelease && !bAxis && !bUnplug)
            {
                return "Action has to be Tap, Press, Release, Axis or Unplug.";
            }
            if (!FocusEditorGameViewport(Out.bGameInputFocused))
            {
                return "The game thread did not pick up the focus change in time.";
            }

            const auto OnPads = [](const TFunction<void(FGamepadDevices&)>& Change)
            {
                return Agent::FGameThreadGate::Run([&Change]() { Change(FInputViewportRegistry::Get().GetGamepads()); }, Agent::FGameThreadGate::GetDefaultTimeoutMilliseconds()) == Agent::EGameThreadResult::Ran;
            };
            bool bDone = true;
            if (bAxis || bUnplug)
            {
                bDone = OnPads([&](FGamepadDevices& Pads)
                {
                    if (bUnplug)
                    {
                        Pads.StopPretending();
                        return;
                    }
                    Pads.Pretend(In.PadAxis, In.Value);
                });
            }
            if (bPress)
            {
                bDone = OnPads([&](FGamepadDevices& Pads) { Pads.Pretend(In.PadButton, true); });
            }
            if (bPress && bRelease)
            {
                Threading::Sleep(Math::Max(In.HoldMilliseconds > 0 ? In.HoldMilliseconds : 100, 1));
            }
            if (bRelease)
            {
                bDone = OnPads([&](FGamepadDevices& Pads) { Pads.Pretend(In.PadButton, false); }) && bDone;
            }
            return bDone ? FString() : FString("The game thread did not take the press in time.");
        }

        FString ViewEditorGraph(const SEditorGraphParams& In, SEditorGraphResult& Out)
        {
            FString Error;
            SessionOps::FGraphView View;
            if (!SessionOps::GetGraphView(FStringView(In.Tab), View, Error))
            {
                return Error + " Call editor.tabs List.";
            }

            Out.bDrawn    = View.bDrawn;
            Out.MinX      = View.MinX;
            Out.MinY      = View.MinY;
            Out.MaxX      = View.MaxX;
            Out.MaxY      = View.MaxY;
            Out.Zoom      = View.Zoom;
            Out.NodeCount = View.NodeCount;
            Out.Offscreen = Move(View.Offscreen);

            if (!Out.bDrawn)
            {
                return {};
            }

            return {};
        }

        FString FrameEditorGraph(const SEditorGraphParams& In, SEditorGraphResult& Out)
        {
            FString Error;
            Out.bDone = SessionOps::FrameGraph(FStringView(In.Tab), In.Nodes, Error);
            if (!Out.bDone)
            {
                return Error;
            }

            return {};
        }

        FString ArrangeEditorGraph(const SEditorGraphParams& In, SEditorGraphResult& Out)
        {
            FString Error;
            Out.bDone = SessionOps::ArrangeGraph(FStringView(In.Tab), Error);
            if (!Out.bDone)
            {
                return Error;
            }

            return {};
        }

        FString CopyEditorGraph(const SEditorGraphParams& In, SEditorGraphResult& Out)
        {
            FString Error;
            Out.bDone = SessionOps::CopyGraphNodes(FStringView(In.Tab), In.GraphPath, In.Nodes, Out.Text, Error);
            return Out.bDone ? FString() : Error;
        }

        FString PasteEditorGraph(const SEditorGraphParams& In, SEditorGraphResult& Out)
        {
            FString Error;
            Out.bDone = SessionOps::PasteGraphNodes(FStringView(In.Tab), In.GraphPath, FStringView(In.Text), In.X, In.Y, Out.Pasted, Error);
            return Out.bDone ? FString() : Error;
        }

        FString ReloadEditorScripts(const SScriptReloadParams& Params, SScriptReloadResult& Out)
        {
            if (!std::isfinite(Params.TimeoutSeconds) || Params.TimeoutSeconds < 0.0f || Params.TimeoutSeconds > GMaxScriptReloadTimeoutSeconds)
            {
                return Lumina::Format("TimeoutSeconds has to be between 0 and {}.", GMaxScriptReloadTimeoutSeconds);
            }

            if (!DotNet::IsInitialized())
            {
                return "The .NET host is not running, so there is nothing to reload.";
            }

            const int32 GateTimeout = Agent::FGameThreadGate::GetDefaultTimeoutMilliseconds();
            int32 Before = 0;
            int32 FinishedBefore = 0;
            if (Agent::FGameThreadGate::Run([&Before, &FinishedBefore]()
                {
                    Before = DotNet::GetScriptGeneration();
                    FinishedBefore = DotNet::GetFinishedScriptReloads();
                    DotNet::RequestScriptReload();
                }, GateTimeout) != Agent::EGameThreadResult::Ran)
            {
                return "The game thread did not pick up the reload request.";
            }

            Out.PreviousGeneration = Before;
            Out.Generation = Before;

            const double Deadline = PlatformTime::Seconds() + Params.TimeoutSeconds;
            int32 FailedResult = 0;
            while (PlatformTime::Seconds() < Deadline)
            {
                Threading::Sleep(50);

                int32 Now = Before;
                int32 Finished = FinishedBefore;
                int32 LastResult = 0;
                if (Agent::FGameThreadGate::Run([&Now, &Finished, &LastResult]()
                    {
                        Now = DotNet::GetScriptGeneration();
                        Finished = DotNet::GetFinishedScriptReloads();
                        LastResult = DotNet::GetLastScriptReloadResult();
                    }, GateTimeout) != Agent::EGameThreadResult::Ran)
                {
                    break;
                }
                if (Now != Before)
                {
                    Out.Generation = Now;
                    Out.bReloaded = true;
                    break;
                }
                // A failed compile never changes the generation, so the finished count is what ends the wait.
                if (Finished != FinishedBefore && LastResult != 0)
                {
                    FailedResult = LastResult;
                    break;
                }
            }

            if (FailedResult != 0)
            {
                return Lumina::Format(
                    "The reload failed with host error {} and the previous scripts stay loaded; editor.log_tail has the compiler output.",
                    FailedResult);
            }

            DotNet::FScriptDiagnostics Diagnostics{};
            bool bHaveDiagnostics = false;
            (void)Agent::FGameThreadGate::Run([&Diagnostics, &bHaveDiagnostics]()
                {
                    bHaveDiagnostics = DotNet::GetRuntimeDiagnostics(Diagnostics);
                }, GateTimeout);

            if (bHaveDiagnostics)
            {
                Out.AliveContexts = Diagnostics.AliveScriptAlcCount;
                Out.LoadedTypes = Diagnostics.LoadedTypeCount;
            }

            if (!Out.bReloaded)
            {
                return Lumina::Format(
                    "The reload is still queued after {} seconds; generation is still {}.",
                    Params.TimeoutSeconds, Out.Generation);
            }

            LOG_INFO("[MCP] An agent reloaded scripts; generation {} -> {}.", Before, Out.Generation);

            if (Out.LoadedTypes == 0)
            {
                return {};
            }

            return {};
        }

        // Waits off the game thread, since the copy rides along with a frame the editor has yet to present.
        FString CaptureEditorWindow(const SScreenshotParams& In, SScreenshotResult& Out, int32 GateTimeout)
        {
            uint64 Ticket = 0;
            if (Agent::FGameThreadGate::Run([&Ticket] { Ticket = Render().RequestWindowCapture(); }, GateTimeout)
                != Agent::EGameThreadResult::Ran)
            {
                return "The game thread did not pick up the capture.";
            }

            constexpr double kPresentTimeoutSeconds = 5.0;
            const double Deadline = PlatformTime::Seconds() + kPresentTimeoutSeconds;
            FRenderManager::FWindowCapture Capture;
            bool bTaken = false;
            while (!bTaken && PlatformTime::Seconds() < Deadline)
            {
                Threading::Sleep(16);
                bTaken = Render().TakeWindowCapture(Ticket, Capture);
            }
            if (!bTaken)
            {
                return "The editor presented no frame within 5 seconds, which a minimized window does.";
            }

            const Screenshot::FCaptureResult Saved = Screenshot::SaveWindowCapture(Capture.Pixels, Capture.Width, Capture.Height, In.OutputPath);
            if (!Saved.bSuccess)
            {
                return Saved.ErrorMessage.IsEmpty() ? FString("Writing the capture failed.") : Saved.ErrorMessage;
            }

            Out.Path   = Saved.OutputPath;
            Out.Width  = static_cast<int32>(Saved.ResolutionX);
            Out.Height = static_cast<int32>(Saved.ResolutionY);
            return {};
        }

        FString TailEditorLog(const SLogTailParams& In, SLogTailResult& Out)
        {
            ELogLevel MinLevel = ELogLevel::Info;
            if (!In.MinLevel.IsEmpty() && !ParseEditorLogLevel(In.MinLevel, MinLevel))
            {
                return "MinLevel has to be Trace, Debug, Info, Warn, Error or Critical.";
            }

            const int32 Count = In.Count > 0 ? In.Count : 50;
            Logging::FLogQueue& Queue = Logging::GetConsoleLogQueue();

            // Walked newest first so the cap keeps the recent lines, then flipped to read in order.
            for (int32 Index = Queue.Num(); Index > 0; --Index)
            {
                const FConsoleMessage& Entry = Queue[Index - 1];
                if (Entry.Level < MinLevel || !ContainsTextFold(FStringView(*Entry.Message), In.Contains))
                {
                    ++Out.Dropped;
                    continue;
                }

                if (Out.Lines.Num() >= Count)
                {
                    ++Out.Dropped;
                    continue;
                }

                SLogLine Line;
                Line.Time    = FString(*Entry.Time);
                Line.Logger  = FString(Entry.LoggerName.GetData(), Entry.LoggerName.Len());
                Line.Level   = EditorLogLevelName(Entry.Level);
                Line.Message = FString(*Entry.Message);
                Out.Lines.Add(Move(Line));
            }

            Algo::Reverse(Out.Lines.begin(), Out.Lines.end());

            FString Text;
            for (const SLogLine& Line : Out.Lines)
            {
                Text.Append(Lumina::Format("[{}] [{}] {}\n", Line.Time, Line.Level, Line.Message));
            }

            return {};
        }

        FString ExecEditorConsole(const SConsoleExecParams& In, SConsoleExecResult& Out)
        {
            const auto [Line, Name, Value] = FConsoleRegistry::SplitLine(FStringView(In.Line));

            if (Name.IsEmpty())
            {
                return "A console line is needed.";
            }

            // An agent has no business ending the process it is driving.
            for (const char* Denied : { "quit", "exit", "crash" })
            {
                if (Name == Denied)
                {
                    return Lumina::Format("'{}' is not allowed from an agent.", Name);
                }
            }

            // The world in front, the play world while playing, as the console over the viewport would run it.
            FString NoWorld;
            const FConsoleLineResult Result = FConsoleRegistry::Get().ExecuteLine(Line, false, SessionOps::GetSceneWorld(NoWorld));
            switch (Result.Kind)
            {
            case EConsoleLineResult::RanCommand:
                Out.Output = Result.Output.IsEmpty() ? FString("executed") : Result.Output;
                return {};
            case EConsoleLineResult::RejectedValue:
                return Lumina::Format("'{}' did not accept '{}'.", Name, Value);
            case EConsoleLineResult::ReadVariable:
            case EConsoleLineResult::SetVariable:
                Out.Output = Result.Value;
                return {};
            case EConsoleLineResult::Empty:
            case EConsoleLineResult::Unknown:
                break;
            }
            return Lumina::Format("No console command or variable named '{}'.", Name);
        }

        FString SetEditorWindow(const SWindowParams& In, SWindowState& Out)
        {
            FWindow* Window = Windowing::TryGetPrimaryWindowHandle();
            if (Window == nullptr)
            {
                return "There is no main window, which a headless editor does not have.";
            }

            if (In.Action == "Resize")
            {
                if (In.Width <= 0 || In.Height <= 0)
                {
                    return "Resize needs a positive Width and Height; use Minimize for a zero-size window.";
                }
                if (Window->IsWindowMaximized() || Window->IsWindowMinimized())
                {
                    Window->Restore();
                }
                Window->SetWindowSize(In.Width, In.Height);
            }
            else if (In.Action == "Move")
            {
                Window->SetWindowPosition(In.X, In.Y);
            }
            else if (In.Action == "Minimize")
            {
                Window->Minimize();
            }
            else if (In.Action == "Restore")
            {
                Window->Restore();
            }
            else if (In.Action == "Maximize")
            {
                Window->Maximize();
            }
            else if (In.Action != "Query")
            {
                return "Action has to be Query, Resize, Move, Minimize, Restore or Maximize.";
            }

            FillEditorWindowState(*Window, Out);
            return {};
        }

        FString SaveAllEditorPackages(SSaveAllResult& Out)
        {
            uint32 Saved = 0;
            FString Error;
            const bool bAllSaved = SessionOps::SaveAll(Saved, Out.Failed, Error);
            Out.Saved = (int32)Saved;
            if (!bAllSaved)
            {
                return Error;
            }

            FString WorldError;
            CWorld* SceneWorld = SessionOps::GetSceneWorld(WorldError);
            Out.bWorldUnsaved = SceneWorld != nullptr && SceneWorld->GetPackage() == nullptr;
            if (Out.bWorldUnsaved)
            {
                return {};
            }

            return {};
        }

        FString QuitEditor(const SQuitParams& In, SQuitResult& Out)
        {
            if (In.bSaveFirst && In.bDiscardUnsaved)
            {
                return "Pass bSaveFirst or bDiscardUnsaved, not both.";
            }

            const SessionOps::EQuitUnsaved Unsaved = In.bSaveFirst ? SessionOps::EQuitUnsaved::Save
                : In.bDiscardUnsaved ? SessionOps::EQuitUnsaved::Discard
                : SessionOps::EQuitUnsaved::Refuse;

            FString Error;
            Out.bQuitting = SessionOps::Quit(Unsaved, Error);
            if (!Out.bQuitting)
            {
                Out.Unsaved = SessionOps::GetDirtyPackagePaths();
                for (const FString& Path : Out.Unsaved)
                {
                    Error.Append(Lumina::Format(" {}", Path));
                }
                return Unsaved == SessionOps::EQuitUnsaved::Refuse
                    ? Error + " Call editor.save_all, or pass bSaveFirst or bDiscardUnsaved."
                    : Error;
            }

            LOG_INFO("[MCP] An agent closed the editor.");
            return {};
        }

        // Any thread on purpose: a tap needs the release to land a frame after the press.

        // Any, not GameThread: the reload is serviced at a fixed point in the frame, so polls have to let the game thread run.
    }

    using namespace MCPEditorSessionToolsInternal;

    void BindEditorInputPump()
    {
        if (FEditorInputState* State = FMCPEditorModule::GetEditorInput())
        {
            State->PumpedHandle = FCoreDelegates::Get().OnInputPumped.AddMember(State, &FEditorInputState::Forward);
        }
    }

    void UnbindEditorInputPump()
    {
        // The pump delegate outlives this DLL, so a stale entry would be destroyed after unload.
        if (FEditorInputState* State = FMCPEditorModule::GetEditorInput())
        {
            FCoreDelegates::Get().OnInputPumped.Remove(State->PumpedHandle);
            State->PumpedHandle = {};
        }
    }

    FString CaptureEditorScene(const SScreenshotParams& In, SScreenshotResult& Out)
    {
        Screenshot::ECaptureSource Source = Screenshot::ECaptureSource::FinalLDR;
        if (In.Source == "SceneHDR")
        {
            Source = Screenshot::ECaptureSource::SceneHDR;
        }
        else if (!In.Source.IsEmpty() && In.Source != "FinalLDR")
        {
            return "Source has to be FinalLDR, SceneHDR or EditorUI.";
        }

        Screenshot::FCaptureResult Captured;
        if (In.Tab.IsEmpty())
        {
            Captured = Screenshot::CaptureActiveWorld(Source, In.OutputPath);
        }
        else
        {
            FString Error;
            CWorld* World = SessionOps::GetTabWorld(FStringView(In.Tab), Error);
            IRenderScene* Scene = World != nullptr ? World->GetRenderer() : nullptr;
            if (Scene == nullptr)
            {
                return Error.IsEmpty() ? FString("That tab's world has no renderer right now.") : Error;
            }
            Captured = Screenshot::Capture(Scene, Source, In.OutputPath);
        }
        if (!Captured.bSuccess)
        {
            // A world with no viewport showing it has had its renderer reclaimed, so there is nothing to read back.
            return Captured.ErrorMessage.IsEmpty()
                ? FString("The capture failed.")
                : Captured.ErrorMessage + " Bring a world viewport tab to the front in the editor and try again.";
        }

        Out.Path   = Captured.OutputPath;
        Out.Width  = static_cast<int32>(Captured.ResolutionX);
        Out.Height = static_cast<int32>(Captured.ResolutionY);

        return {};
    }

    // A one-frame movie, because recording is what resizes the scene to an exact size while the viewport letterboxes.
    FString CaptureEditorSceneAtSize(const SScreenshotParams& In, SScreenshotResult& Out, int32 GateTimeout)
    {
        if (In.Width < 16 || In.Height < 16)
        {
            return "Width and Height have to be 16 or more, or both 0 for the viewport's own size.";
        }
        if (!In.Source.IsEmpty() && In.Source != "FinalLDR")
        {
            return "Width and Height capture FinalLDR, so leave Source empty.";
        }

        const FString OutputPath = In.OutputPath.IsEmpty() ? Screenshot::GenerateDefaultPath(Screenshot::ECaptureSource::FinalLDR) : In.OutputPath;
        const FString FrameDirectory = OutputPath + ".frames";

        MovieCapture::FSettings Settings;
        Settings.PngDirectory = FrameDirectory;
        Settings.Width = (uint32)In.Width;
        Settings.Height = (uint32)In.Height;
        Settings.FrameCount = 1;
        Settings.WarmupFrames = (uint32)Math::Max(In.WarmupFrames, 0);
        Settings.bRecordAudio = false;

        FString Error;
        bool bStarted = false;
        const auto StartOnTab = [&]
        {
            CWorld* World = In.Tab.IsEmpty() ? nullptr : SessionOps::GetTabWorld(FStringView(In.Tab), Error);
            if (!In.Tab.IsEmpty() && (World == nullptr || World->GetRenderer() == nullptr))
            {
                Error = Error.IsEmpty() ? Format("'{}' is not rendering right now. Bring it to the front with editor.tabs Focus and try again.", In.Tab) : Error;
                return;
            }
            Settings.World = World;
            bStarted = MovieCapture::Start(Move(Settings), Error);
        };
        if (Agent::FGameThreadGate::Run(StartOnTab, GateTimeout) != Agent::EGameThreadResult::Ran)
        {
            return "The game thread did not pick up the capture.";
        }
        if (!bStarted)
        {
            return Error;
        }

        constexpr double kRenderTimeoutSeconds = 60.0;
        const double Deadline = PlatformTime::Seconds() + kRenderTimeoutSeconds;
        MovieCapture::FStatus Status;
        while (!Status.bFinished && PlatformTime::Seconds() < Deadline
            && Agent::FGameThreadGate::Run([&Status] { Status = MovieCapture::GetStatus(); }, GateTimeout) == Agent::EGameThreadResult::Ran)
        {
            Threading::Sleep(16);
        }
        if (!Status.bFinished)
        {
            const bool bStopped = Agent::FGameThreadGate::Run([] { MovieCapture::Stop(); }, GateTimeout) == Agent::EGameThreadResult::Ran;
            Filesystem::RemoveTree(FStringView(*FrameDirectory, FrameDirectory.Len()));
            return bStopped ? FString("The world did not render a frame at that size within 60 seconds.")
                            : FString("The world did not render a frame at that size, and the game thread did not take the stop.");
        }

        const FString FramePath = FrameDirectory + "/Frame_00000.png";
        const bool bMoved = Status.Error.IsEmpty() && Status.FramesWritten > 0
            && Filesystem::Move(FStringView(*FramePath, FramePath.Len()), FStringView(*OutputPath, OutputPath.Len()));
        Filesystem::RemoveTree(FStringView(*FrameDirectory, FrameDirectory.Len()));
        if (!bMoved)
        {
            return Status.Error.IsEmpty() ? FString("The frame could not be written to ") + OutputPath : Status.Error;
        }

        Out.Path   = OutputPath;
        Out.Width  = (int32)Status.SourceWidth;
        Out.Height = (int32)Status.SourceHeight;
        return {};
    }

    void FEditorInputState::Forward()
    {
        FWindow* Window = Windowing::TryGetPrimaryWindowHandle();
        if (Window == nullptr)
        {
            return;
        }

        FKeyInput Input;
        while (Keys.TryDequeue(Input))
        {
            Window->OnKey.Broadcast(Window, Input);
        }

        uint32 Codepoint;
        while (Characters.TryDequeue(Codepoint))
        {
            Window->OnChar.Broadcast(Window, Codepoint);
        }

        // Moves before buttons, so a click is evaluated at the position it was aimed at.
        FMouseMoveInput Move;
        while (Moves.TryDequeue(Move))
        {
            // A real device reports the motion since its last position, which mouse-look games read rather than the position.
            if (bHasLastMove)
            {
                Move.DeltaX = Move.X - LastMoveX;
                Move.DeltaY = Move.Y - LastMoveY;
            }
            LastMoveX = Move.X;
            LastMoveY = Move.Y;
            bHasLastMove = true;
            Window->OnMouseMove.Broadcast(Window, Move);
        }

        FMouseButtonInput Button;
        while (Buttons.TryDequeue(Button))
        {
            Window->OnMouseButton.Broadcast(Window, Button);
        }
    }
}

namespace Lumina
{
    FString CEditorToolset::History(const SEditorHistoryParams& In, SEditorHistoryResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        return StepEditorHistory(In, Out);
    }

    FString CEditorToolset::Play(const SEditorPlayParams& In, SPlayState& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        if (!SessionOps::HasSceneEditor())
        {
            return GNoWorldEditorSession;
        }

        switch (In.Action)
        {
        case EEditorPlayAction::Start:
            return StartEditorPlay(In, Out);
        case EEditorPlayAction::State:
            FillEditorPlayState(Out);
            return {};
        default:
            return ControlEditorPlay(In.Action, Out);
        }
    }

    FString CEditorToolset::Tabs(const SEditorTabsParams& In, SEditorTabsResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        switch (In.Action)
        {
        case EEditorTabsAction::Focus:  return FocusEditorTab(In, Out);
        case EEditorTabsAction::Close:  return CloseEditorTab(In, Out);
        case EEditorTabsAction::Float:  return FloatEditorTab(In, Out);
        case EEditorTabsAction::Target: return TargetEditorTab(In, Out);
        default:                        return ListEditorTabs(Out);
        }
    }

    FString CEditorToolset::Tools(const SEditorToolsParams& In, SEditorToolsResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        return ControlEditorTools(In, Out);
    }

    FString CEditorToolset::Mode(const SEditorModeParams& In, SEditorModeResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        FString Error;
        if (!In.Mode.IsEmpty() && !SessionOps::SetEditorMode(FStringView(In.Mode), Error))
        {
            return Error;
        }
        if (!SessionOps::GetEditorModes(Out.Modes, Out.Active, Error))
        {
            return Error;
        }
        return {};
    }

    FString CEditorToolset::Open(const SEditorOpenParams& In, SEditorOpenResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        const int32 Set = (In.Asset.IsEmpty() ? 0 : 1) + (In.File.IsEmpty() ? 0 : 1) + (In.Level.IsEmpty() ? 0 : 1);
        if (Set != 1)
        {
            return Set == 0 ? "Set one of Asset, File or Level." : "Set only one of Asset, File or Level.";
        }

        if (!In.Asset.IsEmpty())
        {
            return OpenEditorAsset(In.Asset, In.bDiscardUnsaved, Out);
        }
        if (!In.File.IsEmpty())
        {
            return OpenEditorFile(In.File, Out);
        }
        return OpenEditorLevel(In.Level, In.bDiscardUnsaved, Out);
    }

    FString CEditorToolset::Input(const SEditorInputParams& In, SEditorInputResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        if (In.Kind != EEditorInputKind::Text && In.HoldMilliseconds > GMaxInputHoldMilliseconds)
        {
            return Lumina::Format("HoldMilliseconds has to be at most {}.", GMaxInputHoldMilliseconds);
        }

        FEditorInputState* State = FMCPEditorModule::GetEditorInput();
        if (State == nullptr)
        {
            return "The MCP editor module is not loaded.";
        }

        switch (In.Kind)
        {
        case EEditorInputKind::Mouse: return SendEditorMouse(*State, In, Out);
        case EEditorInputKind::Key:   return SendEditorKey(*State, In, Out);
        case EEditorInputKind::Gamepad: return SendEditorGamepad(In, Out);
        default:                      return SendEditorText(*State, In, Out);
        }
    }

    FString CEditorToolset::Graph(const SEditorGraphParams& In, SEditorGraphResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        switch (In.Action)
        {
        case EEditorGraphAction::Frame:   return FrameEditorGraph(In, Out);
        case EEditorGraphAction::Arrange: return ArrangeEditorGraph(In, Out);
        case EEditorGraphAction::Copy:    return CopyEditorGraph(In, Out);
        case EEditorGraphAction::Paste:   return PasteEditorGraph(In, Out);
        default:                          return ViewEditorGraph(In, Out);
        }
    }

    FString CEditorToolset::ContentBrowser(const SBrowseFolderParams& In, SBrowseFolderResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        FString Error;
        Out.bDone = SessionOps::BrowseContentFolder(FStringView(In.Folder), FStringView(In.Search), Error);
        if (!Out.bDone)
        {
            return Error;
        }
        return {};
    }

    FString CEditorToolset::ReloadScripts(const SScriptReloadParams& In, SScriptReloadResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        return ReloadEditorScripts(In, Out);
    }

    FString CEditorToolset::SaveAll(const SSaveAllParams&, SSaveAllResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        return SaveAllEditorPackages(Out);
    }

    FString CEditorToolset::Quit(const SQuitParams& In, SQuitResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        return QuitEditor(In, Out);
    }

    FString CEditorToolset::Window(const SWindowParams& In, SWindowState& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        return SetEditorWindow(In, Out);
    }

    FString CEditorToolset::Screenshot(const SScreenshotParams& In, SScreenshotResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        const int32 GateTimeout = Agent::FGameThreadGate::GetDefaultTimeoutMilliseconds();
        if (In.Source == "EditorUI")
        {
            return CaptureEditorWindow(In, Out, GateTimeout);
        }
        if (In.Width != 0 || In.Height != 0)
        {
            return CaptureEditorSceneAtSize(In, Out, GateTimeout);
        }

        FString Result = "The game thread did not run the capture.";
        if (Agent::FGameThreadGate::Run([&In, &Out, &Result] { Result = CaptureEditorScene(In, Out); }, GateTimeout)
            != Agent::EGameThreadResult::Ran)
        {
            return "The game thread did not pick up the capture.";
        }
        return Result;
    }

    FString CEditorToolset::LogTail(const SLogTailParams& In, SLogTailResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        return TailEditorLog(In, Out);
    }

    FString CEditorToolset::ConsoleExec(const SConsoleExecParams& In, SConsoleExecResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPEditorSessionToolsInternal;
        return ExecEditorConsole(In, Out);
    }
}
