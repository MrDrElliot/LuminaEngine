#pragma once

#include "Core/UpdateContext.h"
#include "Core/Delegates/Delegate.h"
#include "Core/DerivedData/DerivedDataStore.h"
#include "World/Terrain/TerrainStoreRegistry.h"
#include "Core/Engine/EngineURL.h"
#include "Memory/SmartPtr.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Threading/Sync.h"
#include "Networking/NetworkTypes.h"


namespace Lumina
{
    class FWorldManager;
    class FPrimitiveManager;
    class FSaveStorageOwner;
    class FContentPacks;
    class FUIManager;
    class CFont;
    class FAssetRegistry;
    class FRenderManager;
    class IImGuiRenderer;
    class FAssetManager;
    class FApplication;
    class FWindow;
    class CWorld;
    class IDevelopmentToolUI;
    struct FCookRoot;
    struct FWorldContext;
    enum class EInputLayer : int32;
    enum class EPluginLoadingPhase : uint8;
}

namespace Lumina
{
    
    DECLARE_MULTICAST_DELEGATE(FProjectLoadedDelegate);

    
    class LUMINA_VISIBLE_TYPE FEngine
    {
    public:
        
        RUNTIME_API FEngine();
        RUNTIME_API virtual ~FEngine();
        
        FEngine(const FEngine&) = delete;
        FEngine(FEngine&&) = delete;
        FEngine& operator = (const FEngine&) = delete;
        FEngine& operator = (FEngine&&) = delete;
        
        // Names each part of Init as it begins, for whatever shows startup progress.
        TMulticastDelegate<void, FStringView> OnStartupStage;

        RUNTIME_API virtual bool Init();
        RUNTIME_API virtual void Shutdown();

        // For a game started without a project path, which runs from the paks beside its executable.
        void EnableCookedRuntimeStartup() { bStartCookedRuntime = true; }

        /** Opens the frame clock at the true top of the loop, so the frame-rate cap absorbs the GPU wait. */
        RUNTIME_API void MarkLoopStart();

        RUNTIME_API bool Update(bool bApplicationWantsExit);
        RUNTIME_API virtual void OnUpdateStage(const FUpdateContext& Context);

        RUNTIME_API FUIntVector2 GetEngineViewportSize() const;

        RUNTIME_API void SetEngineViewportSize(const FUIntVector2& InSize);
        
        /** Opens a project at runtime, which is MountProject followed by StartProject. */
        RUNTIME_API virtual void LoadProject(FStringView Path);

        #if USING(WITH_DEV_UI)
        // The editor supplies its whole UI, while a game build gets the developer overlay and console.
        RUNTIME_API virtual IDevelopmentToolUI* CreateDevelopmentTools();
        RUNTIME_API IDevelopmentToolUI* GetDevelopmentToolsUI() const { return DeveloperToolUI.Get(); }
        #endif


        NODISCARD RUNTIME_API double GetDeltaTime() const { return UpdateContext.DeltaTime; }
        
        NODISCARD RUNTIME_API bool HasLoadedProject() const { return !ProjectName.IsEmpty(); }

        RUNTIME_API const FUpdateContext& GetUpdateContext() const { return UpdateContext; }

        RUNTIME_API void SetEngineReadyToClose(bool bReady) { bEngineReadyToClose = bReady; }
        NODISCARD RUNTIME_API bool IsCloseRequested() const { return bCloseRequested; }
        
        RUNTIME_API FProjectLoadedDelegate& GetProjectLoadedDelegate() { return OnProjectLoaded; }

        // The project's assets can be found and none of them has loaded yet, so a content pack may still replace any.
        TMulticastDelegate<void> OnProjectContentFound;
        
        NODISCARD RUNTIME_API FStringView GetProjectName() const { return ProjectName; }
        NODISCARD RUNTIME_API FStringView GetProjectPath() const { return ProjectPath; }
        NODISCARD RUNTIME_API FStringView GetProjectFile() const { return ProjectFile; }

#if WITH_EDITOR
        // Closes the editor, since its own binaries cannot be relinked while loaded, and has the build tool build the project and open it. False when that cannot start.
        RUNTIME_API static bool BuildAndReopen(FStringView ProjectFile);
#endif
        NODISCARD RUNTIME_API FDerivedDataStore& GetDerivedData() { return DerivedData; }

        // Deletes entries nothing has read for a month, then the longest unread past MaxBytes, on a background job.
        RUNTIME_API void PruneDerivedData(uint64 MaxBytes);

        // The built-in primitive meshes, null before reflection is up.
        NODISCARD const FPrimitiveManager* GetPrimitiveManager() const { return PrimitiveManager.Get(); }

