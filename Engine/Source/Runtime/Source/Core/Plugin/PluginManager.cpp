#include "RuntimePCH.h"
#include "PluginManager.h"
#include "Plugin.h"
#include "Containers/StringFormat.h"
#include "PluginDescriptor.h"
#include "MountRoots.h"

#include "Core/Module/ModuleManager.h"
#include "FileSystem/FileSystem.h"
#include "FileSystem/NativeFileSystem.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Process/PlatformProcess.h"

#include "Platform/Filesystem/PlatformFilesystem.h"

namespace Lumina
{
    FPluginManager& FPluginManager::Get()
    {
        static FPluginManager Instance;
        return Instance;
    }

    void FPluginManager::DiscoverEnginePlugins()
    {
        const FString& EngineDir = Paths::GetEngineDirectory();
        if (EngineDir.IsEmpty())
        {
            return;
        }
        FString Root = EngineDir;
        Root += "/Plugins";
        DiscoverDirectory(Root, /*bIsEngine*/true);
    }

    void FPluginManager::DiscoverProjectPlugins(FStringView ProjectDir)
    {
        if (ProjectDir.IsEmpty() || FStringView(ProjectDirectory) == ProjectDir)
        {
            return;
        }
        ProjectDirectory = FStringView(ProjectDir.GetData(), ProjectDir.Len());
        FString Root = ProjectDirectory;
        Root += "/Plugins";
        DiscoverDirectory(Root, /*bIsEngine*/false);
    }

    void FPluginManager::DiscoverDirectory(FStringView RootView, bool bIsEngine)
    {
        if (!Filesystem::IsDirectory(RootView))
        {
            return;
        }

        // Each subdir is a candidate plugin; prefer <SubDir>/<SubDir>.lplugin, else any .lplugin.
        Filesystem::IterateDirectory(RootView, [this, bIsEngine](const Filesystem::FDirectoryEntry& Entry)
        {
            if (!Entry.IsDirectory())
            {
                return;
            }

            const FString PluginDir(Entry.FullPath.GetData(), Entry.FullPath.Len());

            FString Conventional = PluginDir;
            Conventional.AppendChar('/');
            Conventional.Append(Entry.Name.GetData(), Entry.Name.Len());
            Conventional.Append(".lplugin");

            FString Descriptor;

            if (Filesystem::Exists(Conventional))
            {
                Descriptor = Conventional;
            }
            else
            {
                Filesystem::IterateDirectory(PluginDir, [&](const Filesystem::FDirectoryEntry& Candidate) -> Filesystem::EVisit
                {
                    if (Candidate.IsDirectory() || Candidate.GetExtension() != FStringView(".lplugin"))
                    {
                        return Filesystem::EVisit::Continue;
                    }

                    Descriptor = FStringView(Candidate.FullPath.GetData(), Candidate.FullPath.Len());

                    // Warn so a misnamed descriptor surfaces instead of "first .lplugin wins" silently.
                    LOG_WARN("[PluginManager] {} contains a .lplugin not matching the folder name; using {} (rename to {})",
                        PluginDir, Candidate.Name, Conventional);

                    return Filesystem::EVisit::Stop;
                });
            }

            if (Descriptor.IsEmpty())
            {
                return;
            }

            FString DescriptorPath = Descriptor;
            FString PluginDirStr   = PluginDir;
            Paths::Normalize(DescriptorPath);
            Paths::Normalize(PluginDirStr);

            FPluginDescriptor Parsed;
            FString Error;
            if (!FPluginDescriptor::LoadFromFile(DescriptorPath, Parsed, Error))
            {
                ReportLoadFailure(Entry.Name, Format("{} is not valid ({})", DescriptorPath, Error));
                return;
            }
            Parsed.bIsEnginePlugin = bIsEngine;

            // On a duplicate name the first wins and the later ones are logged.
            FName Key(Parsed.Name);
            if (PluginLookup.Contains(Key))
            {
                LOG_WARN("[PluginManager] Duplicate plugin name '{}' at {} ignored (already registered)",
                    Parsed.Name, DescriptorPath);
                return;
            }

            LOG_INFO("[PluginManager] Discovered {} plugin '{}' ({} modules)",
                bIsEngine ? "engine" : "project", Parsed.Name, Parsed.Modules.Num());

            // Nothing else puts a plugin's Binaries directory on the search path for a dependent DLL.
            FString BinariesDir = PluginDirStr;
            BinariesDir += "/Binaries/";
            BinariesDir += LUMINA_PLATFORM_NAME;

            if (Paths::Exists(BinariesDir))
            {
                Platform::AddDLLDirectory(BinariesDir);
            }

            TUniquePtr<FPlugin> Owned = MakeUnique<FPlugin>(Move(Parsed), Move(PluginDirStr), Move(DescriptorPath));
            FPlugin* Raw = Owned.get();
            OwnedPlugins.Emplace(Move(Owned));
            PluginLookup.TryAdd(Key, Raw);
            bLoadOrderDirty = true;
        });
    }

