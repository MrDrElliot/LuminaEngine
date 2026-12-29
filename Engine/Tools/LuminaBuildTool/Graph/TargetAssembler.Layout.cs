using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Platform;
using LuminaBuildTool.ProjectFiles;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Graph;

// Where everything a target builds is written.
public sealed partial class TargetAssembler
{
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

    // Engine binaries stay beside the engine and project binaries beside the project, except in one image that carries both.
    private string GetSharedBinariesDirectory(BuildTarget Target, string ModuleDirectory)
    {
        string OutputRoot = Directories.GetOutputRootFor(ModuleDirectory);

        return TargetRules.bMonolithic || OutputRoot == Directories.OutputRoot
            ? Target.BinariesDirectory
            : Path.Combine(OutputRoot, "Binaries", Info.PlatformName);
    }

    /// <summary>Plugin binaries live under the plugin's own Binaries directory, where the loader looks.</summary>
    private string ResolveBinariesDirectory(BuildTarget Target, BuildModule Module)
    {
        if (!Module.bIsPlugin || TargetRules.bMonolithic)
        {
            return GetSharedBinariesDirectory(Target, Module.Rules.ModuleDirectory);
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
}
