#pragma once

#include "Plugin.h"
#include "PluginLoadingPhase.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    // Per-project plugin enable/disable from the .lproject "Plugins" array, overriding the descriptor default.
    struct FProjectPluginOverride
    {
        FString Name;
        bool    bEnabled = true;
    };

    // A plugin or one of its modules that the project asked for and did not get.
    struct FPluginLoadFailure
    {
        FString Plugin;
        FString Reason;
    };

    // Every plugin whose dependencies load too, after them, and otherwise in the order given. Reports each one left out.
    RUNTIME_API TVector<FPlugin*> OrderPluginsForLoad(const TVector<FPlugin*>& Plugins, TVector<FPluginLoadFailure>& OutFailures);

    // Discovers .lplugin files, resolves deps, mounts content, and loads module DLLs per declared phase.
    class RUNTIME_API FPluginManager
    {
    public:
        // A synthesized copy ctor would fail on TUniquePtr's deleted copy.
        LE_NO_COPYMOVE(FPluginManager);

        static FPluginManager& Get();

        // Builds the engine-plugin registry from Engine/Plugins/. Idempotent.
        void DiscoverEnginePlugins();

        // Adds project plugins, which may depend on engine plugins. Idempotent for the same project root.
        void DiscoverProjectPlugins(FStringView ProjectDirectory);

        // Applies per-project enable/disable overrides right after DiscoverProjectPlugins.
        void ApplyProjectOverrides(const TVector<FProjectPluginOverride>& Overrides);

        // Bring up every enabled plugin module registered to this phase; already-loaded skip.
        void LoadModulesForPhase(EPluginLoadingPhase Phase);

        // For after the module manager has unloaded everything, which leaves every module pointer held here dangling.
        void ForgetLoadedModules();

        // Hands over what failed since the last call, since plugins start loading before anything can show it.
        TVector<FPluginLoadFailure> TakeLoadFailures();

        FPlugin*               FindPlugin(FStringView Name);
        const FPlugin*         FindPlugin(FStringView Name) const;
        TVector<FPlugin*>      GetEnabledPlugins();
        TVector<const FPlugin*> GetAllPlugins() const;

    private:
        FPluginManager() = default;
        ~FPluginManager() = default;

        // Discover .lplugin files under Root; bIsEngine tags them as engine plugins.
        void DiscoverDirectory(FStringView Root, bool bIsEngine);

        void ReportLoadFailure(FStringView Plugin, FString Reason);

        // Load one plugin module: resolve binary path, FModuleManager, StartupModule, record.
        bool LoadPluginModule(FPlugin& Plugin, const FPluginModuleDescriptor& Module);

        // Skipped for a plugin with no Content, Scripts or Shaders folder.
        void MountPlugin(FPlugin& Plugin);

        // False means skip this module in this build (editor module in non-editor, developer in shipping, or platform mismatch).
        bool IsModuleApplicable(const FPluginModuleDescriptor& Module) const;

        // Plugin-level filter that skips the whole plugin on editor-only or platform mismatch.
        bool IsPluginApplicable(const FPluginDescriptor& Desc) const;

        TVector<FPlugin*> BuildLoadOrder();

    private:
        // The hash map eagerly instantiates the value copy ctor, so the vector owns and the map only looks up.
        TVector<TUniquePtr<FPlugin>> OwnedPlugins;
        THashMap<FName, FPlugin*>    PluginLookup;

        // Cached topological order, invalidated by discovery and overrides.
        TVector<FPlugin*> CachedLoadOrder;
        bool              bLoadOrderDirty = true;

        FString           ProjectDirectory; // last DiscoverProjectPlugins arg

        // Phases LoadModulesForPhase has run, so a module discovered after its own phase still loads.
        bool              PhaseFired[(int32)EPluginLoadingPhase::Count] = {};

        // Modules already tried, so one that failed is not retried at every later phase.
        THashSet<FName>   AttemptedModules;

        TVector<FPluginLoadFailure> LoadFailures;
    };
}