    void FPluginManager::ApplyProjectOverrides(const TVector<FProjectPluginOverride>& Overrides)
    {
        for (const auto& Override : Overrides)
        {
            FPlugin* Plugin = FindPlugin(Override.Name);
            if (!Plugin)
            {
                if (Override.bEnabled)
                {
                    ReportLoadFailure(Override.Name, "the project turns it on, but no plugin of that name was found");
                }
                continue;
            }
            if (Plugin->IsEnabled() != Override.bEnabled)
            {
                LOG_INFO("[PluginManager] Project overrides plugin '{}' to {}",
                    Override.Name, Override.bEnabled ? "Enabled" : "Disabled");
                Plugin->SetEnabled(Override.bEnabled);
                bLoadOrderDirty = true;
            }
        }
    }

    bool FPluginManager::IsModuleApplicable(const FPluginModuleDescriptor& Module) const
    {
        if (Module.Type == EPluginModuleType::Reflection)
        {
            return false;
        }

        #if !WITH_EDITOR
            if (Module.Type == EPluginModuleType::Editor)
            {
                return false;
            }
        #endif

        #if defined(LUMINA_SHIPPING) || defined(LE_SHIPPING)
            if (Module.Type == EPluginModuleType::Developer)
            {
                return false;
            }
        #endif

        if (!Module.SupportedPlatforms.IsEmpty())
        {
            bool bFound = false;
            for (const FString& P : Module.SupportedPlatforms)
            {
                if (P == LUMINA_SYSTEM_NAME)
                {
                    bFound = true;
                    break;
                }
            }
            if (!bFound)
            {
                return false;
            }
        }
        return true;
    }

    bool FPluginManager::IsPluginApplicable(const FPluginDescriptor& Desc) const
    {
        #if !WITH_EDITOR
            if (Desc.bEditorOnly)
            {
                return false;
            }
        #endif
        if (!Desc.SupportedPlatforms.IsEmpty())
        {
            bool bFound = false;
            for (const FString& P : Desc.SupportedPlatforms)
            {
                if (P == LUMINA_SYSTEM_NAME)
                {
                    bFound = true;
                    break;
                }
            }
            if (!bFound)
            {
                return false;
            }
        }
        return true;
    }

    TVector<FPlugin*> FPluginManager::BuildLoadOrder()
    {
        // From the owning vector rather than the lookup, so the order is reproducible.
        TVector<FPlugin*> Wanted;
        for (const TUniquePtr<FPlugin>& Owned : OwnedPlugins)
        {
            if (Owned->IsEnabled() && IsPluginApplicable(Owned->GetDescriptor()))
            {
                Wanted.Add(Owned.get());
            }
        }

        TVector<FPluginLoadFailure> Failures;
        TVector<FPlugin*> Order = OrderPluginsForLoad(Wanted, Failures);
        for (FPluginLoadFailure& Failure : Failures)
        {
            ReportLoadFailure(Failure.Plugin, Move(Failure.Reason));
        }
        return Order;
    }

