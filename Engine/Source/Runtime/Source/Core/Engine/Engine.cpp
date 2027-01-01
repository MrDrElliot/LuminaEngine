#include "RuntimePCH.h"
#include "Engine.h"

#include "Audio/AudioContext.h"
#include "Audio/AudioSettings.h"
#include "Config/Config.h"
#include "Config/EngineSettings.h"
#include "Config/InputSettings.h"
#include "Core/Application/Application.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Diagnostics/HangWatchdog.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectReferenceProvider.h"
#include "Core/Plugin/PluginManager.h"
#include "Core/Profiler/GameplayProfiler.h"
#include "Core/Profiler/Profile.h"
#include "Core/Threading/Thread.h"
#include "Core/Windows/Window.h"
#include "FileSystem/FileSystem.h"
#include "FrameStats.h"
#include "Input/InputActionMap.h"
#include "Input/InputViewport.h"
#include "Log/Log.h"
#include "Memory/Allocators/Allocator.h"
#include "Networking/INetworkRuntime.h"
#include "Networking/NetBackend.h"
#include "Paths/Paths.h"
#include "Physics/Physics.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RHISwapchain.h"
#include "Renderer/TextureStreamingManager.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "TaskSystem/TaskSystem.h"
#include "TaskSystem/ThreadedCallback.h"
#include "Tools/FontManager/FontManager.h"
#include "Tools/PrimitiveManager/PrimitiveManager.h"
#include "Tools/UI/DevelopmentToolUI.h"
#include "Tools/UI/DevUI/GameDevUI.h"
#include "UI/UIManager.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/WorldManager.h"
#include "World/Entity/PersistentEntities.h"

#include "Assets/ContentPacks.h"
#include "SaveGame/SaveStorage.h"
#if defined(LUMINA_WITH_GPU_PROFILING)
#include "Renderer/GPUProfiler.h"
#endif
#if USING(WITH_EDITOR)
#include "TaskSystem/Scheduler/JobProfiler.h"
#endif

namespace Lumina
{
    RUNTIME_API FEngine* Global::GEngine;

    RUNTIME_API bool Global::GIsHeadless = false;

    // Offline rendering steps the game a fixed amount per frame however long each frame takes to draw.
    static TConsoleVar CVarFixedDeltaTime("Core.FixedDeltaTime", 0.0f, "Seconds every frame advances the game by, whatever it took to draw; 0 uses the real frame time");

    static TConsoleVar CVarPaceToDisplay("Core.PaceToDisplay", true, "Under FIFO present, advance each frame by whole display refresh intervals so motion stays even on screen");

    static TConsoleVar CVarTrimAllocatorCaches("Core.TrimAllocatorCaches", true, "Hand memory the heap has not needed for a few seconds back to the OS, such as what an unloaded level leaves");

    FEngine::FEngine()
        : SaveStorage(MakeUnique<FSaveStorageOwner>())
        , ContentPacks(MakeUnique<FContentPacks>())
    {
    }

    FEngine::~FEngine() = default;
    
    #if USING(WITH_DEV_UI)
    IDevelopmentToolUI* FEngine::CreateDevelopmentTools()
    {
        return Memory::New<FGameDevUI>();
    }
    #endif

    void FEngine::StartDevelopmentTools(EInputLayer Layer)
    {
        #if USING(WITH_DEV_UI)
        DeveloperToolUI.Reset(CreateDevelopmentTools());
        DeveloperToolUI->Initialize(UpdateContext);
        Global::GApp->GetEventProcessor().RegisterEventHandler(DeveloperToolUI.Get(), (int32)Layer);
        #endif
    }

    IDevelopmentToolUI* FEngine::GetActiveDevelopmentTools() const
    {
        #if USING(WITH_DEV_UI)
        return DeveloperToolUI.Get();
        #else
        return nullptr;
        #endif
    }

    // A headless editor still compiles shaders and draws thumbnails offscreen, while a headless game or server draws nothing.
    static bool ShouldCreateRenderer()
    {
        return !Global::GIsHeadless || USING(WITH_EDITOR);
    }

    struct FEngine::FBootTimer
    {
        FEngine& Engine;

        // Startup is a long serial chain, so -boottimings attributes it without attaching a profiler.
        const bool bEnabled = Global::GCommandLine->Has("boottimings");
        const double Start = PlatformTime::Seconds();
        double Last = Start;

        void Mark(const char* Name)
        {
            const double Now = PlatformTime::Seconds();
            if (bEnabled)
            {
                LOG_DISPLAY("[boot] {} {} ms", Name, (Now - Last) * 1000.0);
            }
            Last = Now;
        }

        void Total()
        {
            Last = Start;
            Mark("Total FEngine::Init");
        }

        void Stage(FStringView Name) const
        {
            Engine.OnStartupStage.Broadcast(Name);
        }
    };

