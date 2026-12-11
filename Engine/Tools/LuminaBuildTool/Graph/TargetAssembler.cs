using LuminaBuildTool.ProjectFiles;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Graph;

/// <summary>Resolves a target name into a build graph, with rules, sources, dependencies, settings, outputs.</summary>
public sealed class TargetAssembler
{
    private readonly RulesAssembly Assembly;

    private readonly BuildDirectories Directories;

    private readonly IBuildPlatform PlatformSupport;

    private readonly Dictionary<string, BuildModule> ModulesByName = new(StringComparer.OrdinalIgnoreCase);

    private readonly Dictionary<string, PublicExports> ExportCache = new(StringComparer.OrdinalIgnoreCase);

    private TargetInfo Info = null!;

    private TargetRules TargetRules = null!;

    public TargetAssembler(RulesAssembly Assembly, BuildDirectories Directories, IBuildPlatform PlatformSupport)
    {
        this.Assembly = Assembly;
        this.Directories = Directories;
        this.PlatformSupport = PlatformSupport;
    }

    public BuildTarget Assemble(string TargetName, TargetInfo TargetInfo)
    {
        Info = TargetInfo;
        TargetRules = Assembly.CreateTargetRules(TargetName, Info);

        // The first pass reads what the target decided, fed back into a second TargetInfo so rules see settled values.
        BuildConfiguration EffectiveConfiguration = TargetRules.ConfigurationOverride ?? Info.Configuration;

        if (EffectiveConfiguration != Info.Configuration)
        {
            Log.Verbose(
                "Target '{0}' pins configuration {1} in place of {2}",
                TargetName,
                EffectiveConfiguration,
                Info.Configuration);
        }

        Info = new TargetInfo(
            TargetName,
            TargetRules.Type,
            TargetInfo.Platform,
            EffectiveConfiguration,
            TargetInfo.Directories,
            TargetInfo.Options,
            TargetRules.bMonolithic);

        TargetRules = Assembly.CreateTargetRules(TargetName, Info);

        // Read after construction, so a Target.cs body can override what its base class chose.
        if (Info.Options.Pgo is PgoMode Requested)
        {
            TargetRules.Pgo = Requested;
        }

        TargetRules.GlobalDefinitions.Add(
            TargetRules.ForceInlineHint == ForceInlineHintPolicy.Hint
                ? "LUMINA_FORCEINLINE_HINTS_FORCED=0"
                : "LUMINA_FORCEINLINE_HINTS_FORCED=1");

        TargetRules.GlobalDefinitions.Add(
            TargetRules.Pgo == PgoMode.Off ? "LUMINA_WITH_PGO=0" : "LUMINA_WITH_PGO=1");

        // Computed once so every module in the target lands on the same answer.
        SharedEngineEnvironmentKey = new Lazy<string>(ComputeSharedEngineEnvironmentKey);

        BuildTarget Target = new(TargetRules, Info, Directories);
        Target.RulesFiles.Add(TargetRules.RulesFile);

        ResolvePlugins(Target);

        if (!TargetRules.bHostsReflectionGenerators)
        {
            CollectReflectionGenerators(Target);
        }

        foreach (string ModuleName in EnumerateSeedModules(Target))
        {
            ResolveModule(ModuleName, new List<string>());
        }

        LinkArchivesIntoExecutables();

        Target.LaunchModule = ModulesByName.TryGetValue(TargetRules.LaunchModuleName, out BuildModule? Launch) ? Launch : null;

        if (Target.LaunchModule is null && TargetRules.Type != TargetType.Program)
        {
            Log.Verbose("Target '{0}' has no launch module named '{1}'", TargetName, TargetRules.LaunchModuleName);
        }

        Target.Modules.AddRange(TopologicallySort(ModulesByName.Values));

        // Before any environment is built, since a layering violation makes them meaningless and clouds the error.
        ModuleLayerCheck.Verify(Target);

        foreach (BuildModule Module in Target.Modules)
        {
            Target.RulesFiles.Add(Module.Rules.RulesFile);
            AssignOutputPaths(Target, Module);
        }

        foreach (BuildModule Module in Target.Modules)
        {
            BuildCompileEnvironment(Target, Module);
            BuildLinkEnvironment(Target, Module);
        }

        CollectRuntimeDependencies(Target);

        Log.Verbose("Target '{0}' resolved to {1} modules", TargetName, Target.Modules.Count);

        return Target;
    }

