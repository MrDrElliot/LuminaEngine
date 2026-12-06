#pragma once

#include "PluginDescriptor.h"
#include "PluginLoadingPhase.h"
#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    class IModuleInterface;

    // Runtime state for one loaded plugin module; scoped to the plugin for ordered unload.
    struct FLoadedPluginModule
    {
        FPluginModuleDescriptor Descriptor;
        IModuleInterface*       ModuleInterface = nullptr;
        bool                    bStartupCalled  = false;
    };

    // Runtime state for one plugin, with the discovery location that resolves module DLL paths and Content/.
    class RUNTIME_API FPlugin
    {
    public:
        FPlugin(FPluginDescriptor InDescriptor, FString InPluginDirectory, FString InDescriptorPath);

        const FPluginDescriptor& GetDescriptor()    const { return Descriptor; }
        FStringView              GetName()          const { return Descriptor.Name; }
        FStringView              GetDirectory()     const { return PluginDirectory; }
        FStringView              GetDescriptorPath() const { return DescriptorPath; }
        bool                     IsEnginePlugin()   const { return Descriptor.bIsEnginePlugin; }

        bool                     IsEnabled()        const { return bEnabled; }
        void                     SetEnabled(bool b)       { bEnabled = b; }

        bool                     IsMounted()        const { return bMounted; }
        void                     SetMounted(bool b)       { bMounted = b; }

        // Whether the mount holds assets, which a plugin whose descriptor declares no content never does.
        bool                     IsContentMounted() const { return bMounted && Descriptor.bContainsContent; }

        TVector<FLoadedPluginModule>&       GetLoadedModules()       { return LoadedModules; }
        const TVector<FLoadedPluginModule>& GetLoadedModules() const { return LoadedModules; }

        // "/" + Name, mounted on the plugin's own folder, so Content, Scripts and Shaders sit under it as they do under /Game.
        FString GetMountAlias() const;

        // Absolute path to the plugin's content directory ("<dir>/Content").
        FString GetContentDirectory() const;

        // Absolute path to the plugin's C# sources ("<dir>/Scripts").
        FString GetScriptsDirectory() const;

        // Absolute path to where a module's DLL is expected to live.
        FString ResolveModuleBinaryPath(FStringView ModuleName) const;

    private:
        FPluginDescriptor            Descriptor;
        FString                      PluginDirectory;   // absolute, no trailing slash
        FString                      DescriptorPath;    // absolute .lplugin path

        bool                         bEnabled         = true;
        bool                         bMounted         = false;
        TVector<FLoadedPluginModule> LoadedModules;
    };
}
