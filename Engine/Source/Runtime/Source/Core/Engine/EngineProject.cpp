#include "RuntimePCH.h"
#include "Engine.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetRegistry/CookRoot.h"
#include "Config/Config.h"
#include "Config/EngineSettings.h"
#include "Config/GameUserSettings.h"
#include "Core/Application/Application.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Json/Json.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Plugin/PluginManager.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Windows/Window.h"
#include "FileSystem/FileSystem.h"
#include "FileSystem/PakFileSystem.h"
#include "Input/InputActionMap.h"
#include "Input/InputViewport.h"
#include "Log/Log.h"
#include "Pak/PakArchive.h"
#include "Paths/Paths.h"
#include "Physics/Physics.h"
#include "Platform/CrashHandler.h"
#include "Platform/CrashReporter.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Renderer/RHI.h"
#include "Renderer/ShaderPaths.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "TaskSystem/TaskSystem.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/WorldManager.h"

#if USING(WITH_EDITOR)
#include "Tools/Dialogs/Dialogs.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#endif

namespace Lumina
{
    // The command line's project, or in the editor the one it had open last, which a game must never reopen.
    static FString FindStartupProject()
    {
        if (const TOptional<FFixedString> Argument = Global::GCommandLine->Get("Project"))
        {
            return FString(FStringView(*Argument.GetValue(), Argument.GetValue().Len()));
        }

        #if WITH_EDITOR
        const FString PrefsPath = Paths::GetEngineDirectory() + "/Editor/Config/EditorPreferences.json";

        // LoadFileIntoString logs a missing file as an error, which is what every clean clone looks like.
        FString Json;
        FJsonValue Root;
        if (Filesystem::Exists(PrefsPath) && FileHelper::LoadFileIntoString(Json, PrefsPath) && FJsonValue::Parse(Json.View(), Root))
        {
            const FStringView Stored = Root["EditorSettings"]["StartupProject"].AsString();
            if (!Stored.IsEmpty() && Stored != "NULL" && Filesystem::Exists(Stored))
            {
                return FString(Stored);
            }
        }
        #endif

        return {};
    }

    // Accepts either the .lproject itself or the directory holding it, since both spellings reach here.
    static FString ResolveProjectDescriptor(FStringView PathOrDirectory)
    {
        if (PathOrDirectory.IsEmpty())
        {
            return FString();
        }

        if (!Filesystem::IsDirectory(PathOrDirectory))
        {
            return FString(PathOrDirectory.GetData(), PathOrDirectory.Len());
        }

        FString Found;
        Filesystem::IterateDirectory(PathOrDirectory, [&Found](const Filesystem::FDirectoryEntry& Entry)
        {
            if (Entry.IsFile() && Entry.GetExtension() == ".lproject")
            {
                Found = FStringView(Entry.FullPath.GetData(), Entry.FullPath.Len());
                return Filesystem::EVisit::Stop;
            }

            return Filesystem::EVisit::Continue;
        });

        if (Found.IsEmpty())
        {
            LOG_WARN("No .lproject file was found in '{}'.", PathOrDirectory);
        }

        return Found;
    }

    // The .lproject's plugin list, read the way LuminaBuildTool reads it, so a plugin the project enables is one that gets built.
    static TVector<FProjectPluginOverride> ParseProjectPluginOverrides(const FJsonValue& Project)
    {
        TVector<FProjectPluginOverride> Overrides;
        const TSpan<const FJsonValue> Entries = Project["Plugins"].AsArray();
        Overrides.Reserve(Entries.Num());
        for (const FJsonValue& Entry : Entries)
        {
            if (!Entry.IsObject())
            {
                continue;
            }
            FProjectPluginOverride Override;
            Override.Name = Entry["Name"].AsString();
            Override.bEnabled = Entry["Enabled"].AsBool(Override.bEnabled);
            if (!Override.Name.IsEmpty())
            {
                Overrides.Emplace(Move(Override));
            }
        }
        return Overrides;
    }