        // Null on a headless engine, which draws no text.
        NODISCARD CFont* GetDefaultFont() const { return DefaultFont.Get(); }
        NODISCARD RUNTIME_API FTerrainStoreRegistry& GetTerrainStores() { return TerrainStores; }
        NODISCARD FSaveStorageOwner& GetSaveStorage() const { return *SaveStorage; }
        NODISCARD FContentPacks& GetContentPacks() const { return *ContentPacks; }
        // Null in a process without user interface.
        NODISCARD FUIManager* GetUserInterface() const { return UserInterface.Get(); }
        NODISCARD RUNTIME_API FFixedString GetProjectContentDirectory() const;
        NODISCARD RUNTIME_API FFixedString GetProjectScriptsDirectory() const;
        NODISCARD RUNTIME_API FFixedString GetProjectShadersDirectory() const;

        // The project Icon setting as LoadWindowIcon reads it, a mounted path as is and anything else under the project.
        NODISCARD RUNTIME_API FFixedString GetProjectIconPath() const;

        // Union of project and enabled-plugin cook roots, where a legacy GameStartupMap becomes one root when none exist.
        RUNTIME_API TVector<FCookRoot> GetCookRoots() const;

        // Whether any world runs a map that came from a file, as a started game does.
        NODISCARD RUNTIME_API bool HasOpenMap() const;

        // Whether this process only makes a package, sharing the project with an editor that may be open on it.
        NODISCARD virtual bool IsPackaging() const { return false; }

        // A tool's temporary frame rate cap, which wins over the saved setting until set back to a negative value.
        RUNTIME_API void SetFrameRateCapOverride(int32 Cap) { FrameRateCapOverride = Cap; }
        RUNTIME_API int32 GetFrameRateCapOverride() const { return FrameRateCapOverride; }

        // The player's own cap from their settings, below a tool's override and above the project's MaxFPS. Negative clears it.
        RUNTIME_API void SetUserFrameRateLimit(int32 Cap) { UserFrameRateLimit = Cap; }
        RUNTIME_API int32 GetUserFrameRateLimit() const { return UserFrameRateLimit; }

        // A slower rate for a process with nothing to do, kept until set back to zero. WakeFrame cuts each idle wait short.
        RUNTIME_API void SetIdleFrameRate(int32 FramesPerSecond) { IdleFrameRate = FramesPerSecond; }

        // Safe from any thread, so work arriving elsewhere starts the next frame now instead of after an idle wait.
        RUNTIME_API void WakeFrame();

        // The cap this frame paces to, where 0 means uncapped.
        RUNTIME_API int32 GetMaxFrameRate() const;

        // The rate of the monitor the window is on, asked for once a second, or zero without a window.
        RUNTIME_API float GetDisplayRefreshRate();

        /** Queues world travel; swap runs at next FrameStart. Prefers PIE Game world; preserves editor proxy on PIE exit. */
        RUNTIME_API void Travel(FStringView WorldPath, CWorld* FromWorld = nullptr);

        /** Gameplay quit: ends the PIE session in the editor (via FCoreDelegates::Get().OnGameQuitRequested),
         *  exits the process in a packaged game. Safe to call from inside a world tick. */
        RUNTIME_API void RequestExitGame();
        
        /** The proper entry point: host a level (Map [+ bListen]), open standalone, or connect to URL.Host. */
        // FromWorld picks which running world swaps or connects, since editor PIE runs one per player.
        RUNTIME_API void OpenLevel(const FURL& URL, CWorld* FromWorld = nullptr);

        /** Convenience: open Map as a listen server on Port. */
        RUNTIME_API void HostLevel(FStringView Map, uint16 Port = 7777);

        /** Convenience: open Map as a dedicated (clientless, non-rendered) server on Port. */
        RUNTIME_API void HostDedicatedLevel(FStringView Map, uint16 Port = 7777);

        /** Convenience: connect to Host:Port as a client. The server tells us which level to load (Welcome). */
        RUNTIME_API void ConnectToServer(FStringView Host, uint16 Port = 7777);

    protected:

        // Drops the objects the engine holds, after every job has finished and before the object system goes.
        RUNTIME_API virtual void ReleaseOwnedObjects();

        /** Loads Project.GameStartupMap as a Game world. Editor overrides to no-op. */
        RUNTIME_API virtual void LoadStartupMap();

        // A headless process of -bots=N scripted clients that connect to a server, for load testing it.
        void LoadBotWorlds(FStringView MapName);

        // Creates the developer UI on Layer, the editor chrome's in the editor and the overlay's in a game.
        void StartDevelopmentTools(EInputLayer Layer);

        // Null where the developer UI is compiled out or a game runs headless, so every frame hook reads the same.
        IDevelopmentToolUI* GetActiveDevelopmentTools() const;

        // The game's name, followed by engine and frame details in any build but Shipping.
        void RefreshWindowTitle(double AverageFrameSeconds = 0.0);
        void ApplySharedDerivedDataPath();
        void ApplyProjectIcon();