    bool FEngine::Init()
    {
        LUMINA_PROFILE_SCOPE();

        PlatformTime::EnableHighResolutionTiming();

        FBootTimer Boot{ *this };

        // Finding and loading the GPU driver needs nothing from the engine, so it runs while the project mounts and the core systems start.
        FThread DriverThread;
        if (ShouldCreateRenderer())
        {
            DriverThread = FThread(FThreadOptions{ "Driver Preload" }, []
            {
                RHI::PreloadDriver();
            });
        }

        // Before anything can build an object, so a reinstance always sees every holder.
        FObjectReferenceProviders::Register(Global::GConfig);

        Boot.Stage("Mounting project files");
        const bool bProjectMounted = MountStartupFilesystems(Boot);

        Boot.Stage("Starting core systems");
        InitializeCoreSystems(Boot);

        // Joined first, since GLFW's own probe of the loader fails when another thread's first enumeration changes the count under it.
        if (DriverThread.Joinable())
        {
            DriverThread.Join();
        }

        Boot.Stage("Starting renderer");
        InitializeRendererAndParallelSubsystems(Boot, bProjectMounted);

        Boot.Stage("Registering engine types");
        InitializeReflectionAndWorld(Boot);

        if (bProjectMounted)
        {
            Boot.Stage("Loading project");
            StartProject();
        }
        Boot.Mark("StartProject");

        InitializeEditorTools(Boot);

        Boot.Stage("Building interface");
        InitializeUserInterface(Boot);

        Boot.Stage("Getting things ready...");
        LoadPluginPhase(EPluginLoadingPhase::PostEngineInit);
        FCoreDelegates::OnPostEngineInit.BroadcastAndClear();
        Boot.Mark("Phase PostEngineInit");
        Boot.Total();

        // The editor opens with no project, while a game has nothing to run without one.
        return WITH_EDITOR || bProjectMounted;
    }

    void FEngine::LoadPluginPhase(EPluginLoadingPhase Phase)
    {
        FPluginManager::Get().LoadModulesForPhase(Phase);
        RegisterPendingTypes();

        // A module's settings classes exist only from here, and their values may already be on disk.
        Global::GConfig->DiscoverAndLoadSettings();
    }

    void FEngine::PruneDerivedData(uint64 MaxBytes)
    {
        Jobs::Spawn(Jobs::EJobPriority::Background, [](FDerivedDataStore* Store, uint64 Budget) -> Jobs::TTask<void>
        {
            constexpr int32 kMaxIdleDays = 30;
            const FDerivedDataPruneResult Result = Store->Prune(Budget, kMaxIdleDays);
            if (Result.FilesRemoved > 0)
            {
                LOG_DISPLAY("Derived data: removed {} old files ({} MB), leaving {} ({} MB).",
                    Result.FilesRemoved, Result.BytesRemoved >> 20, Result.FilesKept, Result.BytesKept >> 20);
            }
            co_return;
        }, &DerivedData, MaxBytes);
    }

    bool FEngine::MountStartupFilesystems(FBootTimer& Boot)
    {
        FPluginManager::Get().DiscoverEnginePlugins();
        Boot.Mark("DiscoverEnginePlugins");

        // A packaged game's engine directory holds only what it writes, and its resources come from the pak.
        const FString& EngineDir = Paths::GetEngineDirectory();
        if (!Paths::IsPackagedGame() && !EngineDir.IsEmpty() && Filesystem::Exists(EngineDir))
        {
            VFS::Mount<VFS::FNativeFileSystem>("/Engine", EngineDir);
        }
        const FString& InstallDir = Paths::GetEngineInstallDirectory();
        if (!Paths::IsPackagedGame() && !InstallDir.IsEmpty() && Filesystem::Exists(InstallDir))
        {
            const FString IntermediatesDir = InstallDir + "/Intermediates";
            Filesystem::MakeDirectoryTree(IntermediatesDir);
            VFS::Mount<VFS::FNativeFileSystem>("/Intermediates", IntermediatesDir);
            DerivedData.SetDirectory(IntermediatesDir + "/DerivedData");
        }

        // Before any module or subsystem starts, so the project's plugins load in their own phases and boot sees /Game and /Config.
        const bool bProjectMounted = MountStartupProject();
        Boot.Mark("MountProject");

        // A packaged game may not write beside itself, so what it can rebuild is kept with the player's saves.
        if (Paths::IsPackagedGame())
        {
            DerivedData.SetDirectory(Format("{}/{}/DerivedData", Paths::GetUserDataDirectory(), ProjectName.IsEmpty() ? FStringView("Lumina") : GetProjectName()));
        }

        // Before the renderer, so Earliest and Core modules can wedge in ahead of it.
        FPluginManager::Get().LoadModulesForPhase(EPluginLoadingPhase::Earliest);
        Boot.Mark("Phase Earliest");

        return bProjectMounted;
    }

    void FEngine::InitializeCoreSystems(FBootTimer& Boot)
    {
        FCoreDelegates::OnPreEngineInit.BroadcastAndClear();
        Boot.Mark("OnPreEngineInit");

        // An engine-lifetime subscription, so the handle is intentionally not retained.
        (void)FCoreDelegates::OnSettingsSaved.AddLambda([this](CClass* Class)
        {
            if (Class == CInputSettings::StaticClass())
            {
                FInputActionMap::Get().RebuildFromSettings();
            }
            else if (Class == CAudioSettings::StaticClass())
            {
                Audio::ApplySettings();
            }
            else if (Class == CRendererSettings::StaticClass())
            {
                GetDefault<CRendererSettings>()->ApplyPresentMode();
            }
            else if (Class == CProjectSettings::StaticClass())
            {
                ApplySharedDerivedDataPath();
            }
        });

        FConsoleRegistry::Get().LoadFromConfig();
        Boot.Mark("Console LoadFromConfig");

        Jobs::Initialize();
        Boot.Mark("Jobs::Initialize");

        // The editor prunes to a size the user picks, once its settings are read.
        if (Paths::IsPackagedGame())
        {
            constexpr uint64 kPackagedDerivedDataBytes = 128ull << 20;
            PruneDerivedData(kPackagedDerivedDataBytes);
        }

        GetNetworkRuntime().Initialize();
        Boot.Mark("Net Initialize");
        Physics::Initialize();
        Boot.Mark("Physics::Initialize");

        FPluginManager::Get().LoadModulesForPhase(EPluginLoadingPhase::Core);
        Boot.Mark("Phase Core");
    }