    // Plugin selection.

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

    // Leaves out exactly what the engine's loader refuses: a missing or too-old required dependency, cascading to dependents.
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

    // Otherwise a plugin or game archive is missing from the image, and its DLL loads a second copy of the runtime.
    private void LinkArchivesIntoExecutables()
    {
        if (!TargetRules.bMonolithic)
        {
            return;
        }

        List<BuildModule> Archives = ModulesByName.Values.Where(M => M.bRequiresWholeArchive).ToList();

        foreach (BuildModule Executable in ModulesByName.Values.Where(M => M.BinaryType.IsExecutable()).ToList())
        {
            HashSet<BuildModule> Linked = Executable.EnumerateDependencyClosure().ToHashSet();

            foreach (BuildModule Archive in Archives)
            {
                if (!Linked.Contains(Archive))
                {
                    Executable.PrivateDependencies.Add(Archive);
                }
            }
        }
    }

    // Module resolution.

    private BuildModule ResolveModule(string ModuleName, List<string> ResolutionStack)
    {
        if (ModulesByName.TryGetValue(ModuleName, out BuildModule? Existing))
        {
            return Existing;
        }

        int CycleAt = ResolutionStack.FindIndex(N => string.Equals(N, ModuleName, StringComparison.OrdinalIgnoreCase));

        if (CycleAt >= 0)
        {
            throw new BuildException(
                "Circular module dependency: " + string.Join(" -> ", ResolutionStack.Skip(CycleAt).Append(ModuleName)));
        }

        ModuleRules Rules = Assembly.CreateModuleRules(ModuleName, Info);

        if (!Rules.HostType.IsAvailableIn(Info.Type) || Rules.ExcludedTargetTypes.Contains(Info.Type))
        {
            throw new BuildException(
                $"Module '{ModuleName}' is not available in a {Info.Type} target "
                + $"(host type {Rules.HostType}). Guard the dependency with a Target.Type check in the referencing Build.cs."
                + (ResolutionStack.Count > 0 ? $" Referenced from: {string.Join(" -> ", ResolutionStack)}" : string.Empty));
        }

        // The Reflector loads a Reflection module as a library linking the generator API its launch module exports.
        if (Rules.HostType == ModuleHostType.Reflection)
        {
            Rules.BinaryType = ModuleBinaryType.SharedLibrary;
            Rules.bEnableReflection = false;
            Rules.PrivateDependencyModuleNames.Add(TargetRules.LaunchModuleName);
        }

        // Resolved before scanning, since being its own loadable image decides which sources compile.
        ModuleBinaryType EffectiveBinaryType = ResolveEffectiveBinaryType(Rules.BinaryType);

        ModuleSourceSet Sources = SourceFileScanner.Scan(Rules, EffectiveBinaryType.IsLoadableImage());

        BuildModule Module = new(Rules, Sources)
        {
            BinaryType = EffectiveBinaryType,

            // Module registration runs from static constructors nothing references, so a folded module must be linked whole.
            bRequiresWholeArchive = EffectiveBinaryType != Rules.BinaryType,
        };

        // Register before recursing so a diamond resolves to one instance.
        ModulesByName[ModuleName] = Module;

        ResolutionStack.Add(ModuleName);

        foreach (string DependencyName in Rules.PublicDependencyModuleNames)
        {
            Module.PublicDependencies.Add(ResolveModule(DependencyName, ResolutionStack));
        }

        foreach (string DependencyName in Rules.PrivateDependencyModuleNames)
        {
            Module.PrivateDependencies.Add(ResolveModule(DependencyName, ResolutionStack));
        }

        foreach (string DependencyName in Rules.BuildOrderDependencyModuleNames)
        {
            Module.BuildOrderDependencies.Add(ResolveModule(DependencyName, ResolutionStack));
        }

        ResolutionStack.RemoveAt(ResolutionStack.Count - 1);

        return Module;
    }

