using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Graph;

// Which plugins and modules a target starts from.
public sealed partial class TargetAssembler
{
    private void ResolvePlugins(BuildTarget Target)
    {
        // Standalone tools do not host engine plugins, except the Reflector's target, which builds their Reflection modules.
        bool bHostsGenerators = TargetRules.bHostsReflectionGenerators;
        if (TargetRules.Type == TargetType.Program && !bHostsGenerators)
        {
            return;
        }

        foreach (PluginDescriptor Plugin in Assembly.Plugins)
        {
            if (TargetRules.DisabledPlugins.Contains(Plugin.Name, StringComparer.OrdinalIgnoreCase))
            {
                continue;
            }

            // The engine's own build reuses a project-scanned rules assembly, whose plugins would generate here.
            if (Directories.ProjectRoot is null && !PathUtils.IsUnder(Plugin.RootDirectory, Directories.EngineRoot))
            {
                continue;
            }

            // An explicit ask outranks the descriptor, which is what makes an opt-in plugin buildable.
            bool? Override = Info.Options.GetPluginOverride(Plugin.Name);

            // The Reflector cannot see which target will load a generator, so it builds every one nothing turned off by name.
            bool bEnabled = Override
                ?? (bHostsGenerators
                    || Plugin.EnabledByDefault
                    || TargetRules.EnabledPlugins.Contains(Plugin.Name, StringComparer.OrdinalIgnoreCase));

            if (!bEnabled)
            {
                if (Override is false)
                {
                    Log.Verbose("Plugin '{0}' was turned off by name", Plugin.Name);
                }

                continue;
            }

            if (Override is true && !Plugin.EnabledByDefault)
            {
                Log.Verbose("Plugin '{0}' is opt in and was turned on by name", Plugin.Name);
            }

            // Only a plugin someone named goes on to fail its build, where the error says how to install what is missing.
            bool bNamed = Override is true || TargetRules.EnabledPlugins.Contains(Plugin.Name, StringComparer.OrdinalIgnoreCase);
            string? Missing = bNamed ? null : Plugin.FindMissingRequiredFile();
            if (Missing is not null)
            {
                Log.Warning("Skipping plugin '{0}', since {1} is missing", Plugin.Name, Missing);
                continue;
            }

            if (!Plugin.SupportsPlatform(Info.Platform))
            {
                Log.Verbose("Plugin '{0}' does not support {1}", Plugin.Name, Info.PlatformName);
                continue;
            }

            if (Plugin.EditorOnly && Info.Type != TargetType.Editor && !bHostsGenerators)
            {
                Log.Verbose("Plugin '{0}' is editor only, skipping for {1} target", Plugin.Name, Info.Type);
                continue;
            }

            Target.EnabledPlugins.Add(Plugin);
        }

        PruneUnsatisfiedPlugins(Target);
    }

    // Leaves out exactly what the engine's loader refuses, which is a plugin missing a recent enough dependency and everything that needs it.
    private static void PruneUnsatisfiedPlugins(BuildTarget Target)
    {
        for (bool bChanged = true; bChanged;)
        {
            bChanged = false;
            foreach (PluginDescriptor Plugin in Target.EnabledPlugins.ToList())
            {
                foreach (PluginDependency Dependency in Plugin.Dependencies.Where(Dependency => !Dependency.Optional))
                {
                    PluginDescriptor? Found = Target.EnabledPlugins.FirstOrDefault(
                        Candidate => string.Equals(Candidate.Name, Dependency.Name, StringComparison.OrdinalIgnoreCase));

                    string? Reason = Found is null ? "is missing, disabled or not built for this target"
                        : Found.Version < Dependency.Version ? $"is version {Found.Version}, below the {Dependency.Version} it needs"
                        : null;

                    if (Reason is not null)
                    {
                        Log.Warning("Plugin '{0}' requires '{1}', which {2}; skipping it", Plugin.Name, Dependency.Name, Reason);
                        Target.EnabledPlugins.Remove(Plugin);
                        bChanged = true;
                        break;
                    }
                }
            }
        }
    }

    private IEnumerable<string> EnumerateSeedModules(BuildTarget Target)
    {
        if (!string.IsNullOrEmpty(TargetRules.LaunchModuleName) && Assembly.HasModule(TargetRules.LaunchModuleName))
        {
            yield return TargetRules.LaunchModuleName;
        }

        foreach (string Extra in TargetRules.ExtraModuleNames)
        {
            yield return Extra;
        }

        foreach (PluginDescriptor Plugin in Target.EnabledPlugins)
        {
            foreach (PluginModuleEntry Entry in Plugin.Modules)
            {
                if (!Assembly.HasModule(Entry.Name))
                {
                    throw new BuildException(
                        $"Plugin '{Plugin.Name}' declares module '{Entry.Name}' in its .lplugin, "
                        + $"but no {Entry.Name}.Build.cs was found under '{Plugin.RootDirectory}'.");
                }

                if (IsSeeded(Entry))
                {
                    yield return Entry.Name;
                }
            }
        }

        foreach (PluginModuleEntry Entry in EnumerateProjectModules().Where(IsSeeded))
        {
            yield return Entry.Name;
        }
    }

    // The Reflector's target builds only Reflection modules, which no other target builds.
    private bool IsSeeded(PluginModuleEntry Entry)
    {
        ModuleHostType Host = Entry.GetHostType();
        bool bWanted = Host == ModuleHostType.Reflection
            ? TargetRules.bHostsReflectionGenerators
            : !TargetRules.bHostsReflectionGenerators && Host.IsAvailableIn(Info.Type);

        return bWanted && Entry.SupportsPlatform(Info.Platform);
    }

    // An engine build inside a project session must not pick up the project's modules.
    private IEnumerable<PluginModuleEntry> EnumerateProjectModules()
    {
        return Directories.ProjectRoot is null ? Enumerable.Empty<PluginModuleEntry>() : Info.Options.ProjectModules;
    }

    private void CollectReflectionGenerators(BuildTarget Target)
    {
        IEnumerable<PluginModuleEntry> Entries = Target.EnabledPlugins.SelectMany(Plugin => Plugin.Modules).Concat(EnumerateProjectModules());

        foreach (PluginModuleEntry Entry in Entries.Where(Entry => Entry.GetHostType() == ModuleHostType.Reflection && Entry.SupportsPlatform(Info.Platform)))
        {
            ModuleRules Rules = Assembly.CreateModuleRules(Entry.Name, Info);
            Target.ReflectionGenerators.Add(new ReflectionGenerator(GetReflectionLibraryPath(Rules), Rules));
        }
    }

    // The same from the Reflector's target that builds the library and from every target whose reflection step loads it.
    private string GetReflectionLibraryPath(ModuleRules Rules)
    {
        string Root = FindPluginRoot(Rules.ModuleDirectory) ?? Directories.GetOutputRootFor(Rules.ModuleDirectory);

        return Path.Combine(
            Root,
            "Binaries",
            Info.PlatformName,
            PlatformSupport.SharedLibraryPrefix + Rules.Name + PlatformSupport.SharedLibraryExtension);
    }
}
