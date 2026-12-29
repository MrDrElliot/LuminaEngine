using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Graph;

// What each module compiles and links against, its own settings plus what its dependencies export.
public sealed partial class TargetAssembler
{
    /// <summary>Settings a module hands its dependents, including what its public dependencies re-export.</summary>
    private sealed class PublicExports
    {
        public List<string> IncludePaths { get; } = new();

        /// <summary>Include paths originating in a third-party module, kept apart so they can go out as -isystem.</summary>
        public List<string> SystemIncludePaths { get; } = new();

        public List<string> Definitions { get; } = new();

        public List<string> SystemLibraries { get; } = new();

        public List<string> AdditionalLibraries { get; } = new();

        public List<string> DelayLoadDLLs { get; } = new();

        public List<string> LibraryPaths { get; } = new();
    }

    /// <summary>Root of a module's headers, the module directory if flat, its Source subdirectory otherwise.</summary>
    private static string GetSourceRoot(ModuleRules Rules)
    {
        return Rules.ResolveSourceRoot();
    }

    private PublicExports GetPublicExports(BuildModule Module)
    {
        if (ExportCache.TryGetValue(Module.Name, out PublicExports? Cached))
        {
            return Cached;
        }

        PublicExports Exports = new();

        // Insert before recursing so a cycle resolves to the partial set, since the topological sort rejects true cycles.
        ExportCache[Module.Name] = Exports;

        ModuleRules Rules = Module.Rules;

        // A vendored library's headers are not ours to fix, so its exports travel as system paths.
        List<string> OwnIncludePaths = Rules.bIsThirdParty ? Exports.SystemIncludePaths : Exports.IncludePaths;

        foreach (string IncludePath in Rules.PublicIncludePaths)
        {
            OwnIncludePaths.Add(Rules.ModulePath(IncludePath));
        }

        foreach (string IncludePath in Rules.PublicSystemIncludePaths)
        {
            Exports.SystemIncludePaths.Add(Rules.ModulePath(IncludePath));
        }

        // An engine module's source root is public surface; third-party modules declare roots explicitly.
        if (!Rules.bIsThirdParty)
        {
            Exports.IncludePaths.Add(GetSourceRoot(Rules));
        }

        // Plugins also export their containing Source dir, so a dependent can qualify "Plugin/Types.h" when names collide.
        if (Module.bIsPlugin && !Rules.bIsThirdParty)
        {
            string? ContainingDirectory = Path.GetDirectoryName(Rules.ModuleDirectory);

            if (!string.IsNullOrEmpty(ContainingDirectory))
            {
                Exports.IncludePaths.Add(ContainingDirectory);
            }
        }

        if (Rules.bEnableReflection)
        {
            Exports.IncludePaths.Add(Module.GeneratedCodeDirectory);
        }

        Exports.Definitions.AddRange(Rules.PublicDefinitions);
        Exports.SystemLibraries.AddRange(Rules.PublicSystemLibraries);
        Exports.DelayLoadDLLs.AddRange(Rules.PublicDelayLoadDLLs);
        Exports.LibraryPaths.AddRange(Rules.PublicLibraryPaths.Select(Rules.ModulePath));
        Exports.AdditionalLibraries.AddRange(Rules.PublicAdditionalLibraries.Select(Rules.ModulePath));

        foreach (BuildModule Dependency in Module.PublicDependencies)
        {
            PublicExports Inherited = GetPublicExports(Dependency);

            Exports.IncludePaths.AddRange(Inherited.IncludePaths);
            Exports.SystemIncludePaths.AddRange(Inherited.SystemIncludePaths);
            Exports.Definitions.AddRange(Inherited.Definitions);
            Exports.SystemLibraries.AddRange(Inherited.SystemLibraries);
            Exports.DelayLoadDLLs.AddRange(Inherited.DelayLoadDLLs);
            Exports.AdditionalLibraries.AddRange(Inherited.AdditionalLibraries);
            Exports.LibraryPaths.AddRange(Inherited.LibraryPaths);
        }

        return Exports;
    }

    private void BuildCompileEnvironment(BuildTarget Target, BuildModule Module)
    {
        ModuleRules Rules = Module.Rules;

        List<string> IncludePaths = new();
        List<string> SystemIncludePaths = new();
        List<string> Definitions = new();

        foreach (string IncludePath in Rules.PrivateIncludePaths)
        {
            IncludePaths.Add(Rules.ModulePath(IncludePath));
        }

        PublicExports Own = GetPublicExports(Module);
        IncludePaths.AddRange(Own.IncludePaths);
        SystemIncludePaths.AddRange(Own.SystemIncludePaths);
        Definitions.AddRange(Own.Definitions);

        // A module always sees its own source root even when it exports nothing.
        IncludePaths.Add(GetSourceRoot(Rules));

        Definitions.AddRange(Rules.PrivateDefinitions);

        // Direct dependencies contribute their full public closure, public or private edge alike.
        foreach (BuildModule Dependency in Module.AllDependencies)
        {
            PublicExports Inherited = GetPublicExports(Dependency);
            IncludePaths.AddRange(Inherited.IncludePaths);
            SystemIncludePaths.AddRange(Inherited.SystemIncludePaths);
            Definitions.AddRange(Inherited.Definitions);
        }

        Definitions.AddRange(PlatformSupport.GetPlatformDefinitions(Info));
        Definitions.AddRange(TargetRules.GlobalDefinitions);
        Definitions.Add($"WITH_EDITOR={(Info.bWithEditor ? 1 : 0)}");
        Definitions.Add($"WITH_SERVER={(Info.bWithServer ? 1 : 0)}");

        // Read here rather than in the rules so it still matches after a target overrides the suffix.
        Definitions.Add($"LUMINA_BINARY_SUFFIX=\"{TargetRules.OutputSuffix}\"");

        if (Module.BinaryType == ModuleBinaryType.SharedLibrary && !TargetRules.bMonolithic)
        {
            Definitions.Add($"{Module.Name.ToUpperInvariant()}_EXPORTS");
        }

        AddModuleApiDefinitions(Module, Definitions);

        AddUnique(Module.CompileIncludePaths, IncludePaths);

        // A directory already reachable as first-party surface stays a -I path, since -isystem would mute warnings we want.
        HashSet<string> Regular = new(Module.CompileIncludePaths, StringComparer.OrdinalIgnoreCase);
        AddUnique(Module.SystemIncludePaths, SystemIncludePaths.Where(Candidate => !Regular.Contains(Candidate)));

        AddUnique(Module.CompileDefinitions, Definitions);

        // Third-party code does not get the engine's force includes; it has no ModuleAPI.h.
        if (!Rules.bIsThirdParty)
        {
            AddUnique(Module.ForceIncludeFiles, Rules.ForceIncludeFiles);
        }
    }