    TVector<FCookRoot> FEngine::GetCookRoots() const
    {
        TVector<FCookRoot> Result;

        // Each entry is an asset path with an implicit Main chunk, since advanced chunking is plugin-only.
        if (Global::GConfig != nullptr)
        {
            const CProjectSettings* Settings = GetDefault<CProjectSettings>();
            const TVector<TSoftObjectPtr<CWorld>>& Roots = Settings->CookRoots;
            Result.Reserve(Roots.Num() + 1);

            // The game boots this map, so a project that only names its startup map still cooks it.
            const FString StartupMap = Settings->GameStartupMap.GetPath();
            if (!StartupMap.IsEmpty())
            {
                Result.Emplace(StartupMap, FName("Main"));
            }

            for (const TSoftObjectPtr<CWorld>& SoftRoot : Roots)
            {
                FString RootPath = SoftRoot.GetPath();
                if (RootPath.IsEmpty() || RootPath.View() == StartupMap.View()) continue;
                FCookRoot Root;
                Root.Asset = Move(RootPath);
                Root.Chunk = FName("Main");
                Result.Emplace(Move(Root));
            }

            for (const FString& Folder : Settings->CookFolders)
            {
                if (!Folder.IsEmpty())
                {
                    Result.Emplace(Folder.EndsWith("/") ? Folder : Folder + "/", FName("Main"));
                }
            }
        }

        // Plugin descriptors can specify per-root chunk hints, and only enabled plugins contribute.
        for (const FPlugin* Plugin : FPluginManager::Get().GetAllPlugins())
        {
            if (!Plugin->IsEnabled())                  continue;
            for (const FCookRoot& Root : Plugin->GetDescriptor().CookRoots)
            {
                Result.Add(Root);
            }
        }

        return Result;
    }

    void FEngine::LoadProject(FStringView Path)
    {
        if (MountProject(Path))
        {
            StartProject();
        }
    }

    bool FEngine::MountStartupProject()
    {
        if (bStartCookedRuntime)
        {
            return MountCookedRuntime();
        }

        const FString Project = FindStartupProject();
        return !Project.IsEmpty() && MountProject(Project);
    }

    bool FEngine::MountProject(FStringView Path)
    {
        const FString Descriptor = ResolveProjectDescriptor(Path);

        FString JsonData;
        if (Descriptor.IsEmpty() || !FileHelper::LoadFileIntoString(JsonData, Descriptor))
        {
            LOG_ERROR("Could not read a project descriptor at '{}'.", Path);
            return false;
        }

        FJsonValue Data;
        FJsonParseError Error;
        if (!FJsonValue::Parse(JsonData.View(), Data, &Error))
        {
            LOG_ERROR("Failed to parse project file '{}': {}", Path, Error.Message);
            return false;
        }

        if (!Data.IsObject() || !Data.Contains("ProjectID") || !Data.Contains("Name"))
        {
            LOG_ERROR("Project file '{}' is missing required fields (ProjectID/Name).", Path);
            return false;
        }

        const FFixedString NormalizedDescriptor = Paths::Normalize(Descriptor);
        const FFixedString Directory(VFS::Parent(NormalizedDescriptor));
        if (!ClaimProject(Directory))
        {
            return false;
        }

        ProjectFile                     = NormalizedDescriptor;
        ProjectPath                     = Directory;
        ProjectName                     = Data["Name"].AsString();

        FFixedString ConfigDir          = Paths::Combine(ProjectPath, "Config");
        FFixedString GameRootDir        = Paths::Combine(ProjectPath, "Game");
        FFixedString GameContentDir     = Paths::Combine(GameRootDir, "Content");
        FFixedString GameScriptsDir     = Paths::Combine(GameRootDir, "Scripts");
        FFixedString GameShadersDir     = Paths::Combine(GameRootDir, "Shaders");
        FFixedString BinariesDirectory  = Paths::Combine(ProjectPath, "Binaries");

        Filesystem::MakeDirectoryTree(GameContentDir);
        Filesystem::MakeDirectoryTree(GameScriptsDir);
        // Assets, C# and Slang all live under the one /Game mount, in their own subdirectories.
        Filesystem::MakeDirectoryTree(GameShadersDir);
        
        const FFixedString LogsDir = Paths::Combine(ProjectPath, "Logs");
        Filesystem::MakeDirectoryTree(LogsDir);
        Logging::SetLogFileDirectory(LogsDir);

        const FFixedString CrashDumpsDir = Paths::Combine(ProjectPath, "CrashDumps");
        Filesystem::MakeDirectoryTree(CrashDumpsDir);
        CrashHandler::SetCrashDumpDirectory(CrashDumpsDir);
        
        CrashReporting::SetAttribute("Project", ProjectName);
        CrashReporting::ClearAttachments();
        CrashReporting::AddAttachment(Logging::GetLogFilePath());
        
        VFS::Unmount("/Game");
        VFS::Unmount("/Config");
        VFS::Mount<VFS::FNativeFileSystem>("/Game", GameRootDir);
        VFS::Mount<VFS::FNativeFileSystem>("/Config", ConfigDir);

        Global::GConfig->LoadPath("/Config");

        FPluginManager::Get().DiscoverProjectPlugins(ProjectPath);

        if (const TVector<FProjectPluginOverride> Overrides = ParseProjectPluginOverrides(Data); !Overrides.IsEmpty())
        {
            FPluginManager::Get().ApplyProjectOverrides(Overrides);
        }
        
        LegacyCookRoots.Reset();
        for (const FJsonValue& Root : Data["CookRoots"].AsArray())
        {
            const FJsonValue& Asset = Root.IsObject() ? Root["Asset"] : Root;
            if (Asset.IsString())
            {
                LegacyCookRoots.Emplace(Asset.AsString());
            }
        }

        return true;
    }