    void FEngine::InitializeRendererAndParallelSubsystems(FBootTimer& Boot, bool bProjectMounted)
    {
        // Audio and .NET mostly wait on a device and on disk, so each gets a thread instead of idling a worker the renderer wants.
        FThread AudioThread;
        if (!Global::GIsHeadless)
        {
            AudioThread = FThread(FThreadOptions{ "Audio Init" }, []
            {
                Audio::Initialize();
            });
        }

        // The scan touches no window state and ends before the first poll, so it runs beside device creation instead of stalling the first frame.
        FThread GamepadThread;
        if (!Global::GIsHeadless)
        {
            GamepadThread = FThread(FThreadOptions{ "Gamepad Scan" }, []
            {
                Windowing::ScanGamepads();
            });
        }

        // Started past this stretch's last module load, whose static initializers race the layout registry.
        FThread DotNetThread;
        if (!bStartCookedRuntime || DotNet::HasCookedScripts())
        {
            DotNetThread = FThread(FThreadOptions{ "DotNet Init" }, [bBuildScripts = bProjectMounted && !bStartCookedRuntime]
            {
                DotNet::Initialize();

                // The project's scripts compile and load while the renderer starts, and StartProject swaps the result in.
                if (bBuildScripts)
                {
                    DotNet::BeginBackgroundReload();
                }
            });
        }

        if (ShouldCreateRenderer())
        {
            Internal::SetRenderManager(Memory::New<FRenderManager>());
            Render().Initialize();
            Boot.Mark("  Render().Initialize");

            // After the renderer since residency goes through the RHI, and before any asset load.
            FTextureStreamingManager::Initialize();
            Boot.Mark("  TextureStreaming");

            if (FWindow* Window = Windowing::TryGetPrimaryWindowHandle())
            {
                EngineViewportSize = Window->GetExtent();
            }
        }
        Boot.Mark("Renderer total");

        if (AudioThread.Joinable())
        {
            AudioThread.Join();
        }
        if (GamepadThread.Joinable())
        {
            GamepadThread.Join();
        }
        // Script-backed CDOs run in the very next step, so the host has to be up by here.
        if (DotNetThread.Joinable())
        {
            DotNetThread.Join();
            DotNet::AdoptGameThread();
        }
        Boot.Mark("Join parallel init");
    }

    void FEngine::InitializeReflectionAndWorld(FBootTimer& Boot)
    {
        RegisterPendingTypes();
        Boot.Mark("RegisterPendingTypes");

        // Post-reflection so module initializers do not null-deref, and pre WorldManager for what they spawn.
        LoadPluginPhase(EPluginLoadingPhase::PreEngineInit);
        Boot.Mark("Phase PreEngineInit");

        // Built-in primitive meshes must exist before any world deserializes.
        PrimitiveManager = MakeUnique<FPrimitiveManager>();
        PrimitiveManager->Initialize();
        Boot.Mark("Primitives");

        if (!Global::GIsHeadless)
        {
            DefaultFont = Fonts::CreateDefaultFont();
        }
        Boot.Mark("DefaultFont");

        Global::GWorldManager = Memory::New<FWorldManager>();
        Boot.Mark("WorldManager");

        LoadPluginPhase(EPluginLoadingPhase::EngineInit);
        Boot.Mark("Phase EngineInit");
    }

    void FEngine::InitializeEditorTools([[maybe_unused]] FBootTimer& Boot)
    {
        #if USING(WITH_EDITOR)
        Boot.Stage("Starting editor");

        if (Global::GIsHeadless)
        {
            StartHeadlessTools();
            Boot.Mark("HeadlessTools");
        }
        else
        {
            StartDevelopmentTools(EInputLayer::EditorChrome);
            Boot.Mark("DeveloperToolUI");
        }

        LoadPluginPhase(EPluginLoadingPhase::EditorInit);
        Boot.Mark("Phase EditorInit");
        #endif
    }

    void FEngine::InitializeUserInterface(FBootTimer& Boot)
    {
        // A headless game has no window to draw a document or an overlay into.
        if (Global::GIsHeadless)
        {
            return;
        }

        UserInterface = MakeUnique<FUIManager>(true);
        Boot.Mark("UserInterface");

        // The editor started its own tools as a stage before this one.
        #if USING(WITH_DEV_UI) && !USING(WITH_EDITOR)
        StartDevelopmentTools(EInputLayer::DevOverlay);
        Boot.Mark("DeveloperToolUI");
        #endif
    }

    void FEngine::ReleaseOwnedObjects()
    {
        DefaultFont.Reset();
        PrimitiveManager.Reset();
        SaveStorage->Drop();
    }