    private static List<BuildModule> TopologicallySort(IEnumerable<BuildModule> Modules)
    {
        List<BuildModule> Ordered = new();
        HashSet<BuildModule> Visited = new();
        HashSet<BuildModule> InProgress = new();

        void Visit(BuildModule Module)
        {
            if (Visited.Contains(Module))
            {
                return;
            }

            if (!InProgress.Add(Module))
            {
                throw new BuildException($"Circular module dependency involving '{Module.Name}'.");
            }

            foreach (BuildModule Dependency in Module.AllOrderedDependencies)
            {
                Visit(Dependency);
            }

            InProgress.Remove(Module);
            Visited.Add(Module);
            Ordered.Add(Module);
        }

        foreach (BuildModule Module in Modules.OrderBy(M => M.Name, StringComparer.OrdinalIgnoreCase))
        {
            Visit(Module);
        }

        return Ordered;
    }

    // Output layout.

    /// <summary>A monolithic target turns every shared library into an archive the executable absorbs.</summary>
    private ModuleBinaryType ResolveEffectiveBinaryType(ModuleBinaryType Declared)
    {
        return TargetRules.bMonolithic && Declared == ModuleBinaryType.SharedLibrary
            ? ModuleBinaryType.StaticLibrary
            : Declared;
    }

    /// <summary>Directory segment separating one target's intermediates from another's.</summary>
    private string ResolveIntermediateKey(BuildModule Module)
    {
        return Directories.IsEngineOwned(Module.Rules.ModuleDirectory)
            ? "Engine-" + SharedEngineEnvironmentKey.Value
            : Info.Name;
    }

    private Lazy<string> SharedEngineEnvironmentKey = null!;

    /// <summary>Hash of everything a target contributes to how an engine module compiles.</summary>
    private string ComputeSharedEngineEnvironmentKey()
    {
        List<string> Inputs = new()
        {
            TargetRules.CppStandard,
            TargetRules.VectorExtensions,
            TargetRules.bEnableExceptions.ToString(),
            TargetRules.bEnableRtti.ToString(),
            TargetRules.bUseDynamicCrt.ToString(),
            TargetRules.bUseDebugCrt.ToString(),
            TargetRules.bDebugSymbols.ToString(),
            TargetRules.bMonolithic.ToString(),
            TargetRules.bWarningsAsErrors.ToString(),
            TargetRules.WarningLevel.ToString(),
            TargetRules.bLinkTimeCodeGeneration.ToString(),
            TargetRules.Pgo.ToString(),
            TargetRules.ForceInlineHint.ToString(),
            TargetRules.bHotPatchable.ToString(),
            TargetRules.bUseUnityBuild.ToString(),
            TargetRules.UnityBuildBytesPerFile.ToString(),
            TargetRules.MinFilesForUnityBuild.ToString(),
            TargetRules.bAdaptiveUnityBuild.ToString(),
            TargetRules.AdaptiveUnityMaxFiles.ToString(),
        };

        // Order matters for the hash but not the build, so these are sorted and a differently ordered set still shares.
        Inputs.AddRange(TargetRules.GlobalDefinitions.OrderBy(D => D, StringComparer.Ordinal));
        Inputs.Add("|");
        Inputs.AddRange(TargetRules.GlobalCompilerOptions.OrderBy(O => O, StringComparer.Ordinal));
        Inputs.Add("|");
        Inputs.AddRange(TargetRules.GlobalDisabledWarnings.OrderBy(W => W, StringComparer.Ordinal));
        Inputs.Add("|");
        Inputs.AddRange(TargetRules.GlobalFatalWarnings.OrderBy(W => W, StringComparer.Ordinal));
        Inputs.Add("|");
        Inputs.AddRange(TargetRules.Warnings.Entries.Select(Pair => $"{Pair.Key}={Pair.Value}"));

        return ContentHash.OfString(string.Join('\n', Inputs))[..12];
    }