    bool FEngine::MountCookedRuntime()
    {
        // A package holds the descriptors of exactly the plugins its project had on, whatever each one's own default says.
        TVector<FProjectPluginOverride> Staged;
        for (const FPlugin* Plugin : FPluginManager::Get().GetAllPlugins())
        {
            Staged.Add({ FString(Plugin->GetName().GetData(), Plugin->GetName().Len()), true });
        }
        FPluginManager::Get().ApplyProjectOverrides(Staged);

        // A package keeps its paks in the data folder beside the exe.
        const FString& DataDir = Paths::GetGameDataDirectory();

        // One .pak per chunk, sorted for a deterministic mount order.
        TVector<FFixedString> PakPaths;
        Filesystem::IterateDirectory(DataDir, [&PakPaths](const Filesystem::FDirectoryEntry& Entry)
        {
            if (Entry.IsDirectory() || Entry.GetExtension() != FStringView(".pak"))
            {
                return;
            }

            PakPaths.Emplace(Entry.FullPath.GetData(), Entry.FullPath.Len());
        });
        Algo::Sort(PakPaths);

        if (PakPaths.IsEmpty())
        {
            LOG_ERROR("No .pak file was found in '{}', and a game started without -project runs from its package.", *DataDir);
            return false;
        }

        bool bHasConfig = false;
        for (const FFixedString& PakPath : PakPaths)
        {
            TSharedPtr<FPakArchive> Archive = FPakArchive::Open(PakPath);
            if (!Archive)
            {
                LOG_ERROR("Could not open the pak '{}'.", *PakPath);
                return false;
            }

            // One archive is shared by every mount it exposes.
            for (const FString& Alias : Archive->GetTopLevelAliases())
            {
                VFS::Mount<VFS::FPakFileSystem>(FFixedString(*Alias, Alias.Len()), Archive);
                LOG_DISPLAY("Mounted the pak '{}' at '{}'.", *PakPath, *Alias);
            }

            bHasConfig |= Archive->HasEntry("/Config/GameSettings.json");
        }

        // Mounted after the paks, so a loose file wins over a cooked one of the same path.
        const FString LooseDir = DataDir + "/" + Paths::LooseContentDirectory;
        if (Filesystem::Exists(LooseDir))
        {
            Filesystem::IterateDirectory(LooseDir, [](const Filesystem::FDirectoryEntry& Entry)
            {
                if (Entry.IsDirectory())
                {
                    const FFixedString Alias = Paths::Combine("/", Entry.Name);
                    VFS::Mount<VFS::FNativeFileSystem>(Alias, Entry.FullPath);
                    LOG_DISPLAY("Mounted the loose files '{}' at '{}'.", Entry.FullPath, *Alias);
                }
            });
        }

        if (!bHasConfig)
        {
            LOG_WARN("No pak holds /Config/GameSettings.json, so the game runs on default settings.");
            return true;
        }

        Global::GConfig->LoadPath("/Config");

        // The cooker stashes the project name in config, which names the module beside the exe and the player's save folder.
        ProjectName = Global::GConfig->Get<FString>("Project.Name");
        return true;
    }

#if WITH_EDITOR
    // The editor cannot relink binaries it has loaded, so it closes and the build tool reopens the project once built.
    static bool OfferProjectRebuild(FStringView Name, FStringView ProjectFile, FStringView Reason)
    {
        const FString Script = Paths::GetBuildToolScript();
        if (Script.IsEmpty() || Global::GIsHeadless || Global::GCommandLine->Has("benchmark"))
        {
            return false;
        }

        if (!Dialogs::Confirmation("Rebuild Project", "The code for {} {}.\n\nRebuild it now? The editor closes, builds the project, then opens it again.", Name, Reason))
        {
            return false;
        }

        #if defined(LE_PLATFORM_WINDOWS)
        // The window stays open after a failed build so its errors can be read.
        const FString Executable = "cmd.exe";
        const FString Params = Format("/c \"\"{}\" Open \"{}\" -WaitForEditor || pause\"", Script, ProjectFile);
        #else
        const FString& Executable = Script;
        const FString Params = Format("Open \"{}\" -WaitForEditor", ProjectFile);
        #endif

        if (const int Error = Platform::LaunchProcess(UTF8_TO_TCHAR(*Executable), UTF8_TO_TCHAR(*Params)); Error != 0)
        {
            LOG_ERROR("Could not start the project rebuild (system error {}).", Error);
            return false;
        }

        FApplication::RequestExit();
        return true;
    }
#endif