    /// <summary>Defines &lt;NAME&gt;_API so a marked class is dllexport in its own module and dllimport elsewhere.</summary>
    private void AddModuleApiDefinitions(BuildModule Module, List<string> Definitions)
    {
        foreach (BuildModule Visible in Module.EnumerateDependencyClosure())
        {
            // Only a module producing its own shared library has anything to export, and a monolithic link must vanish them.
            if (Visible.DeclaredBinaryType != ModuleBinaryType.SharedLibrary)
            {
                continue;
            }

            // A vendored library owns its own <NAME>_API; Tracy declares TRACY_API and this would redefine it.
            if (Visible.Rules.bIsThirdParty)
            {
                continue;
            }

            string Macro = Visible.Name.ToUpperInvariant() + "_API";

            Definitions.Add(TargetRules.bMonolithic
                ? $"{Macro}="
                : $"{Macro}={(Visible == Module ? "DLL_EXPORT" : "DLL_IMPORT")}");
        }

        // Generated code names <NAME>_API even in a reflected module with nothing to export, such as a test suite.
        if (Module.DeclaredBinaryType != ModuleBinaryType.SharedLibrary && Module.Rules.bEnableReflection)
        {
            Definitions.Add(Module.Name.ToUpperInvariant() + "_API=");
        }
    }

    /// <summary>Only modules that actually link resolve symbols.</summary>
    private void BuildLinkEnvironment(BuildTarget Target, BuildModule Module)
    {
        if (Module.BinaryType is ModuleBinaryType.HeaderOnly or ModuleBinaryType.StaticLibrary)
        {
            return;
        }

        List<string> Libraries = new();
        List<string> LibraryPaths = new();
        List<string> DelayLoadDLLs = new();

        // Dependency-first order reversed, so dependents precede what they depend on.
        foreach (BuildModule Dependency in Module.EnumerateDependencyClosure().Where(M => M != Module).Reverse())
        {
            string? LinkInput = GetLinkInput(Dependency);

            if (LinkInput is not null)
            {
                Libraries.Add(LinkInput);
            }
        }

        // Prebuilt and system libraries from the whole closure, this module's own included.
        foreach (BuildModule Contributor in Module.EnumerateDependencyClosure())
        {
            PublicExports Exports = GetPublicExports(Contributor);

            Libraries.AddRange(Exports.AdditionalLibraries);
            Libraries.AddRange(Exports.SystemLibraries);
            LibraryPaths.AddRange(Exports.LibraryPaths);
            DelayLoadDLLs.AddRange(Exports.DelayLoadDLLs);
        }

        AddUnique(Module.LinkLibraries, Libraries);
        AddUnique(Module.LinkLibraryPaths, LibraryPaths);
        AddUnique(Module.DelayLoadDLLs, DelayLoadDLLs);
    }

    /// <summary>What a dependent puts on its link line, an import library, archive, or nothing.</summary>
    private static string? GetLinkInput(BuildModule Module)
    {
        return Module.BinaryType switch
        {
            ModuleBinaryType.SharedLibrary => Module.ImportLibraryFile.Length > 0
                ? Module.ImportLibraryFile
                : (Module.OutputFile.Length > 0 ? Module.OutputFile : null),
            ModuleBinaryType.StaticLibrary => Module.OutputFile.Length > 0 ? Module.OutputFile : null,
            _ => Module.ImportLibraryFile.Length > 0 ? Module.ImportLibraryFile : null,
        };
    }

    /// <summary>Unions every module's runtime dependencies onto the target.</summary>
    private void CollectRuntimeDependencies(BuildTarget Target)
    {
        HashSet<string> Seen = new(StringComparer.OrdinalIgnoreCase);

        foreach (BuildModule Module in Target.Modules)
        {
            string StageDirectory = GetSharedBinariesDirectory(Target, Module.Rules.ModuleDirectory);

            foreach (RuntimeDependency Dependency in Module.Rules.RuntimeDependencies)
            {
                string StagedPath = Path.Combine(StageDirectory, Path.GetFileName(Dependency.SourcePath));

                if (Seen.Add(StagedPath))
                {
                    Target.RuntimeDependencies.Add(new StagedRuntimeDependency(Dependency, StagedPath));
                }
            }
        }
    }

    private static void AddUnique(List<string> Destination, IEnumerable<string> Values)
    {
        HashSet<string> Seen = new(Destination, StringComparer.OrdinalIgnoreCase);

        foreach (string Value in Values)
        {
            if (!string.IsNullOrEmpty(Value) && Seen.Add(Value))
            {
                Destination.Add(Value);
            }
        }
    }
}
