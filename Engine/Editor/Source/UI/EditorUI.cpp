#include "EditorUI.h"

#include "Assets/AssetEvents.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Config/Config.h"
#include "Config/GameUserSettings.h"
#include "Config/Scalability.h"
#include "Containers/Algorithm.h"
#include "Core/Application/Application.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/CoreEditorDelegates.h"
#include "Core/Engine/Engine.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Plugin/PluginManager.h"
#include "Core/Profiler/Profile.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "Core/Windows/Window.h"
#include "Events/Event.h"
#include "Events/KeyCodes.h"
#include "Input/InputViewport.h"
#include "Log/Log.h"
#include "LuminaEditor.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Properties/NamePicker.h"
#include "Renderer/RenderManager.h"
#include "Scene/DefaultScene.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Settings/EditorSettings.h"
#include "Shell/AssetSearchDialog.h"
#include "Shell/RecentProjects.h"
#include "Shell/TracyLauncher.h"
#include "Thumbnails/AssetTilePainters.h"
#include "Thumbnails/ThumbnailManager.h"
#include "Tools/CodeWorkspace/CodeWorkspaceTool.h"
#include "Tools/ConsoleLogEditorTool.h"
#include "Tools/ContentBrowserEditorTool.h"
#include "Tools/Debug/UIInspectorEditorTool.h"
#include "Tools/EditorAssetActions.h"
#include "Tools/GamePreviewTool.h"
#include "Tools/Screenshot/MovieCapture.h"
#include "Tools/Screenshot/ScreenshotCapture.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"
#include "Tools/UI/ImGui/ImGuiModule.h"
#include "Tools/UI/ImGui/ImGuiRenderer.h"
#include "Tools/WorldEditorTool.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/WorldManager.h"
#include "implot.h"
#include <imgui_internal.h>

namespace Lumina
{
    // Lets one person test multiplayer gameplay, since the extra players then drive themselves like load-test bots.
    static TConsoleVar<bool> CVarPIEClientBots("Net.PIEClientBots", false,
        "Play-in-editor players past the first run as bots instead of reading input.");

    FEditorUI::FEditorUI()
        : ProjectDialogs(ModalManager, Global::GEditorEngine->GetBuildTool(), [this](FStringView ProjectFile) { LoadProject(ProjectFile); })
    {
    }

    bool FEditorUI::OnShortcutEvent(FEvent& Event)
    {
        if (!Event.IsA<FKeyPressedEvent>())
        {
            return false;
        }

        FKeyPressedEvent& Key = Event.As<FKeyPressedEvent>();
        if (Key.GetKeyCode() == EKey::F1 && Key.IsShiftDown() && !Key.IsRepeat()
            && WorldEditorTool != nullptr && WorldEditorTool->HasSimulatingWorld())
        {
            FInputViewportRegistry& Reg = FInputViewportRegistry::Get();
            Reg.SetGameInputFocused(!Reg.IsGameInputFocused());
            return true;
        }

        if (Key.GetKeyCode() == EKey::F8 && !Key.IsRepeat() && WorldEditorTool != nullptr)
        {
            WorldEditorTool->SetEjectedFromPlay(!WorldEditorTool->IsEjectedFromPlay());
            return true;
        }

        // Repeats, so holding the key plays the game back slowly.
        if (Key.GetKeyCode() == EKey::F10 && WorldEditorTool != nullptr && WorldEditorTool->HasSimulatingWorld())
        {
            WorldEditorTool->StepPlaySession();
            return true;
        }
        return false;
    }