    TVector<FPlugin*> OrderPluginsForLoad(const TVector<FPlugin*>& Plugins, TVector<FPluginLoadFailure>& OutFailures)
    {
        TVector<FPlugin*> Enabled = Plugins;
        THashMap<FName, FPlugin*> Loading;
        for (FPlugin* P : Enabled)
        {
            Loading.Add(FName(P->GetName()), P);
        }

        const auto Find = [&Loading](const FPluginDependency& Dep) -> FPlugin*
        {
            FPlugin* const* Found = Loading.Find(FName(Dep.Name));
            return Found != nullptr ? *Found : nullptr;
        };
        const auto Resolve = [&Find](const FPluginDependency& Dep) -> FPlugin*
        {
            FPlugin* Found = Find(Dep);
            return Found != nullptr && Found->GetDescriptor().Version >= Dep.Version ? Found : nullptr;
        };

        // Repeated until stable, so skipping one plugin also skips whatever required it; LuminaBuildTool prunes the same way.
        for (bool bChanged = true; bChanged;)
        {
            bChanged = false;
            Enabled.RemoveAll([&](FPlugin* P)
            {
                const FPluginDependency* Unmet = P->GetDescriptor().Dependencies.FindByPredicate(
                    [&](const FPluginDependency& Dep) { return !Dep.bOptional && Resolve(Dep) == nullptr; });
                if (Unmet == nullptr)
                {
                    return false;
                }
                const FPlugin* TooOld = Find(*Unmet);
                OutFailures.Add(FPluginLoadFailure{ FString(P->GetName()), TooOld != nullptr
                    ? Format("it needs version {} of {} and found version {}", Unmet->Version, Unmet->Name, TooOld->GetDescriptor().Version)
                    : Format("it needs {}, which is missing, disabled or not loading", Unmet->Name) });
                Loading.Remove(FName(P->GetName()));
                bChanged = true;
                return true;
            });
        }

        THashMap<FPlugin*, int32> InDegree;
        THashMap<FPlugin*, TVector<FPlugin*>> Edges;
        for (FPlugin* P : Enabled)
        {
            InDegree.Add(P, 0);
        }
        for (FPlugin* P : Enabled)
        {
            for (const FPluginDependency& Dep : P->GetDescriptor().Dependencies)
            {
                if (FPlugin* DepPlugin = Resolve(Dep))
                {
                    Edges.FindOrAdd(DepPlugin).Add(P);
                    InDegree.FindChecked(P) += 1;
                }
            }
        }

        TVector<FPlugin*> Result;
        Result.Reserve(Enabled.Num());

        // Seeded in Enabled order so zero-indegree siblings come out in discovery order.
        TVector<FPlugin*> Frontier;
        Frontier.Reserve(Enabled.Num());
        for (FPlugin* P : Enabled)
        {
            if (InDegree.FindChecked(P) == 0)
            {
                Frontier.Add(P);
            }
        }
        int32 Head = 0;
        while (Head < Frontier.Num())
        {
            FPlugin* P = Frontier[Head++];
            Result.Add(P);
            // Edges were built in Enabled order, so iterating push order keeps dependents stable.
            if (const TVector<FPlugin*>* Dependents = Edges.Find(P))
            {
                for (FPlugin* Dependent : *Dependents)
                {
                    if (--InDegree.FindChecked(Dependent) == 0)
                    {
                        Frontier.Add(Dependent);
                    }
                }
            }
        }

        if (Result.Num() != Enabled.Num())
        {
            // On a cycle, the leftovers keep the order they came in.
            THashSet<FPlugin*> Emitted;
            Emitted.Reserve(Result.Num());
            for (FPlugin* Q : Result) Emitted.Add(Q);

            FString Names;
            for (FPlugin* P : Enabled)
            {
                if (!Emitted.Contains(P))
                {
                    if (!Names.IsEmpty()) Names += ", ";
                    Names.Append(P->GetName().GetData(), P->GetName().Len());
                    Result.Add(P);
                }
            }
            LOG_WARN("[PluginManager] Dependency cycle detected involving: {}, loading them in discovery order; resolve the cycle to silence this.",
                Names);
        }
        return Result;
    }