    // A package ships its registry baked, which saves walking every asset at boot.
    static bool LoadBakedAssetRegistry()
    {
        TVector<uint8> Blob;
        if (!VFS::ReadFile(Blob, "/Engine/AssetRegistry.bin"))
        {
            return false;
        }

        FMemoryReader Reader(Blob);
        if (!FAssetRegistry::Get().LoadFromArchive(Reader))
        {
            LOG_WARN("/Engine/AssetRegistry.bin failed validation, so assets are found by walking the package.");
            return false;
        }

        LOG_DISPLAY("Loaded the baked asset registry ({} bytes).", Blob.Num());
        return true;
    }

    void FEngine::ApplySharedDerivedDataPath()
    {
        const FString& Setting = GetDefault<CProjectSettings>()->SharedArtifactCachePath;
        const bool bRelative = !Setting.IsEmpty() && Setting[0] != '/' && Setting[0] != '\\' && Setting.Find(':') == Constants::kIndexNone;
        DerivedData.SetSharedDirectory(bRelative && !ProjectPath.IsEmpty() ? FString(*Paths::Combine(ProjectPath, Setting)) : Setting);
    }

    void FEngine::StartProject()
    {
        // A project opened after boot mounts its /Config late, so settings that waited on those files load here.
        Global::GConfig->DiscoverAndLoadSettings();
        ApplySharedDerivedDataPath();

        CProjectSettings* ProjectSettings = GetMutableDefault<CProjectSettings>();
        if (ProjectSettings->CookRoots.IsEmpty() && !LegacyCookRoots.IsEmpty())
        {
            TVector<TSoftObjectPtr<CWorld>> Migrated;
            Migrated.Reserve(LegacyCookRoots.Num());
            for (const FString& Root : LegacyCookRoots)
            {
                Migrated.Emplace(FStringView(*Root, Root.Len()));
            }
            LOG_INFO("LoadProject: migrating {} cook root(s) from .lproject to Project settings", Migrated.Num());
            ProjectSettings->CookRoots = Move(Migrated);
            Global::GConfig->SaveSettings(CProjectSettings::StaticClass());
        }
        LegacyCookRoots.Reset();

        if (!LoadProjectModule())
        {
            return;
        }

        // The project's module is in, so plugin modules that build on its types load here.
        LoadPluginPhase(EPluginLoadingPhase::PostProjectLoad);

        // A project opened after boot, or a module that just loaded, brings shader roots the compiler has not walked.
        Shaders::PrecompileNewRoots();

        if (!bStartCookedRuntime || !LoadBakedAssetRegistry())
        {
            FAssetRegistry::Get().RunInitialDiscovery();

            // Discovery is async and LoadStartupMap resolves by path, which finds nothing in a registry still filling in.
            Jobs::WaitForSpawned();
        }

        // Must run after GConfig->LoadPath but before any OnReady script body.
        FInputActionMap::Get().RebuildFromSettings();

        // Before the startup map, so its scripts are minted when it loads. A package ships them compiled.
        if (bStartCookedRuntime)
        {
            DotNet::LoadCookedScripts();
        }
        else
        {
            DotNet::ReloadScripts();
        }

        // Before the startup map builds any bodies, since Box3D reads its tolerances as shapes are made.
        Physics::SetLengthUnitsPerMeter(GetDefault<CProjectSettings>()->PhysicsLengthUnitsPerMeter);

        RefreshWindowTitle();
        ApplyProjectIcon();
        ApplyUserSettings();
        LoadStartupMap();

        OnProjectLoaded.Broadcast();
    }

