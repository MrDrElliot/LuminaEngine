using System.Collections.Concurrent;
using System.Diagnostics;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Execution;
using LuminaBuildTool.Graph;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Toolchain;

namespace LuminaBuildTool.Modes;

// Parses every first-party header alone with its module's flags, so one that leans on the precompiled header fails here and not in a game module.
public static class HeadersMode
{
    private static readonly string[] CheckedExtensions = { ".h", ".hpp" };

    public static async Task<int> RunAsync(CommandLine Arguments, BuildDirectories Directories, CancellationToken Cancellation)
    {
        string? TargetName = Arguments.GetPositional(1);
        if (string.IsNullOrEmpty(TargetName))
        {
            Log.Error("A target name is required. Usage: LuminaBuildTool Headers <Target> [-Module=<name>] [-Jobs=<n>]");
            return 1;
        }

        BuildTarget Target = AnalyzeMode.AssembleTarget(Arguments, Directories, TargetName, out IBuildPlatform PlatformSupport);
        IToolchain Toolchain = PlatformSupport.CreateToolchain(Target.Info);
        string? ModuleFilter = Arguments.GetString("Module");
        string UnitDirectory = Path.Combine(Directories.OutputRoot, "Intermediates", "HeaderCheck", Target.Info.Name);
        Directory.CreateDirectory(UnitDirectory);

        List<(BuildModule Module, FileItem Header)> Work = new();
        foreach (BuildModule Module in Target.Modules)
        {
            if (Module.Rules.bIsThirdParty || Module.Rules.bCompileAsC || !Module.BinaryType.ProducesCompiledOutput()
                || (ModuleFilter is not null && !Module.Name.Equals(ModuleFilter, StringComparison.OrdinalIgnoreCase)))
            {
                continue;
            }

            string? PchName = Module.Rules.PrecompiledHeader is null ? null : Path.GetFileName(Module.Rules.PrecompiledHeader.Header);
            foreach (FileItem Header in Module.Sources.HeaderFiles)
            {
                if (CheckedExtensions.Contains(Header.Extension, StringComparer.OrdinalIgnoreCase)
                    && !Header.Name.EndsWith(".generated.h", StringComparison.OrdinalIgnoreCase)
                    && !Header.Name.Equals(PchName, StringComparison.OrdinalIgnoreCase)
                    && !TidyMode.IsExternal(Header.Location, Directories))
                {
                    Work.Add((Module, Header));
                }
            }
        }

        if (Work.Count == 0)
        {
            Log.Error("No first-party headers found in {0}{1}.", TargetName, ModuleFilter is null ? string.Empty : $" module {ModuleFilter}");
            return 1;
        }

        int Jobs = Math.Max(1, Arguments.GetInt("Jobs", Environment.ProcessorCount));
        Log.Info("Parsing {0} header(s) alone on {1} job(s).", Work.Count, Jobs);

        ConcurrentDictionary<string, string[]> Failures = new(StringComparer.OrdinalIgnoreCase);
        Stopwatch Watch = Stopwatch.StartNew();

        await Parallel.ForEachAsync(Work.Select((Item, Index) => (Item.Module, Item.Header, Index)),
            new ParallelOptions { MaxDegreeOfParallelism = Jobs, CancellationToken = Cancellation }, async (Item, Token) =>
        {
            string UnitPath = Path.Combine(UnitDirectory, $"{Item.Module.Name}_{Item.Index}.cpp");
            await File.WriteAllTextAsync(UnitPath, $"#include \"{Item.Header.Location.Replace('\\', '/')}\"\n", Token).ConfigureAwait(false);

            BuildAction Action = Toolchain.CreateSyntaxCheckAction(Target, Item.Module, FileItem.Get(UnitPath));
            if (Action.ResponseFilePath is not null)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(Action.ResponseFilePath)!);
                await File.WriteAllTextAsync(Action.ResponseFilePath, Action.ResponseFileContents, Token).ConfigureAwait(false);
            }

            ProcessResult Result = await ProcessRunner.RunAsync(Action.ToolPath, Action.Arguments, Action.WorkingDirectory,
                Action.EnvironmentOverrides, Token).ConfigureAwait(false);

            if (!Result.bSucceeded)
            {
                Failures[Item.Header.Location] = Result.Output.Split('\n')
                    .Select(Line => Line.TrimEnd('\r'))
                    .Where(Line => Line.Contains("error", StringComparison.Ordinal))
                    .Take(3)
                    .ToArray();
            }
        }).ConfigureAwait(false);

        foreach ((string Header, string[] Errors) in Failures.OrderBy(Pair => Pair.Key, StringComparer.OrdinalIgnoreCase))
        {
            Log.Raw(Header);
            foreach (string Error in Errors)
            {
                Log.Raw("    " + Error);
            }
        }

        Log.Info("{0} of {1} header(s) do not parse alone, in {2:F1}s.", Failures.Count, Work.Count, Watch.Elapsed.TotalSeconds);
        return Failures.IsEmpty ? 0 : 1;
    }
}