    void FPluginManager::MountPlugin(FPlugin& Plugin)
    {
        if (Plugin.IsMounted())
        {
            return;
        }

        // A plugin of native code alone has nothing to browse, so it stays out of the mounts and the content browser.
        const FString Directory(Plugin.GetDirectory());
        constexpr FStringView BrowsableFolders[] = { MountRoots::kContent, MountRoots::kScripts, MountRoots::kShaders };
        const bool bHasFolders = Algo::AnyOf(BrowsableFolders, [&Directory](FStringView Folder) { return Filesystem::IsDirectory(Directory + "/" + FString(Folder)); });

        FString Alias = Plugin.GetMountAlias();
        const bool bAliasTaken = VFS::DoesAliasExists(FName(Alias));
        if (!bHasFolders)
        {
            // A package carries the plugin's folders in a pak that is already mounted at the alias.
            Plugin.SetMounted(bAliasTaken && Paths::IsPackagedGame());
            return;
        }
        if (bAliasTaken)
        {
            LOG_WARN("[PluginManager] VFS alias '{}' already exists; refusing to remount for plugin '{}'",
                Alias, Plugin.GetName());
            return;
        }

        VFS::Mount<VFS::FNativeFileSystem>(FFixedString(*Alias), Directory);
        Plugin.SetMounted(true);

        LOG_INFO("[PluginManager] Mounted plugin {} -> {}", Alias, Directory);
    }

    bool FPluginManager::LoadPluginModule(FPlugin& Plugin, const FPluginModuleDescriptor& Module)
    {
        // Skip if already loaded (different phase pass, restart, etc.).
        const bool bAlreadyLoaded = Algo::AnyOf(Plugin.GetLoadedModules(),
            [&Module](const FLoadedPluginModule& Existing)
            {
                return Existing.Descriptor.Name == Module.Name && Existing.bStartupCalled;
            });

        if (bAlreadyLoaded)
        {
            return true;
        }

        // A monolithic build has no DLL on disk, and the static factory resolves by bare name.
        const FName BareName(Module.Name);
        if (FModuleManager::Get().HasStaticFactory(BareName))
        {
            IModuleInterface* StaticIface = FModuleManager::Get().LoadModule(Module.Name);
            if (!StaticIface)
            {
                ReportLoadFailure(Plugin.GetName(), Format("its module {} did not start", Module.Name));
                return false;
            }

            FLoadedPluginModule Loaded;
            Loaded.Descriptor      = Module;
            Loaded.ModuleInterface = StaticIface;
            Loaded.bStartupCalled  = true;
            Plugin.GetLoadedModules().Emplace(Move(Loaded));

            // A boot milestone worth seeing in Shipping, so a plugin failing to load stays debuggable.
            LOG_DISPLAY("[PluginManager] Linked plugin '{}' static module '{}' (phase {})",
                Plugin.GetName(), Module.Name, LexToString(Module.LoadingPhase));
            return true;
        }

        FString DLLPath = Plugin.ResolveModuleBinaryPath(Module.Name);
        if (!Paths::Exists(DLLPath))
        {
            ReportLoadFailure(Plugin.GetName(), Format("its module {} has not been built, since {} does not exist", Module.Name, DLLPath));
            return false;
        }

        IModuleInterface* Interface = FModuleManager::Get().LoadModule(DLLPath);
        if (!Interface)
        {
            ReportLoadFailure(Plugin.GetName(), Format("its module {} could not be loaded, since {}", Module.Name, FModuleManager::Get().GetLastLoadError()));
            return false;
        }

        FLoadedPluginModule Loaded;
        Loaded.Descriptor      = Module;
        Loaded.ModuleInterface = Interface;
        Loaded.bStartupCalled  = true; // FModuleManager called StartupModule
        Plugin.GetLoadedModules().Emplace(Move(Loaded));

        // LOG_DISPLAY (not INFO) so this boot milestone survives Shipping.
        LOG_DISPLAY("[PluginManager] Loaded plugin '{}' module '{}' (phase {})",
            Plugin.GetName(), Module.Name, LexToString(Module.LoadingPhase));
        return true;
    }