    // False when a rebuild was offered and accepted, which closes the editor instead of finishing the load.
    bool FEngine::LoadProjectModule()
    {
        // A package keeps the module beside its executable, and a project tree keeps it in its own Binaries.
        const FFixedString ModuleFile = Paths::MakeModuleFileName(ProjectName);
        const FFixedString DLLPath = bStartCookedRuntime
            ? Paths::Combine(Paths::Parent(Platform::GetCurrentProcessPath()), ModuleFile)
            : Paths::Combine(ProjectPath, "Binaries", LUMINA_PLATFORM_NAME, ModuleFile);

        // A monolithic game links its module into the executable, and LoadModule finds it registered there by name.
        if (Paths::Exists(DLLPath) || FModuleManager::Get().HasStaticFactory(FName(*ProjectName)))
        {
            if (FModuleManager::Get().LoadModule(DLLPath) != nullptr)
            {
                RegisterPendingTypes();
            }
            else
            {
                const FString& LoadError = FModuleManager::Get().GetLastLoadError();
                if (!LoadError.IsEmpty())
                {
                    LOG_ERROR("Project module '{}' was not loaded: {}", ProjectName, LoadError);
#if WITH_EDITOR
                    if (OfferProjectRebuild(ProjectName, ProjectFile, Format("does not match this editor ({})", LoadError)))
                    {
                        return false;
                    }
                    ImGuiX::Notifications::NotifyError(
                        "Project '{}' code was not loaded: {}. Rebuild the project for this engine (matching configuration/platform).",
                        ProjectName, LoadError);
#endif
                }
                else
                {
                    LOG_INFO("No project module found");
                }
            }
        }
#if WITH_EDITOR
        else if (Paths::Exists(Paths::Combine(ProjectPath, "Source", FFixedString(*ProjectName).Append(".Target.cs")))
            && OfferProjectRebuild(ProjectName, ProjectFile, "has not been built yet"))
        {
            return false;
        }
#endif
        return true;
    }

    void FEngine::ApplyUserSettings()
    {
        // The editor owns its window, and a play session applies quality on its own start instead.
        #if !USING(WITH_EDITOR)
        CGameUserSettings::Get().Apply();
        #endif
    }

    void FEngine::LoadBotWorlds(FStringView MapName)
    {
        const int32 Count = Math::Clamp(Global::GCommandLine->GetInt("bots").Get(1), 1, 512);
        FURL Target;
        if (TOptional<FFixedString> ConnectArg = Global::GCommandLine->Get("connect"))
        {
            Target = FURL::Parse(FStringView(*ConnectArg.GetValue(), ConnectArg.GetValue().Len()));
        }
        const FString Host = Target.Host.IsEmpty() ? FString("127.0.0.1") : Target.Host;
        const uint16 Port = Target.Port != 0 ? Target.Port : 7777;

        CWorld* SourceWorld = LoadObject<CWorld>(MapName);
        if (SourceWorld == nullptr)
        {
            LOG_ERROR("[Net] Bots could not load '{}'.", *FString(MapName.GetData(), MapName.Len()));
            return;
        }

        // Each bot is a whole client world of its own, which is what a separate player's machine would run.
        for (int32 Index = 0; Index < Count; ++Index)
        {
            TStrongObjectPtr<CWorld> BotWorld = CWorld::DuplicateWorld(SourceWorld);
            if (BotWorld == nullptr)
            {
                continue;
            }
            FWorldContext* Context = Global::GWorldManager->CreateWorldContext(BotWorld.Get(), EWorldType::Game, ENetMode::Client, true);
            if (Context == nullptr)
            {
                continue;
            }
            Context->SourceWorld  = SourceWorld;
            Context->MapPath      = FString(MapName.GetData(), MapName.Len());
            Context->NetHost      = Host;
            Context->NetPort      = Port;
            Context->NetOptions   = Target.Options;
            Context->bBot         = true;
        }
        LOG_DISPLAY("[Net] Started {} bot client(s) for {}:{}.", Count, *Host, Port);
    }