    private void AssignOutputPaths(BuildTarget Target, BuildModule Module)
    {
        // Engine modules keep intermediates in the engine tree, so a project shares them rather than duplicating.
        string OutputRoot = Directories.GetOutputRootFor(Module.Rules.ModuleDirectory);
        string TargetKey = ResolveIntermediateKey(Module);

        Module.IntermediateDirectory = Path.Combine(
            OutputRoot,
            "Intermediates",
            "Obj",
            Info.PlatformName,
            TargetKey,
            $"{Info.Type}-{Info.Configuration}",
            Module.Name);

        Module.GeneratedCodeDirectory = Path.Combine(
            OutputRoot,
            "Intermediates",
            "Reflection",
            Info.PlatformName,
            TargetKey,
            $"{Info.Type}-{Info.Configuration}",
            Module.Name);

        if (Module.Rules.bEnableReflection)
        {
            // The generator always emits the full shard set, stubbing empty ones, so compile inputs precede the run.
            foreach (string Shard in ReflectionStep.EnumerateUnityShardPaths(Module.GeneratedCodeDirectory))
            {
                Module.GeneratedSourceFiles.Add(FileItem.Get(Shard));
            }

            // A plugin's bindings belong to its own script assembly, not to LuminaSharp.
            if (Module.bIsPlugin && Module.Rules.CSharpBindingsDirectory.Length == 0)
            {
                PluginDescriptor? Plugin = Target.EnabledPlugins
                    .FirstOrDefault(P => string.Equals(P.Name, Module.Rules.PluginName, StringComparison.OrdinalIgnoreCase));

                if (Plugin is not null)
                {
                    // Every script of an EditorOnly plugin is already editor code, so only a mixed plugin needs the split.
                    Module.Rules.CSharpBindingsDirectory = ScriptProjectGenerator.BindingsDirectory(
                        Path.Combine(Plugin.RootDirectory, "Scripts"),
                        Module.Rules.HostType == ModuleHostType.Editor && !Plugin.EditorOnly);
                }
            }

            // LuminaSharp compiles only the engine tree's bindings, so a project module's travel with its scripts.
            if (!Directories.IsEngineOwned(Module.Rules.ModuleDirectory))
            {
                if (Module.Rules.CSharpBindingsDirectory.Length == 0)
                {
                    Module.Rules.CSharpBindingsDirectory = ScriptProjectGenerator.BindingsDirectory(
                        Path.Combine(Directories.ProjectRoot!, "Game", "Scripts"), Module.Rules.HostType == ModuleHostType.Editor);
                }

                Module.Rules.bRouteCSharpTypeBindings = true;
            }
        }

        // What the toolchain compiles before any unity merge, which UnityBuildStep rewrites on the build path.
        Module.CppCompileInputs.AddRange(Module.Sources.CppFiles);
        Module.CppCompileInputs.AddRange(Module.GeneratedSourceFiles);

        string Suffix = TargetRules.OutputSuffix;

        switch (Module.BinaryType)
        {
            case ModuleBinaryType.HeaderOnly:
                Module.OutputDirectory = string.Empty;
                Module.OutputFile = string.Empty;
                break;

            case ModuleBinaryType.StaticLibrary:
                // Static libraries stay in the intermediate tree keyed like this module's objects, not per target.
                Module.OutputDirectory = Path.Combine(
                    OutputRoot,
                    "Intermediates",
                    "Obj",
                    Info.PlatformName,
                    TargetKey,
                    $"{Info.Type}-{Info.Configuration}",
                    "Lib");
                Module.OutputFile = Path.Combine(
                    Module.OutputDirectory,
                    PlatformSupport.StaticLibraryPrefix + Module.Name + Suffix + PlatformSupport.StaticLibraryExtension);
                break;

            case ModuleBinaryType.SharedLibrary:
                Module.OutputFile = Module.Rules.HostType == ModuleHostType.Reflection
                    ? GetReflectionLibraryPath(Module.Rules)
                    : Path.Combine(
                        ResolveBinariesDirectory(Target, Module),
                        PlatformSupport.SharedLibraryPrefix + Module.Name + Suffix + PlatformSupport.SharedLibraryExtension);
                Module.OutputDirectory = Path.GetDirectoryName(Module.OutputFile)!;
                break;

            case ModuleBinaryType.ConsoleApplication:
            case ModuleBinaryType.WindowedApplication:
                Module.OutputDirectory = ResolveBinariesDirectory(Target, Module);
                Module.OutputFile = Path.Combine(
                    Module.OutputDirectory,
                    Module.Name + Suffix + PlatformSupport.ExecutableExtension);
                break;
        }

        // An executable gets one too, which holds whatever it exports, as the Reflector does its generator API.
        if (Module.BinaryType.IsLoadableImage() && PlatformSupport.ImportLibraryExtension is not null)
        {
            Module.ImportLibraryFile = Path.Combine(
                Module.IntermediateDirectory,
                Module.Name + Suffix + PlatformSupport.ImportLibraryExtension);
        }
    }