    void FEngine::Shutdown()
    {
        LUMINA_PROFILE_SCOPE();

        SaveStorage->FinishWrites();

        FModuleManager::Get().NotifyEngineShutdown();
        FCoreDelegates::Get().OnPreEngineShutdown.BroadcastAndClear();
        
        Jobs::WaitForSpawned();

        if (TryRender() != nullptr)
        {
            RHI::WaitDeviceIdle();
        }
        UserInterface.Reset();

        #if USING(WITH_DEV_UI)
        if (DeveloperToolUI)
        {
            DeveloperToolUI->Deinitialize(UpdateContext);
            DeveloperToolUI.Reset();
        }
        #endif

        Memory::Delete(Global::GWorldManager);
		Global::GWorldManager = nullptr;
        
        Jobs::WaitForSpawned();

        // After WaitForSpawned since in-flight reads write into its records, and before the CObject shutdown.
        FTextureStreamingManager::Shutdown();

        ReleaseOwnedObjects();

        ShutdownCObjectSystem();

        DotNet::Shutdown();

        if (FRenderManager* RenderManager = TryRender())
        {
            Internal::SetRenderManager(nullptr);
            Memory::Delete(RenderManager);
        }

        Physics::Shutdown();
        if (!Global::GIsHeadless)
        {
            Audio::Shutdown();
        }
        GetNetworkRuntime().Shutdown();
        Jobs::Shutdown();

        FModuleManager::Get().UnloadAllModules();
        FPluginManager::Get().ForgetLoadedModules();

        PlatformTime::DisableHighResolutionTiming();
    }

    int32 FEngine::GetMaxFrameRate() const
    {
        if (FrameRateCapOverride >= 0)
        {
            return FrameRateCapOverride;
        }
        if (Global::GIsHeadless)
        {
            static const int32 TickRate = Global::GCommandLine->GetInt("tickrate").Get(GetDefault<CProjectSettings>()->HeadlessTickRate);
            return Math::Max(TickRate, 1);
        }
        return UserFrameRateLimit >= 0 ? UserFrameRateLimit : GetDefault<CRendererSettings>()->MaxFPS;
    }

    void FEngine::MarkLoopStart()
    {
        const double Now = PlatformTime::Seconds();
        UpdateContext.MarkFrameStart(Now);
        FrameStats::MarkFrame(Now);
        PaceDeltaToDisplay(Now);

        const float FixedDeltaTime = CVarFixedDeltaTime.GetValue();
        if (FixedDeltaTime > 0.0f)
        {
            UpdateContext.DeltaTime = FixedDeltaTime;
        }
    }

    float FEngine::GetDisplayRefreshRate()
    {
        const double Now = PlatformTime::Seconds();
        if (RefreshCheckTime < 0.0 || Now - RefreshCheckTime > 1.0)
        {
            RefreshCheckTime = Now;
            const FWindow* Window = Windowing::TryGetPrimaryWindowHandle();
            DisplayRefreshRate = Window != nullptr ? Window->GetRefreshRate() : 0.0f;
        }
        return DisplayRefreshRate;
    }

    // FIFO shows each frame on a refresh boundary however unevenly the loop runs, so time advances by whole intervals.
    void FEngine::PaceDeltaToDisplay(double Now)
    {
        if (!CVarPaceToDisplay.GetValue() || Global::GIsHeadless || RHI::GetPresentMode() != EPresentMode::FIFO
            || GetMaxFrameRate() > 0)
        {
            PacedClock = 0.0;
            return;
        }

        const float  Hz = GetDisplayRefreshRate();
        const double RefreshInterval = Hz > 1.0f ? 1.0 / (double)Hz : 0.0;
        const double Raw = UpdateContext.DeltaTime;
        if (RefreshInterval <= 0.0 || Raw <= 0.0)
        {
            PacedClock = 0.0;
            return;
        }

        // A hitch or a stall resyncs to the wall clock rather than paying its debt out over later frames.
        const double Owed = Now - PacedClock;
        if (PacedClock <= 0.0 || Owed > RefreshInterval * 6.0 || Owed < -RefreshInterval * 2.0)
        {
            PacedClock = Now - Raw;
        }

        const double Intervals = Math::Max(1.0, std::round((Now - PacedClock) / RefreshInterval));
        UpdateContext.DeltaTime = Intervals * RefreshInterval;
        PacedClock += UpdateContext.DeltaTime;
    }

    void FEngine::TrimUnusedHeap()
    {
        constexpr double SecondsBetweenTrims = 5.0;
        constexpr size_t MaxBytesPerFrame    = Constants::kMiB / 2;

        const double Now = PlatformTime::Seconds();
        if (Now >= NextHeapTrimTime)
        {
            NextHeapTrimTime  = Now + SecondsBetweenTrims;
            HeapTrimBytesLeft = Memory::TakeUnusedHeapBytes();
        }
        if (HeapTrimBytesLeft != 0 && CVarTrimAllocatorCaches.GetValue())
        {
            const size_t NumTrimmed = Memory::TrimHeap(Math::Min(HeapTrimBytesLeft, MaxBytesPerFrame));
            HeapTrimBytesLeft = NumTrimmed != 0 ? HeapTrimBytesLeft - NumTrimmed : 0;
        }
    }