    bool FEditorUI::OnEvent(FEvent& Event)
    {
        // Consume what ImGui owns so it does not fall through, and pass everything else to tools.
        const bool bIsMouseEvent =
               Event.IsA<FMouseMovedEvent>()
            || Event.IsA<FMouseButtonPressedEvent>()
            || Event.IsA<FMouseButtonReleasedEvent>()
            || Event.IsA<FMouseScrolledEvent>();

        const bool bIsKeyEvent =
               Event.IsA<FKeyPressedEvent>()
            || Event.IsA<FKeyReleasedEvent>()
            || Event.IsA<FCharInputEvent>();

        if (bIsMouseEvent || bIsKeyEvent)
        {
            const ImGuiIO& IO = ImGui::GetIO();
            if (bIsMouseEvent && IO.WantCaptureMouse)
            {
                return true;
            }
            if (bIsKeyEvent && IO.WantCaptureKeyboard)
            {
                return true;
            }
        }

        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool->OnEvent(Event))
            {
                return true;
            }
        }

        return false;
    }

    FEditorUI* FEditorUI::Get()
    {
        return Global::GEditorEngine != nullptr ? static_cast<FEditorUI*>(Global::GEditorEngine->GetDevelopmentToolsUI()) : nullptr;
    }

    FUIInspector* FEditorUI::GetPageInspector()
    {
        FUIInspectorEditorTool* Tool = FindTool<FUIInspectorEditorTool>();
        return Tool != nullptr ? &Tool->GetInspector() : nullptr;
    }

    void FEditorUI::Initialize(const FUpdateContext& UpdateContext)
    {
        // Before any tool exists, so a reinstance during startup still finds this holder.
        FObjectReferenceProviders::Register(this);
        AssetDeletedHandle = FCoreEditorDelegates::OnAssetDeleted.AddMember(this, &FEditorUI::OnAssetDeleted);
        AssetSavedHandle = FCoreEditorDelegates::OnAssetSaved.AddMember(this, &FEditorUI::OnAssetSaved);

        // A prefab save rewrites placed instances, and recording that keeps later undos from replaying stale entities.
        CPrefab::SetLoadedWorldRefreshHook([this](CWorld* World, bool bBegin)
        {
            for (FEditorTool* Tool : EditorTools)
            {
                if (Tool->AsSceneEditor() != nullptr && Tool->GetWorld() == World)
                {
                    bBegin ? Tool->BeginOutsideChange() : Tool->EndOutsideChange("Update Prefab Instances");
                }
            }
        });

        ImGuiContext* Context = Render().GetImGuiRenderer()->GetImGuiContext();
        ImPlotContext* PlotContext = Render().GetImGuiRenderer()->GetImPlotContext();
        // Editor links its own ImGui copy and is linked directly rather than loaded, so no module hook syncs it.
        ImGuiX::AdoptImGuiContext(Context, PlotContext);

        // Plugin DLLs link their own ImGui, so the module manager syncs every plugin that opted in.
        FModuleManager::Get().NotifyImGuiReady(Context, PlotContext);

        // Built before the first world loads, so its package hooks see every package from the start.
        (void)FThumbnailManager::Get();

        RegisterConsoleCommands();

        // Content-browser tiles that draw their own body (curves, etc) instead of a rendered thumbnail.
        AssetTilePainters::RegisterBuiltin();

        // A material block baked while its texture had no valid ResourceID holds the fallback forever.
        AssetDataChangedHandle = AssetEvents::OnAssetDataChanged().AddLambda([](CObject* Changed)
        {
            if (const CTexture* Texture = Cast<CTexture>(Changed))
            {
                const uint32 Refreshed = RefreshMaterialsReferencingTexture(Texture);
                if (Refreshed > 0)
                {
                    LOG_INFO("Refreshed texture bindings on {} material(s) after '{}' changed.",
                             Refreshed, *Texture->GetName());
                }
            }
        });

        // Editor owns input until the user hits Play (the registry flag defaults true so packaged builds work).
        FInputViewportRegistry::Get().SetGameInputFocused(false);

        ShortcutLayer.Owner = this;
        Global::GApp->GetEventProcessor().RegisterEventHandler(&ShortcutLayer, (int32)EInputLayer::EditorShortcuts);
        PlayConsole.Register(Global::GApp->GetEventProcessor());

        RegisterBuiltinEditorTools();
        RegisterBuiltinAssetActions();

        NamePicker::RegisterBuiltInSources();
        RegisterPropertyCustomizations();

        EditorWindowClass.ClassId                       = ImHashStr("EditorWindowClass");
        EditorWindowClass.DockingAllowUnclassed         = false;
        EditorWindowClass.ViewportFlagsOverrideSet      = ImGuiViewportFlags_NoAutoMerge;
        EditorWindowClass.ViewportFlagsOverrideClear    = ImGuiViewportFlags_NoTaskBarIcon;
        EditorWindowClass.ParentViewportId              = 0; // Top level window
        EditorWindowClass.DockingAlwaysTabBar           = true;

        // Held through a TStrongObjectPtr, since a project load can hand the tool a different world and free this.
        TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, "Transient World", FGuid::New(), OF_Transient);

        WorldEditorTool = CreateTool<FWorldEditorTool>(this, World.Get());
        Drawers.RegisterSettings();
        // They start undocked, living in the bottom status bar instead of a dock split.
        ContentBrowser = CreateDrawerTool<FContentBrowserEditorTool>(LE_ICON_FOLDER, "Content Browser", ImGuiMod_Ctrl | ImGuiKey_Space, this);
        ConsoleLogTool = CreateDrawerTool<FConsoleLogEditorTool>(LE_ICON_CONSOLE_LINE, "Output Log", ImGuiMod_Ctrl | ImGuiKey_J, this);

        // Play shows the player's saved quality, and stopping hands the editor its project values back.
        (void)WorldEditorTool->GetOnPreviewStartRequestedDelegate().AddLambda([this]()
        {
            StartGamePreviews();
            CGameUserSettings::Get().ApplyQuality();
        });
        (void)WorldEditorTool->GetOnAddPlayerRequestedDelegate().AddLambda([this]()
        {
            AddGamePreviewPlayer();
        });
        (void)WorldEditorTool->GetOnPreviewStopRequestedDelegate().AddLambda([this]()
        {
            StopGamePreviews();
            Scalability::RestoreProjectValues();
        });

        LoadStartupProject();

        // The default scene references engine content by path, so it waits until a project load populates the registry.
        if (WorldEditorTool->GetWorld() == World)
        {
            DefaultScene::PopulateWelcomeScene(World.Get());
        }
    }

    void FEditorUI::LoadStartupProject()
    {
        if (!Global::GEditorEngine->GetProjectName().IsEmpty())
        {
            OnProjectLoaded();
            return;
        }

        const FString StartupProject = GetDefault<CEditorSettings>()->StartupProject;
        if (!StartupProject.IsEmpty() && Filesystem::Exists(StartupProject))
        {
            LoadProject(StartupProject);
        }
        if (Global::GEditorEngine->GetProjectName().IsEmpty())
        {
            ProjectDialogs.ShowOpen();
        }
    }

    void FEditorUI::LoadProject(FStringView ProjectFile)
    {
        Global::GEditorEngine->LoadProject(ProjectFile);
        OnProjectLoaded();
    }

    void FEditorUI::OnProjectLoaded()
    {
        FCoreEditorDelegates::OnProjectLoaded.Broadcast();

        for (const FPluginLoadFailure& Failure : FPluginManager::Get().TakeLoadFailures())
        {
            ImGuiX::Notifications::NotifyError("Plugin {} did not load fully: {}.", Failure.Plugin, Failure.Reason);
        }

        SessionTabs.RequestRestore();
        ContentBrowser->RefreshContentBrowser();
        OpenEditorStartupMap();

        const FStringView ProjectDir  = Global::GEngine->GetProjectPath();
        const FStringView ProjectName = Global::GEngine->GetProjectName();
        if (ProjectDir.IsEmpty() || ProjectName.IsEmpty())
        {
            return;
        }

        // Normalized, since the join can double the slash.
        FFixedString ProjectFile = FormatAs<FFixedString>("{}/{}.lproject", ProjectDir, ProjectName);
        Paths::Normalize(ProjectFile);

        RecentProjects::Add(ProjectFile);
        GetMutableDefault<CEditorSettings>()->StartupProject = *ProjectFile;
        Global::GConfig->SaveSettings(CEditorSettings::StaticClass());
    }

    void FEditorUI::Deinitialize(const FUpdateContext& UpdateContext)
    {
        // ImGui saves again when its context dies after this, and without the handler that save would drop the docked drawers.
        if (ImGuiIO& IO = ImGui::GetIO(); IO.IniFilename != nullptr)
        {
            ImGui::SaveIniSettingsToDisk(IO.IniFilename);
            IO.IniFilename = nullptr;
        }
        Drawers.UnregisterSettings();

        StandaloneLauncher.Shutdown();
        FCoreEditorDelegates::OnAssetDeleted.Remove(AssetDeletedHandle);
        FCoreEditorDelegates::OnAssetSaved.Remove(AssetSavedHandle);
        FObjectReferenceProviders::Unregister(this);
        CPrefab::SetLoadedWorldRefreshHook({});
        Global::GApp->GetEventProcessor().UnregisterEventHandler(&ShortcutLayer);
        PlayConsole.Unregister(Global::GApp->GetEventProcessor());

        if (AssetDataChangedHandle.IsValid())
        {
            AssetEvents::OnAssetDataChanged().Remove(AssetDataChangedHandle);
            AssetDataChangedHandle = {};
        }

        StopWaitingForStartupMap();
        SessionTabs.StopTracking();
        ModalManager.Dismiss();

        AddPendingTools();
        ToolsPendingDestroy.Reset();

        while (!EditorTools.IsEmpty())
        {
            // Pops internally.
            DestroyTool(UpdateContext, EditorTools[0]);
        }

        ImGui::SetCurrentContext(nullptr);
    }

    void FEditorUI::OnToolDestroyed(FEditorTool* Tool)
    {
        SessionTabs.Forget(Tool);
        Drawers.Remove(Tool);
        GamePreviews.RemoveAll([Tool](const FGamePreviewTool* Preview) { return Preview == Tool; });

        const auto FileItr = Algo::FindIf(ActiveFileTools, [Tool](const auto& Pair) { return Pair.Value == Tool; });
        if (FileItr != ActiveFileTools.end())
        {
            ActiveFileTools.Remove(FileItr);
        }

        const auto Drop = [Tool](auto*& Held)
        {
            if (Held == Tool)
            {
                Held = nullptr;
            }
        };
        Drop(ContentBrowser);
        Drop(ConsoleLogTool);
        Drop(LastActiveTool);
        Drop(LastActiveWorldTool);
    }

    void FEditorUI::OnMinimizedFrame(const FUpdateContext& UpdateContext)
    {
        // Closed from the taskbar with work unsaved, so the window comes back up to ask about it.
        if (UnsavedChanges.TickExit())
        {
            Windowing::GetPrimaryWindowHandle()->Restore();
        }
    }

    void FEditorUI::OnStartFrame(const FUpdateContext& UpdateContext)
    {
        LUMINA_PROFILE_SCOPE();
        if (bImGuiTakesNextEscape)
        {
            ImGuiX::ConsumeKeyPress(ImGuiKey_Escape);
        }
        SyncImGuiInputFlags();

        const float DeltaSeconds = static_cast<float>(UpdateContext.GetDeltaTime());
        TitleStats.Update(DeltaSeconds);
        TitleBar.Draw([this] { DrawTitleBarMenu(); }, [this] { TitleStats.Draw(); }, TitleStats.GetWidth());

        // The status bar takes its height out of the work area before the dockspace fills what is left.
        Drawers.HandleShortcuts();
        HandleConsoleKey();
        Drawers.DrawStatusBar();
        DrawMainDockspace();

        WarnAboutDebugBuild();
        Windows.Apply();
        DrawImGuiWindows();
        UnsavedChanges.Tick(DeltaSeconds);

        DrawTools(UpdateContext);
        DestroyClosedTools(UpdateContext);
        AddPendingTools();

        Drawers.DrawOpenDrawer(UpdateContext);
        ModalManager.DrawDialogue();

        // A standalone launch waiting on its build finishes here, on the thread that may spawn it.
        StandaloneLauncher.Tick();
        SessionTabs.Tick();
        HandleGlobalShortcuts();
        ImpostorBaker.Tick();
    }

    void FEditorUI::OnEndFrame(const FUpdateContext& UpdateContext)
    {
        LUMINA_PROFILE_SCOPE();

        MovieCapture::Tick();

        for (FEditorTool* Tool : EditorTools)
        {
            Tool->EndFrame();
        }

        bImGuiTakesNextEscape = ImGuiX::WillImGuiTakeEscape();
    }
    
    double FEditorUI::GetToolWorldUpdateInterval(const CWorld* ToolWorld, bool bFocused) const
    {
        // Focused means the last tool with a world, since a material's node graph edits still want a live preview.
        if (bFocused || ToolWorld == nullptr)
        {
            return 0.0;
        }

        // A Game or Simulation world is PIE, and throttling it would stutter the thing being played.
        if (ToolWorld->GetWorldType() != EWorldType::Editor)
        {
            return 0.0;
        }

        const int32 BackgroundFPS = GetDefault<CEditorSettings>()->MaxBackgroundFPS;
        if (BackgroundFPS <= 0)
        {
            return 0.0;
        }

        return 1.0 / (double)BackgroundFPS;
    }

    void FEditorUI::WarnAboutDebugBuild()
    {
#if defined(LE_DEBUG)
        // On the first drawn frame, since startup runs before a notification can show.
        if (!bWarnedAboutDebugBuild)
        {
            bWarnedAboutDebugBuild = true;
            LOG_WARN("Running a DEBUG build. Performance is greatly reduced; use Development for normal work.");
            ImGuiX::Notifications::NotifyWarning("Debug build: performance is greatly reduced. Build in Development for normal editing and play.");
        }
#endif
    }

    // Backtick works like a game console, opening the log ready to type, unless a play viewport has the key for its own console.
    void FEditorUI::HandleConsoleKey()
    {
        if (ConsoleLogTool == nullptr || PlayConsole.IsOpen() || FInputViewportRegistry::Get().IsGameOwningInput()
            || !ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false) || ImGui::GetIO().KeyMods != ImGuiMod_None)
        {
            return;
        }

        if (ConsoleLogTool->IsCommandInputActive())
        {
            Drawers.Close(ConsoleLogTool);
        }
        else if (!ImGui::GetIO().WantTextInput && Drawers.Show(ConsoleLogTool))
        {
            ConsoleLogTool->FocusCommandInput();
        }
    }

    void FEditorUI::HandleGlobalShortcuts()
    {
        // Global routing yields to a focused window that routes or owns the key, such as the terminal.
        if (ImGui::Shortcut(ImGuiKey_F5, ImGuiInputFlags_RouteGlobal))
        {
            CMaterial::CreateDefaultMaterial();
        }
        if (ImGui::Shortcut(ImGuiKey_F7, ImGuiInputFlags_RouteGlobal))
        {
            LaunchTracyProfiler();
        }
        if (ImGui::Shortcut(ImGuiKey_F9, ImGuiInputFlags_RouteGlobal))
        {
            Screenshot::CaptureActiveWorld(Screenshot::ECaptureSource::FinalLDR);
        }
        if (ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_F9, ImGuiInputFlags_RouteGlobal))
        {
            Screenshot::CaptureActiveWorld(Screenshot::ECaptureSource::SceneHDR);
        }

        // Save All is global, unlike Ctrl+S, so handling it per-tool would fire it once per open tool.
        const ImGuiIO& IO = ImGui::GetIO();
        if (IO.KeyCtrl && IO.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false))
        {
            SaveAllDirtyPackages();
        }

        if (IO.KeyCtrl && IO.KeyShift && ImGui::IsKeyPressed(ImGuiKey_P, false))
        {
            ShowCommandPalette();
        }

        // The code workspace has a quick open and a reload binding of its own.
        if (LastActiveTool != nullptr && LastActiveTool->GetUniqueTypeID() == FCodeWorkspaceTool::s_toolTypeID)
        {
            return;
        }
        if (IO.KeyCtrl && !IO.KeyShift && !IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_P, false))
        {
            ShowAssetSearch(*this);
        }
        if (ImGuiX::IsShortcutPressed(GetDefault<CEditorSettings>()->ReloadScriptsHotkey, 0, ImGuiInputFlags_RouteGlobal))
        {
            DotNet::RequestScriptReload();
        }
    }

    void FEditorUI::DrawMainDockspace()
    {
        // Renamed so pre-footer-drawer layouts are orphaned and rebuilt with the world editor filling it.
        MainDockspaceID = ImGui::GetID("EditorDockSpaceV2");

        const ImGuiViewport* Viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(Viewport->WorkPos);
        ImGui::SetNextWindowSize(Viewport->WorkSize);
        ImGui::SetNextWindowViewport(Viewport->ID);

        // Without NoDocking this window can become the dragged one, and ImGui asserts docking it into itself.
        constexpr ImGuiWindowFlags WindowFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse
            | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus
            | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::Begin("EditorDockSpaceWindow", nullptr, WindowFlags);
        ImGui::PopStyleVar(3);

        if (ImGui::DockBuilderGetNode(MainDockspaceID) == nullptr)
        {
            ImGui::DockBuilderAddNode(MainDockspaceID, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderSetNodeSize(MainDockspaceID, ImGui::GetContentRegionAvail());
            ImGui::DockBuilderFinish(MainDockspaceID);

            // The Content Browser and Output Log default to footer drawers rather than a permanent bottom split.
            ImGui::DockBuilderDockWindow(*WorldEditorTool->GetToolName(), MainDockspaceID);
        }

        Drawers.DockPending(MainDockspaceID);

        ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, 0.0f);
        ImGui::DockSpace(MainDockspaceID, Viewport->WorkSize, 0, &EditorWindowClass);
        ImGui::PopStyleVar();
        ImGui::End();
    }

    void FEditorUI::DrawImGuiWindows()
    {
        if (ImGuiWindows.bDemo)
        {
            ImGui::ShowDemoWindow(&ImGuiWindows.bDemo);
        }
        if (ImGuiWindows.bStyleEditor)
        {
            ImGui::ShowStyleEditor();
        }
        if (ImGuiWindows.bPlotDemo)
        {
            ImPlot::ShowDemoWindow(&ImGuiWindows.bPlotDemo);
        }
    }

    void FEditorUI::DrawTools(const FUpdateContext& UpdateContext)
    {
        TVector<FEditorTool*> Closing;
        for (FEditorTool* Tool : EditorTools)
        {
            // Cleared up front, so a tool that skips DrawToolContents this frame never keeps last frame's focus.
            Tool->bIsActiveTool = false;

            // One in the footer has no window of its own, but still ticks so its per-frame logic runs.
            if (Drawers.IsInFooter(Tool))
            {
                Tool->Update(UpdateContext);
            }
            else if (!SubmitToolMainWindow(*Tool))
            {
                Closing.Add(Tool);
            }
        }

        for (FEditorTool* Tool : EditorTools)
        {
            if (Drawers.IsInFooter(Tool) || Closing.Contains(Tool))
            {
                continue;
            }

            // Every panel draws off the asset, so a tool whose asset was destroyed closes instead.
            if (Tool->HasLostAsset())
            {
                ToolsPendingDestroy.Enqueue(Tool);
                continue;
            }
            DrawToolContents(UpdateContext, *Tool);
        }

        CloseToolTabs(Move(Closing));
    }

    void FEditorUI::DestroyClosedTools(const FUpdateContext& UpdateContext)
    {
        while (!ToolsPendingDestroy.IsEmpty())
        {
            FEditorTool* Tool = ToolsPendingDestroy.Peek();
            ToolsPendingDestroy.Pop();

            // Deleting an asset queues its tool and the lost-asset check can queue it again the same frame.
            if (EditorTools.Contains(Tool))
            {
                DestroyTool(UpdateContext, Tool);
            }
        }
    }

    void FEditorUI::BakeFoliageImpostors()
    {
        if (WorldEditorTool != nullptr && WorldEditorTool->GetWorld() != nullptr)
        {
            ImpostorBaker.EnqueueFoliage(*WorldEditorTool->GetWorld());
        }
    }

    void FEditorUI::BakeSceneImpostors()
    {
        BakeFoliageImpostors();
        if (WorldEditorTool != nullptr && WorldEditorTool->GetWorld() != nullptr)
        {
            ImpostorBaker.EnqueueStaticMeshes(*WorldEditorTool->GetWorld());
        }
    }

    void FEditorUI::StartGamePreviews()
    {
        CWorld* Source = WorldEditorTool != nullptr ? WorldEditorTool->GetPIESourceWorld() : nullptr;
        if (Source == nullptr)
        {
            return;
        }

        const int32 NumPlayers = WorldEditorTool->GetPIEPlayerCount();
        for (int32 PlayerIndex = 1; PlayerIndex < NumPlayers; ++PlayerIndex)
        {
            StartGamePreviewPlayer(Source, PlayerIndex);
        }
    }

    void FEditorUI::AddGamePreviewPlayer()
    {
        CWorld* Source = WorldEditorTool != nullptr ? WorldEditorTool->GetPIESourceWorld() : nullptr;
        if (Source == nullptr)
        {
            return;
        }

        // The lowest free number, so closing a client window frees its number for the next one.
        for (int32 PlayerIndex = 1; PlayerIndex < FWorldEditorTool::MaxPlayers; ++PlayerIndex)
        {
            if (!Algo::AnyOf(GamePreviews, [PlayerIndex](const FGamePreviewTool* Preview) { return Preview->GetClientIndex() == PlayerIndex; }))
            {
                StartGamePreviewPlayer(Source, PlayerIndex);
                return;
            }
        }
        LOG_WARN("Play already has {} players, the most it takes.", FWorldEditorTool::MaxPlayers);
    }

    bool FEditorUI::StartGamePreviewPlayer(CWorld* Source, int32 PlayerIndex)
    {
        // Each call duplicates the editor source world, giving an independent, self-contained PIE world.
        CWorld* PreviewWorld = WorldEditorTool->StartPlayerWorld(Source, PlayerIndex);
        if (PreviewWorld == nullptr)
        {
            LOG_WARN("Failed to start PIE world for player {}", PlayerIndex + 1);
            return false;
        }

        if (CVarPIEClientBots.GetValue())
        {
            if (FWorldContext* BotContext = Global::GWorldManager->FindContext(PreviewWorld))
            {
                BotContext->bBot = true;
            }
        }

        // The tool owns the world, and PlayerIndex is the client number with player 1 in the main viewport.
        GamePreviews.Add(CreateTool<FGamePreviewTool>(this, PreviewWorld, PlayerIndex));
        return true;
    }

    void FEditorUI::StopGamePreviews()
    {
        for (FGamePreviewTool* Preview : GamePreviews)
        {
            ToolsPendingDestroy.Enqueue(Preview);
        }
        GamePreviews.Reset();
    }
}
