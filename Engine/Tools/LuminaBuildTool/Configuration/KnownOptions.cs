using LuminaBuildTool.Core;

namespace LuminaBuildTool.Configuration;

// Every option a mode reads, so a misspelled one stops the command instead of quietly changing nothing.
public static class KnownOptions
{
    public static readonly IReadOnlySet<string> Names = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
    {
        "All", "Baseline", "Benchmark", "Benchmarks", "Build", "BuildOnly", "Checks", "ClangTidy", "Clean", "ClearDerivedData",
        "Configuration", "Data", "Delay", "Description", "DisablePlugin", "Discard", "DryRun", "EditorConfiguration", "EnablePlugin", "Engine",
        "EngineRoot", "Executable", "Filter", "Force", "Frames", "Full", "Gpu", "Help", "IdleExit", "Jobs", "Json", "JsonFile", "KeepGoing",
        "List", "Location", "MaxParallel", "MaxUnity", "Module", "NoAdaptiveUnity", "NoBuild", "NoGame", "NoProjectFileUpdate", "NoUnity",
        "NoZip", "Once", "Output", "OutputDirectory", "Pgo", "PhaseTimings", "Platform", "Project", "RecompileRules",
        "Regenerate", "Repeat", "Save", "Seconds", "Server", "SolutionFormat", "SuiteTimeoutSeconds", "Symbols", "TargetType",
        "Timeline", "Top", "Trace", "Verbose", "WaitForEditor", "Warmup", "WarningsAsErrors", "Yes",
    };

    public static void Check(CommandLine Arguments)
    {
        foreach ((string Name, string Value) in Arguments.Options)
        {
            // A feature switch is named by whichever rule reads it, so only its value tells it from a typing mistake here.
            if (!Names.Contains(Name) && !EnumUtils.TryParseStrict<FeatureMode>(Value, out _))
            {
                throw new BuildException($"There is no option '-{Name}', and '{Value}' is not auto, on or off, so it is no feature switch either. Run without arguments for the options there are.");
            }
        }
    }
}