    bool FEngine::Update(bool bApplicationWantsExit)
    {
        // Named outright, since GCC would call it Update and the MCP profiler finds frames by this name.
        LUMINA_PROFILE_SECTION("Lumina::FEngine::Update");

        bEngineReadyToClose = true;
        bCloseRequested = bApplicationWantsExit;

        // The hang watchdog dumps every thread's stack if this stops advancing.
        HangWatchdog::Heartbeat();

        TerrainStores.Collect();

        #if !USING(WITH_EDITOR) && !defined(LE_SHIPPING)
        {
            constexpr double TitleRefreshSeconds = 0.5;
            const double Now = PlatformTime::Seconds();
            ++TitleSampleFrames;
            if (TitleSampleStart == 0.0)
            {
                TitleSampleStart = Now;
                TitleSampleFrames = 0;
            }
            else if (Now - TitleSampleStart >= TitleRefreshSeconds)
            {
                RefreshWindowTitle((Now - TitleSampleStart) / TitleSampleFrames);
                TitleSampleStart = Now;
                TitleSampleFrames = 0;
            }
        }
        #endif

        // Quiescent here, since the previous frame's parallel gathers are already joined and consumed.
        ResetThreadFrameAllocators();

        FGameplayProfiler::Get().BeginFrame();
        #if USING(WITH_EDITOR)
        FJobProfiler::Get().BeginFrame();
        #endif

        if (!Global::GIsHeadless)
        {
            Audio::Update();
        }

        GetNetworkRuntime().Update();

        // Drained even while minimized, since a tool request or an import queued here would otherwise wait for the window to come back.
        MainThread::ProcessQueue();

        // Here, so a release anywhere in the frame never destroys an object under the code that released it.
        Object::Internal::FlushPendingDestroys();

        if (Global::GIsHeadless || !Windowing::GetPrimaryWindowHandle()->IsWindowMinimized())
        {
            {
                LUMINA_PROFILE_SECTION_COLORED("FrameStart", tracy::Color::Red);
                UpdateContext.UpdateStage = EUpdateStage::FrameStart;

                
                ProcessPendingTravel();

                TrimUnusedHeap();

                // Unloads assemblies and destroys objects.
                DotNet::ProcessPendingScriptReload();

                if (TryRender() != nullptr)
                {
                    Render().FrameStart(UpdateContext);

                    // Consumes last frame's reports, so draw commands see the new images rather than race them.
                    if (FTextureStreamingManager* Streaming = FTextureStreamingManager::TryGet())
                    {
                        Streaming->Update();
                    }
                }

                if (IDevelopmentToolUI* DevTools = GetActiveDevelopmentTools())
                {
                    DevTools->StartFrame(UpdateContext);
                    DevTools->Update(UpdateContext);
                }

                if (TryRender() != nullptr)
                {
                    Global::GWorldManager->ReclaimIdleRenderers(UpdateContext.GetFrameStartTime());
                }

                // After the editor UI sets the per-tool intervals and before the seven UpdateWorlds calls read them.
                Global::GWorldManager->BeginFrame(UpdateContext.GetFrameStartTime());

                Global::GWorldManager->UpdateWorlds(UpdateContext);

                OnUpdateStage(UpdateContext);
            }

            {
                LUMINA_PROFILE_SECTION_COLORED("Paused", tracy::Color::Purple);
                UpdateContext.UpdateStage = EUpdateStage::Paused;

                if (IDevelopmentToolUI* DevTools = GetActiveDevelopmentTools())
                {
                    DevTools->Update(UpdateContext);
                }

                Global::GWorldManager->UpdateWorlds(UpdateContext);

                OnUpdateStage(UpdateContext);
            }

            {
                LUMINA_PROFILE_SECTION_COLORED("Pre-Physics", tracy::Color::Green);
                UpdateContext.UpdateStage = EUpdateStage::PrePhysics;

                if (IDevelopmentToolUI* DevTools = GetActiveDevelopmentTools())
                {
                    DevTools->Update(UpdateContext);
                }

                Global::GWorldManager->UpdateWorlds(UpdateContext);

                OnUpdateStage(UpdateContext);
            }

            {
                // Synchronous, so PostPhysics reads THIS frame's results and contact events fire before it.
                LUMINA_PROFILE_SECTION_COLORED("Physics", tracy::Color::DarkOliveGreen);
                Global::GWorldManager->TickPhysics();
            }

            {
                LUMINA_PROFILE_SECTION_COLORED("Post-Physics", tracy::Color::Yellow);
                UpdateContext.UpdateStage = EUpdateStage::PostPhysics;

                if (IDevelopmentToolUI* DevTools = GetActiveDevelopmentTools())
                {
                    DevTools->Update(UpdateContext);
                }

                Global::GWorldManager->UpdateWorlds(UpdateContext);

                OnUpdateStage(UpdateContext);
            }

            {
                LUMINA_PROFILE_SECTION_COLORED("Frame-End", tracy::Color::Coral);
                UpdateContext.UpdateStage = EUpdateStage::FrameEnd;

                if (IDevelopmentToolUI* DevTools = GetActiveDevelopmentTools())
                {
                    DevTools->Update(UpdateContext);
                }

                // Final world update stage runs on the main thread.
                Global::GWorldManager->UpdateWorlds(UpdateContext);

                if (IDevelopmentToolUI* DevTools = GetActiveDevelopmentTools())
                {
                    DevTools->EndFrame(UpdateContext);
                }
                
                if (!Global::GIsHeadless)
                {
                    UserInterface->TickPreviews();

                    // The latched view is built from this read, so the latency plots start here.
                    if (FInputViewportRegistry::Get().PumpLateMouseLook())
                    {
                        Render().MarkInputRead();
                    }
                }

                if (TryRender() != nullptr)
                {
                    Global::GWorldManager->ExtractWorlds();
                    
                    Global::GWorldManager->BeginDebugDraw();

                    Render().FrameEnd();
                }

                DotNet::Tick();

                OnUpdateStage(UpdateContext);
            }
        }
        else if (IDevelopmentToolUI* DevTools = GetActiveDevelopmentTools())
        {
            DevTools->OnMinimizedFrame(UpdateContext);
        }
        
        FGameplayProfiler::Get().EndFrame();
#if USING(WITH_EDITOR)
        FJobProfiler::Get().EndFrame();
#endif

        UpdateContext.MarkFrameEnd(PlatformTime::Seconds());

        int32 MaxFrameRate = GetMaxFrameRate();
        
        // The editor also slows down when another app has focus, while a game only slows down minimized, since two game windows side by side are a normal way to test.
        const bool bMinimized = !Global::GIsHeadless && Windowing::GetPrimaryWindowHandle()->IsWindowMinimized();
        bool bInBackground = bMinimized;
        #if USING(WITH_EDITOR)
        // A profiler is often read from another window, and throttling would measure the throttle instead of the frame.
        bool bBeingProfiled = TracyIsConnected || FGameplayProfiler::Get().IsEnabled();
        #if defined(LUMINA_WITH_GPU_PROFILING)
        bBeingProfiled |= FGPUProfiler::Get().IsEnabled();
        #endif
        // Minimized stays capped while profiled, since with no present to pace it the loop would spin.
        bInBackground |= !Global::GIsHeadless && !bBeingProfiled && !Platform::IsProcessForeground();
        #endif

        // A capture or benchmark set its own rate on purpose, so it keeps it with the window in the background.
        if (bInBackground && FrameRateCapOverride < 0)
        {
            const int32 BackgroundFrameRate = GetDefault<CEditorSettings>()->MaxBackgroundFPS;

            // An uncapped foreground takes the background rate, and a higher background value is ignored.
            if (BackgroundFrameRate > 0 && (MaxFrameRate <= 0 || BackgroundFrameRate < MaxFrameRate))
            {
                MaxFrameRate = BackgroundFrameRate;
            }
        }

        const bool bIdle = IdleFrameRate > 0 && (MaxFrameRate <= 0 || IdleFrameRate < MaxFrameRate);
        if (bIdle)
        {
            MaxFrameRate = IdleFrameRate;
        }

        if (MaxFrameRate > 0)
        {
            LUMINA_PROFILE_SECTION_COLORED("Frame-Rate-Limiter", tracy::Color::Gray);
            const double TargetFrameTime = 1.0 / static_cast<double>(MaxFrameRate);

            // Paced against a running target, not the frame start, which would bake every scheduler overshoot into the period and stutter.
            FrameTargetTime += TargetFrameTime;

            // Sleep the bulk, leaving margin for OS scheduler overshoot, then spin for precision.
            constexpr double SpinMargin = 0.0005;
            const double Remaining = FrameTargetTime - PlatformTime::Seconds();
            if (Remaining > SpinMargin)
            {
                if (bIdle)
                {
                    FUniqueLock Lock(FrameWakeMutex);
                    if (FrameWakeCondition.WaitFor(Lock, Remaining - SpinMargin, [this] { return bFrameWakeRequested; }))
                    {
                        FrameTargetTime = PlatformTime::Seconds();
                    }
                    bFrameWakeRequested = false;
                }
                else
                {
                    PlatformTime::SleepPrecise(Remaining - SpinMargin);
                }
            }

            while (PlatformTime::Seconds() < FrameTargetTime)
            {
                PlatformTime::YieldThread();
            }

            // One frame of credit either way: a long frame is made up by the next, and a stall banks no burst of uncapped frames.
            const double Now = PlatformTime::Seconds();
            FrameTargetTime = (FrameTargetTime < Now - TargetFrameTime) ? Now - TargetFrameTime : FrameTargetTime;
            FrameTargetTime = (FrameTargetTime > Now + TargetFrameTime) ? Now + TargetFrameTime : FrameTargetTime;
        }
        else
        {
            // Nothing to make up while uncapped; re-arm from now so re-enabling a cap cannot bank credit.
            FrameTargetTime = PlatformTime::Seconds();
        }
        
        if (bApplicationWantsExit)
        {
            return !bEngineReadyToClose;
        }
        
        return true;
    }