    bool FEngine::HasOpenMap() const
    {
        return Global::GWorldManager != nullptr && Algo::AnyOf(Global::GWorldManager->GetContexts(), [](const auto& Context)
        {
            return Context->World.IsValid() && !Context->MapPath.IsEmpty();
        });
    }

    void FEngine::LoadStartupMap()
    {
        FString RawMapName;
        if (TOptional<FFixedString> MapArg = Global::GCommandLine->Get("map"))
        {
            RawMapName = FStringView(*MapArg.GetValue(), MapArg.GetValue().Len());
        }
        if (RawMapName.IsEmpty())
        {
            RawMapName = GetDefault<CProjectSettings>()->GameStartupMap.GetPath();
        }
        if (RawMapName.IsEmpty())
        {
            // A folder root names content to ship, not a world to boot.
            for (const FCookRoot& Root : GetCookRoots())
            {
                if (!Root.Asset.EndsWith("/"))
                {
                    RawMapName = Root.Asset;
                    LOG_DISPLAY("No Project.GameStartupMap set; falling back to first cook root '{}'.", *RawMapName);
                    break;
                }
            }
        }

        if (RawMapName.IsEmpty())
        {
            LOG_WARN("No startup map: set Project.GameStartupMap or add at least one Project.CookRoots entry. Runtime has no world to run.");
            return;
        }

        // A map may carry URL options, such as listen to host it and a password its players must give.
        FURL StartURL;
        if (const int32 Query = RawMapName.Find('?'); Query != Constants::kIndexNone)
        {
            StartURL.ApplyOptions(RawMapName.Mid(Query + 1));
            RawMapName = RawMapName.Mid(0, Query);
        }

        // Tolerate legacy absolute paths from before the path resolver.
        const FFixedString MapName = VFS::ResolveToVirtualPath(RawMapName);
        LOG_DISPLAY("LoadStartupMap: loading '{}' (resolved '{}').", *RawMapName, *MapName);

        if (Global::GCommandLine->Has("bots"))
        {
            LoadBotWorlds(FStringView(*MapName, MapName.Len()));
            return;
        }

        // Wire-level load bots run inside the network runtime and never need a world of their own.
        if (Global::GCommandLine->Has("netbots"))
        {
            LOG_DISPLAY("LoadStartupMap: skipped, this process only runs network load bots.");
            return;
        }

        if (Global::GIsHeadless)
        {
            StartURL.Map        = FString(*MapName);
            StartURL.Port       = static_cast<uint16>(Global::GCommandLine->GetInt("port").Get(StartURL.Port));
            StartURL.bListen    = true;
            StartURL.bDedicated = true;
            LOG_DISPLAY("[Net] Starting dedicated server on port {} hosting '{}'.", StartURL.Port, *MapName);
            OpenLevel(StartURL);
            return;
        }

        CWorld* SourceWorld = LoadObject<CWorld>(FStringView(*MapName, MapName.Len()));
        if (SourceWorld == nullptr)
        {
            LOG_ERROR("Failed to load startup map '{}' (resolved to '{}').", *RawMapName, *MapName);
            return;
        }

        // Duplicate so the cached asset isn't the live world; Travel would tear it down otherwise.
        TStrongObjectPtr<CWorld> StartupWorld = CWorld::DuplicateWorld(SourceWorld);
        if (StartupWorld == nullptr)
        {
            LOG_ERROR("Failed to duplicate startup map '{}'.", *MapName);
            return;
        }

        const ENetMode StartMode = StartURL.bListen ? ENetMode::ListenServer : ENetMode::Standalone;
        FWorldContext* Context = Global::GWorldManager->CreateWorldContext(StartupWorld.Get(), EWorldType::Game, StartMode);
        if (Context == nullptr)
        {
            LOG_ERROR("LoadStartupMap: CreateWorldContext returned null; world won't tick.");
            return;
        }
        Context->SourceWorld  = SourceWorld;
        Context->MapPath      = FString(*MapName);
        Context->NetPort      = StartURL.Port;
        Context->NetOptions   = StartURL.Options;

        // A game started to join someone goes there from its startup map, which is what it falls back to.
        if (TOptional<FFixedString> Connect = Global::GCommandLine->Get("connect"); Connect && !StartURL.bListen)
        {
            OpenLevel(FURL::Parse(FStringView(*Connect.GetValue(), Connect.GetValue().Len())));
        }

        if (FInputViewport* Primary = Global::GApp ? Global::GApp->GetPrimaryViewport() : nullptr)
        {
            Primary->SetWorld(StartupWorld.Get());
        }
        else
        {
            LOG_WARN("LoadStartupMap: no primary viewport, world loaded but nothing will render.");
        }
    }