    void FPluginManager::LoadModulesForPhase(EPluginLoadingPhase Phase)
    {
        PhaseFired[(int32)Phase] = true;

        if (bLoadOrderDirty)
        {
            CachedLoadOrder = BuildLoadOrder();
            bLoadOrderDirty = false;
        }

        // The VFS is not up at the earliest phase, and those modules see no content by contract.
        for (FPlugin* Plugin : CachedLoadOrder)
        {
            if (Phase != EPluginLoadingPhase::Earliest)
            {
                MountPlugin(*Plugin);
            }

            for (const FPluginModuleDescriptor& Module : Plugin->GetDescriptor().Modules)
            {
                // A plugin discovered after its module's phase fired catches up here, but only once.
                const bool bLate = Module.LoadingPhase != Phase && PhaseFired[(int32)Module.LoadingPhase];
                if (Module.LoadingPhase != Phase && !bLate)     continue;
                if (!IsModuleApplicable(Module))                continue;
                if (bLate && !AttemptedModules.TryAdd(FName(Module.Name)))
                {
                    continue;
                }
                AttemptedModules.Emplace(Module.Name);
                const bool bLoaded = Algo::AnyOf(Plugin->GetLoadedModules(),
                    [&Module](const FLoadedPluginModule& Existing) { return Existing.Descriptor.Name == Module.Name && Existing.bStartupCalled; });
                if (bLate && !bLoaded)
                {
                    LOG_INFO("[PluginManager] Plugin '{}' module '{}' asked for phase {}, which had already run; loading it at {}.",
                        Plugin->GetName(), Module.Name, LexToString(Module.LoadingPhase), LexToString(Phase));
                }
                LoadPluginModule(*Plugin, Module);
            }
        }
    }

    void FPluginManager::ForgetLoadedModules()
    {
        for (const TUniquePtr<FPlugin>& Plugin : OwnedPlugins)
        {
            Plugin->GetLoadedModules().Reset();
        }
        CachedLoadOrder.Reset();
        bLoadOrderDirty = true;
    }

    void FPluginManager::ReportLoadFailure(FStringView Plugin, FString Reason)
    {
        // The order is worked out again once the project's plugins are known, which finds the same failures.
        if (Algo::AnyOf(LoadFailures, [&](const FPluginLoadFailure& Known) { return Known.Plugin == Plugin && Known.Reason == Reason; }))
        {
            return;
        }
        LOG_ERROR("[PluginManager] Plugin '{}' is not fully loaded: {}.", Plugin, Reason);
        LoadFailures.Add(FPluginLoadFailure{ FString(Plugin), Move(Reason) });
    }

    TVector<FPluginLoadFailure> FPluginManager::TakeLoadFailures()
    {
        TVector<FPluginLoadFailure> Taken = Move(LoadFailures);
        LoadFailures.Reset();
        return Taken;
    }

    FPlugin* FPluginManager::FindPlugin(FStringView Name)
    {
        auto It = PluginLookup.Find(FName(Name));
        return It == nullptr ? nullptr : (*It);
    }

    const FPlugin* FPluginManager::FindPlugin(FStringView Name) const
    {
        auto It = PluginLookup.Find(FName(Name));
        return It == nullptr ? nullptr : (*It);
    }

    TVector<FPlugin*> FPluginManager::GetEnabledPlugins()
    {
        TVector<FPlugin*> Result;
        Result.Reserve(OwnedPlugins.Num());
        for (auto& Owned : OwnedPlugins)
        {
            if (Owned->IsEnabled())
            {
                Result.Add(Owned.get());
            }
        }
        return Result;
    }

    TVector<const FPlugin*> FPluginManager::GetAllPlugins() const
    {
        TVector<const FPlugin*> Result;
        Result.Reserve(OwnedPlugins.Num());
        for (const auto& Owned : OwnedPlugins)
        {
            Result.Add(Owned.get());
        }
        return Result;
    }
}