    void FEngine::OnUpdateStage(const FUpdateContext& Context)
    {
    }

    void FEngine::WakeFrame()
    {
        {
            FUniqueLock Lock(FrameWakeMutex);
            bFrameWakeRequested = true;
        }
        FrameWakeCondition.NotifyOne();
    }

    FUIntVector2 FEngine::GetEngineViewportSize() const
    {
        return EngineViewportSize;
    }

    void FEngine::SetEngineViewportSize(const FUIntVector2& InSize)
    {
        EngineViewportSize = InSize;
    }

    void FEngine::Travel(FStringView WorldPath, CWorld* FromWorld)
    {
        // Deferred, since tearing down a world inside its own tick is unsafe, and drained next FrameStart.
        FPendingTravel Pending;
        Pending.Path      = FStringView(WorldPath.GetData(), WorldPath.Len());
        Pending.FromWorld = FromWorld;
        QueueTravel(Move(Pending));
    }

    void FEngine::QueueTravel(FPendingTravel&& Travel)
    {
        // A world goes to one place, so its newest request replaces an older one still waiting.
        for (FPendingTravel& Pending : PendingTravels)
        {
            if (Pending.FromWorld == Travel.FromWorld)
            {
                Pending = Move(Travel);
                return;
            }
        }
        PendingTravels.Add(Move(Travel));
    }

    void FEngine::RequestExitGame()
    {
        // With no subscriber this is a packaged game, where quitting the game means exiting the process.
        if (FCoreDelegates::Get().OnGameQuitRequested.IsBound())
        {
            FCoreDelegates::Get().OnGameQuitRequested.Broadcast();
            return;
        }
        FApplication::RequestExit();
    }

