using LuminaBuildTool.ProjectFiles;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Graph;

/// <summary>Resolves a target name into a build graph, with rules, sources, dependencies, settings, outputs.</summary>
public sealed partial class TargetAssembler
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

    private BuildModule ResolveModule(string ModuleName, List<string> ResolutionStack)
    {
        // Asked first, since a module is registered before its dependencies resolve and would otherwise end the walk here.
        int CycleAt = ResolutionStack.FindIndex(N => string.Equals(N, ModuleName, StringComparison.OrdinalIgnoreCase));

        if (CycleAt >= 0)
        {
            throw new BuildException(
                "Circular module dependency: " + string.Join(" -> ", ResolutionStack.Skip(CycleAt).Append(ModuleName)));
        }

        if (ModulesByName.TryGetValue(ModuleName, out BuildModule? Existing))
        {
            return Existing;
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

        void Visit(BuildModule Module)
        {
            if (!Visited.Add(Module))
            {
                return;
            }

            foreach (BuildModule Dependency in Module.AllOrderedDependencies)
            {
                Visit(Dependency);
            }

            Ordered.Add(Module);
        }

        foreach (BuildModule Module in Modules.OrderBy(M => M.Name, StringComparer.OrdinalIgnoreCase))
        {
            Visit(Module);
        }

        return Ordered;
    }
}