        // The player's saved window, vsync, frame limit and quality, applied before the first level renders.
        void ApplyUserSettings();
        double                        TitleSampleStart = 0.0;
        uint32                        TitleSampleFrames = 0;

        // The half of opening a project that needs no engine subsystem, so a startup project runs it before any starts.
        RUNTIME_API bool MountProject(FStringView Path);

        // False refuses the mount, which the editor does for a project another editor already has open.
        virtual bool ClaimProject(FStringView /*ProjectDirectory*/) { return true; }

        // The editor's tools with no window to draw them, which a headless editor starts in place of its UI.
        virtual void StartHeadlessTools() {}

        // Settings, the project module, assets, scripts and the startup map, once the engine is up.
        RUNTIME_API void StartProject();

        // Runs every queued travel, open and connect, at FrameStart.
        RUNTIME_API void ProcessPendingTravel();

        // Gives the OS back memory that nothing has needed for a while, a little per frame.
        void TrimUnusedHeap();

    protected:

        FUpdateContext          UpdateContext;

        // Ideal wake time for the frame-rate cap, advanced by one frame budget per frame.
        double                  FrameTargetTime = 0.0;

        void PaceDeltaToDisplay(double Now);

        // Wall time the paced delta has paid out up to, and the display interval it pays in.
        double                  PacedClock = 0.0;
        float                   DisplayRefreshRate = 0.0f;
        double                  RefreshCheckTime = -1.0;

        // One queued map change, and with bOpen the URL whose role, port and options the new world takes.
        struct FPendingTravel
        {
            FString                 Path;
            TWeakObjectPtr<CWorld>  FromWorld;
            bool                    bOpen = false;
            FURL                    URL;
        };

        // One per world, so several worlds in one process, such as the clients of a play session, can each change map in a frame.
        TVector<FPendingTravel> PendingTravels;

        void QueueTravel(FPendingTravel&& Travel);
        void TravelNow(FPendingTravel& Pending);
        void ConnectNow(const FURL& URL, CWorld* FromWorld);
        FWorldContext* FindTravelContext(CWorld* FromWorld) const;

        // Engine time the current level began, so a travel can report how the level it leaves ran.
        double                  LevelStartSeconds = 0.0;

        int32                   FrameRateCapOverride = -1;
        int32                   UserFrameRateLimit = -1;
        int32                   IdleFrameRate = 0;

        FMutex                  FrameWakeMutex;
        FConditionVariable      FrameWakeCondition;
        bool                    bFrameWakeRequested = false;

        double                  NextHeapTrimTime = 0.0;
        size_t                  HeapTrimBytesLeft = 0;


        #if USING(WITH_DEV_UI)
        TUniquePtr<IDevelopmentToolUI> DeveloperToolUI;
        #endif

        TUniquePtr<FPrimitiveManager> PrimitiveManager;
        TUniquePtr<FSaveStorageOwner> SaveStorage;
        TUniquePtr<FContentPacks>     ContentPacks;
        TUniquePtr<FUIManager>        UserInterface;
        TStrongObjectPtr<CFont>       DefaultFont;
        
        FString                     ProjectName;
        FFixedString                ProjectPath;
        FFixedString                ProjectFile;
        FDerivedDataStore           DerivedData;
        FTerrainStoreRegistry       TerrainStores;

        // Read by MountProject, applied by StartProject once project settings are writable.
        TVector<FString>            LegacyCookRoots;


        FProjectLoadedDelegate  OnProjectLoaded;
        
        bool                    bCloseRequested = false;
        bool                    bEngineReadyToClose = false;
        bool                    bStartCookedRuntime = false;

    private:

        struct FBootTimer;

        // The stages of Init in the order they run. The first is false when no project was mounted.
        bool MountStartupFilesystems(FBootTimer& Boot);
        void InitializeCoreSystems(FBootTimer& Boot);
        void InitializeRendererAndParallelSubsystems(FBootTimer& Boot, bool bProjectMounted);
        void InitializeReflectionAndWorld(FBootTimer& Boot);
        void InitializeEditorTools(FBootTimer& Boot);
        void InitializeUserInterface(FBootTimer& Boot);

        // Loads a phase's plugin modules, then registers the types and reads the settings they brought.
        void LoadPluginPhase(EPluginLoadingPhase Phase);

        // The package beside the executable for a cooked game, and otherwise the project the launch names.
        bool MountStartupProject();

        // Mounts every pak in the data folder and the loose overlay, then loads the package's config.
        bool MountCookedRuntime();

        bool LoadProjectModule();

        FUIntVector2 EngineViewportSize = FUIntVector2(0, 0);
    };
    
    namespace Global
    {
        RUNTIME_API extern FEngine* GEngine;

        // Set by LuminaMain for a dedicated server process, which runs without window, RHI, audio or UI.
        RUNTIME_API extern bool GIsHeadless;
    }
}