    void FEngine::ProcessPendingTravel()
    {
        // Taken first, since a travel may queue another.
        TVector<FPendingTravel> Travels = Move(PendingTravels);
        PendingTravels.Reset();
        for (FPendingTravel& Pending : Travels)
        {
            TravelNow(Pending);
        }
    }

    void FEngine::TravelNow(FPendingTravel& Pending)
    {
        CWorld* const FromWorld = Pending.FromWorld.Get();
        const FURL& URL = Pending.URL;
        const bool bStartGame = Pending.bOpen && URL.bStartGame;
        const bool bJoinHost  = Pending.bOpen && URL.IsClient();

        if (Global::GWorldManager == nullptr)
        {
            LOG_ERROR("FEngine::Travel: WorldManager not initialized.");
            return;
        }

        // Joining with a map named opens a fresh copy of it as the client.
        if (bJoinHost && URL.Map.IsEmpty())
        {
            // A world that already ran a session holds what its last host left, so the next host gets a fresh copy of the map.
            const FWorldContext* Joining = FindTravelContext(FromWorld);
            if (Joining == nullptr || Joining->NetMode == ENetMode::Standalone || Joining->MapPath.IsEmpty())
            {
                ConnectNow(URL, FromWorld);
                return;
            }
            Pending.Path = Joining->MapPath;
        }

        const FString& RawPath = Pending.Path;
        if (RawPath.IsEmpty())
        {
            LOG_ERROR("FEngine::Travel: empty world path.");
            return;
        }

        const FrameStats::FSummary Level = FrameStats::Summarize(3, LevelStartSeconds);
        if (Level.Frames > 0)
        {
            LOG_INFO("Travel to {}: the level before ran {} frames over {:.1f} s, mean {:.2f} ms, p99 {:.2f} ms, max {:.1f} ms, {} over 50 ms, {} MB committed.",
                *RawPath, Level.Frames, Level.WindowSeconds, Level.MeanMs, Level.P99Ms, Level.MaxMs, Level.Over50Ms,
                Platform::GetProcessMemoryUsageMegaBytes());
        }
        LevelStartSeconds = PlatformTime::Seconds();

        const FFixedString MapName = VFS::ResolveToVirtualPath(RawPath);

        FWorldContext* OldContext = FromWorld != nullptr ? Global::GWorldManager->FindContext(FromWorld) : nullptr;

        // The edited world is replaced only through the world editor, which asks to save it first.
        if (OldContext != nullptr && OldContext->Type == EWorldType::Editor)
        {
            OldContext = nullptr;
        }

        // Prefer a PIE Game context so Travel replaces the running world, not the editor proxy world.
        bool bEditorHosted = false;
        if (OldContext == nullptr)
        {
            for (const TUniquePtr<FWorldContext>& Ctx : Global::GWorldManager->GetContexts())
            {
                bEditorHosted |= Ctx->Type == EWorldType::Editor;
                if (Ctx->Type == EWorldType::Game && (OldContext == nullptr || !OldContext->bPIE))
                {
                    OldContext = Ctx.get();
                }
            }
        }

        // With nothing playing, a travel in the editor would boot a second live world beside the one being edited.
        if (OldContext == nullptr && bEditorHosted && !bStartGame)
        {
            LOG_ERROR("FEngine::Travel: no game is running to travel to '{}'. Press Play first, or open the world in the world editor to edit it.", *MapName);
            return;
        }

        // Travel fans the destination world's whole dependency closure across workers.
        CWorld* WorldAsset = LoadObject<CWorld>(FStringView(*MapName, MapName.Len()));
        if (WorldAsset == nullptr)
        {
            LOG_ERROR("FEngine::Travel: failed to load world '{}' (resolved to '{}').", *RawPath, *MapName);
            return;
        }

        if (OldContext == nullptr)
        {
            TStrongObjectPtr<CWorld> ColdWorld = CWorld::DuplicateWorld(WorldAsset);
            if (ColdWorld == nullptr)
            {
                LOG_ERROR("FEngine::Travel: DuplicateWorld failed for '{}' (cold-boot).", *MapName);
                return;
            }

            ENetMode ColdNetMode = ENetMode::Standalone;
            if (Pending.bOpen && URL.bListen)
            {
                ColdNetMode = URL.bDedicated ? ENetMode::DedicatedServer : ENetMode::ListenServer;
            }
            if (bJoinHost)
            {
                ColdNetMode = ENetMode::Client;
            }
            FWorldContext* NewContext = Global::GWorldManager->CreateWorldContext(ColdWorld.Get(), EWorldType::Game, ColdNetMode);
            if (NewContext != nullptr)
            {
                NewContext->SourceWorld  = WorldAsset;
                NewContext->MapPath      = FString(*MapName);
                if (Pending.bOpen)
                {
                    NewContext->NetHost    = URL.Host;
                    NewContext->NetPort    = URL.Port;
                    NewContext->NetOptions = URL.Options;
                }
            }

            if (FInputViewport* Primary = Global::GApp ? Global::GApp->GetPrimaryViewport() : nullptr)
            {
                Primary->SetWorld(ColdWorld.Get());
            }

            FCoreDelegates::OnWorldTraveled.Broadcast(nullptr, ColdWorld.Get());
            return;
        }

        const EWorldType                Type           = OldContext->Type;
        ENetMode                        NetMode        = OldContext->NetMode;
        const bool                      bPIE           = OldContext->bPIE;
        FString                         NetHost        = OldContext->NetHost;
        FString                         NetOptions     = OldContext->NetOptions;
        uint16                          NetPort        = OldContext->NetPort;
        CWorld* const                   OldWorld       = OldContext->World.Get();

        // Opening a level by URL sets the role, port and options of the world it travels to.
        if (Pending.bOpen)
        {
            const ENetMode HostMode = URL.bDedicated ? ENetMode::DedicatedServer : ENetMode::ListenServer;
            NetMode    = URL.bListen ? HostMode : ENetMode::Standalone;
            NetPort    = URL.Port;
            NetOptions = URL.Options;
        }
        if (bJoinHost)
        {
            NetMode = ENetMode::Client;
            NetHost = URL.Host;
        }
        
        // Always duplicated, since PIE never runs on the cached asset and same-map travel would self-destroy.
        TStrongObjectPtr<CWorld> NewWorld = CWorld::DuplicateWorld(WorldAsset);
        if (NewWorld == nullptr)
        {
            LOG_ERROR("FEngine::Travel: DuplicateWorld failed for '{}'.", *MapName);
            return;
        }

        FPersistentCarry Carry;
        Carry.Lift(OldWorld);

        // Joining another host carries nothing over, so the last session closes with the world it ran in.
        if (OldWorld != nullptr && !bJoinHost)
        {
            GetNetworkRuntime().OnWorldTraveling(OldWorld, NewWorld.Get(), NetMode);
        }

        // Moving between hosting and following a host ends a session as well, and the next one starts with a fresh backend.
        const bool bSessionEnds = bJoinHost || (OldContext->NetMode != ENetMode::Standalone && IsServerMode(OldContext->NetMode) != IsServerMode(NetMode));
        const TStrongObjectPtr<CNetBackend> Backend = bSessionEnds ? nullptr : Move(OldContext->Backend);
        const bool bBot = OldContext->bBot;

        Global::GWorldManager->DestroyWorldContext(OldWorld);

        FWorldContext* NewContext = Global::GWorldManager->CreateWorldContext(NewWorld.Get(), Type, NetMode, bBot, Backend.Get());
        if (NewContext != nullptr)
        {
            NewContext->bPIE         = bPIE;
            NewContext->SourceWorld  = WorldAsset; // NewWorld was duplicated from WorldAsset -> that's its source
            NewContext->MapPath      = FString(*MapName);
            NewContext->NetHost      = Move(NetHost);
            NewContext->NetPort      = NetPort;
            NewContext->NetOptions   = Move(NetOptions);
        }

        // Every PIE preview has its own viewport, so only the ones showing the traveling world follow it.
        FInputViewportRegistry::Get().ReplaceWorld(OldWorld, NewWorld.Get());
        if (FInputViewport* Primary = Global::GApp ? Global::GApp->GetPrimaryViewport() : nullptr; Primary != nullptr && OldWorld == nullptr)
        {
            Primary->SetWorld(NewWorld.Get());
        }

        if (NewContext != nullptr)
        {
            Carry.Land(NewWorld.Get());
        }

        // OldWorld memory still alive (only TeardownWorld has run); safe to compare identity, do not inspect state.
        FCoreDelegates::OnWorldTraveled.Broadcast(OldWorld, NewWorld.Get());
    }