    /// <summary>Plugin binaries live under the plugin's own Binaries directory, where the loader looks.</summary>
    private string ResolveBinariesDirectory(BuildTarget Target, BuildModule Module)
    {
        // A project that links the engine application into its own executable keeps that executable beside the project.
        if (Module.BinaryType.IsExecutable() && Directories.ProjectRoot is not null)
        {
            return Target.BinariesDirectory;
        }

        if (!Module.bIsPlugin)
        {
            // Engine binaries stay beside the engine, project binaries beside the project.
            string OutputRoot = Directories.GetOutputRootFor(Module.Rules.ModuleDirectory);

            return OutputRoot == Directories.OutputRoot
                ? Target.BinariesDirectory
                : Path.Combine(OutputRoot, "Binaries", Info.PlatformName);
        }

        PluginDescriptor? Plugin = Target.EnabledPlugins
            .FirstOrDefault(P => string.Equals(P.Name, Module.Rules.PluginName, StringComparison.OrdinalIgnoreCase));

        if (Plugin is not null)
        {
            return Path.Combine(Plugin.BinariesDirectory, Info.PlatformName);
        }

        // A suite links plugin modules without enabling the plugin, and a copy beside the editor would shadow the real one.
        string? PluginRoot = FindPluginRoot(Module.Rules.ModuleDirectory);
        return PluginRoot is null
            ? Target.BinariesDirectory
            : Path.Combine(PluginRoot, "Binaries", Info.PlatformName);
    }

    private static string? FindPluginRoot(string ModuleDirectory)
    {
        for (DirectoryInfo? Directory = new(ModuleDirectory); Directory is not null; Directory = Directory.Parent)
        {
            if (Directory.EnumerateFiles("*.lplugin").Any())
            {
                return Directory.FullName;
            }
        }
        return null;
    }

    // Environment propagation.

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

        // A reflected module that is not a shared library still gets <NAME>_API in its generated code,
        // with nothing to export; a test suite with reflection enabled is the case that needs this.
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
    private static void CollectRuntimeDependencies(BuildTarget Target)
    {
        HashSet<string> Seen = new(StringComparer.OrdinalIgnoreCase);

        foreach (BuildModule Module in Target.Modules)
        {
            foreach (RuntimeDependency Dependency in Module.Rules.RuntimeDependencies)
            {
                if (Seen.Add(Dependency.SourcePath))
                {
                    Target.RuntimeDependencies.Add(Dependency);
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