    void FEngine::ApplyProjectIcon()
    {
        // The editor keeps the Lumina icon.
        #if !USING(WITH_EDITOR)
        FWindow* Window = Global::GIsHeadless ? nullptr : Windowing::GetPrimaryWindowHandle();
        if (Window == nullptr)
        {
            return;
        }

        const FFixedString Icon = GetProjectIconPath();
        Window->SetIcon(Icon.IsEmpty() ? FFixedString("/Engine/Resources/Textures/Lumina.png") : Icon);
        #endif
    }

    FFixedString FEngine::GetProjectIconPath() const
    {
        const FString& Icon = GetDefault<CProjectSettings>()->Icon;
        return Icon.IsEmpty() || Icon[0] == '/' ? FFixedString(*Icon, Icon.Len()) : Paths::Combine(ProjectPath, Icon);
    }

    void FEngine::RefreshWindowTitle(double AverageFrameSeconds)
    {
        // The editor draws its own title bar, so only a game window carries the game's name.
        #if !USING(WITH_EDITOR)
        FWindow* Window = Global::GIsHeadless ? nullptr : Windowing::GetPrimaryWindowHandle();
        if (Window == nullptr)
        {
            return;
        }

        const CProjectSettings* Settings = GetDefault<CProjectSettings>();
        FString Title = Settings != nullptr && !Settings->GameDisplayName.IsEmpty() ? Settings->GameDisplayName : ProjectName;
        if (Title.IsEmpty())
        {
            Title = "Lumina";
        }

        #if !defined(LE_SHIPPING)
        const RHI::FDeviceCaps& Gpu = RHI::GetDeviceCaps();
        Title += Format(" | Lumina {} {} | {} | {}", LUMINA_VERSION, LUMINA_CONFIGURATION_NAME, *Gpu.APIName, *Gpu.Name);
        if (AverageFrameSeconds > 0.0)
        {
            Title += Format(" | {:.0f} fps, {:.2f} ms", 1.0 / AverageFrameSeconds, AverageFrameSeconds * 1000.0);
        }
        #endif

        Window->SetTitle(Title);
        #else
        (void)AverageFrameSeconds;
        #endif
    }

    FFixedString FEngine::GetProjectContentDirectory() const
    {
        if (!HasLoadedProject())
        {
            return {};
        }

        return Paths::Combine(ProjectPath, "Game", "Content");

    }

    FFixedString FEngine::GetProjectScriptsDirectory() const
    {
        if (!HasLoadedProject())
        {
            return {};
        }

        return Paths::Combine(ProjectPath, "Game", "Scripts");
    }

    FFixedString FEngine::GetProjectShadersDirectory() const
    {
        if (!HasLoadedProject())
        {
            return {};
        }

        return Paths::Combine(ProjectPath, "Game", "Shaders");
    }
}