    void FEngine::OpenLevel(const FURL& URL, CWorld* FromWorld)
    {
        // Deferred like any travel, and a client address alone connects the world it has instead of replacing it.
        FPendingTravel Pending;
        Pending.Path      = URL.Map;
        Pending.FromWorld = FromWorld;
        Pending.bOpen     = true;
        Pending.URL       = URL;
        QueueTravel(Move(Pending));
    }

    void FEngine::HostLevel(FStringView Map, uint16 Port)
    {
        FURL URL;
        URL.Map = FStringView(Map.GetData(), Map.Len());
        URL.Port    = Port;
        URL.bListen = true;
        OpenLevel(URL);
    }

    void FEngine::HostDedicatedLevel(FStringView Map, uint16 Port)
    {
        FURL URL;
        URL.Map = FStringView(Map.GetData(), Map.Len());
        URL.Port       = Port;
        URL.bListen    = true;
        URL.bDedicated = true;
        OpenLevel(URL);
    }

    void FEngine::ConnectToServer(FStringView Host, uint16 Port)
    {
        FURL URL;
        URL.Host = FStringView(Host.GetData(), Host.Len());
        URL.Port = Port;
        OpenLevel(URL);
    }

    FWorldContext* FEngine::FindTravelContext(CWorld* FromWorld) const
    {
        FWorldContext* Context = FromWorld != nullptr ? Global::GWorldManager->FindContext(FromWorld) : nullptr;
        return Context != nullptr ? Context : Global::GWorldManager->GetPrimaryGameContext();
    }

    void FEngine::ConnectNow(const FURL& URL, CWorld* FromWorld)
    {
        FWorldContext* Context = FindTravelContext(FromWorld);
        if (Context == nullptr)
        {
            LOG_ERROR("FEngine::ConnectToServer: no game world to connect from; open a level first.");
            return;
        }
        Context->NetMode      = ENetMode::Client;
        Context->NetHost      = URL.Host;
        Context->NetPort      = URL.Port;
        Context->NetOptions   = URL.Options;
        Context->bNetAnswered = false;
        LOG_DISPLAY("[Net] Connecting to {}:{} ...", *URL.Host, URL.Port);
    }
}
