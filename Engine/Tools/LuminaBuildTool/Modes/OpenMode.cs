using System.Diagnostics;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Modes;

// Opens a .lproject in the editor, or launches it as a game, building first so a stale checkout never runs old binaries.
public static class OpenMode
{
    private const string EngineTargetName = "Lumina";

    private static readonly TimeSpan EditorCloseTimeout = TimeSpan.FromMinutes(2);

    public static async Task<int> RunAsync(CommandLine Arguments, BuildDirectories ProjectDirectories, TargetType TypeValue, CancellationToken Cancellation)
    {
        string? ProjectRoot = ProjectDirectories.ProjectRoot;
        string? ProjectFile = ProjectRoot is null ? null : EngineAssociation.FindProjectFile(ProjectRoot);
        if (ProjectRoot is null || ProjectFile is null)
        {
            throw new BuildException($"{Arguments.GetPositional(0)} requires a project file. Usage: LuminaBuildTool {Arguments.GetPositional(0)} <Path/To/Game.lproject>");
        }

        if (Arguments.HasFlag("WaitForEditor"))
        {
            await WaitForEditorToCloseAsync(ProjectRoot, Cancellation).ConfigureAwait(false);
        }

        // The open editor holds the project's binaries, and gets focus from the one launched below.
        bool bBuild = !(TypeValue == TargetType.Editor && IsEditorOpen(ProjectRoot));
        if (!bBuild)
        {
            Log.Info("{0} is already open in the editor, so it is not rebuilt.", Path.GetFileName(ProjectFile));
        }

        RunMode.LaunchCommand? Command = await PrepareLaunchAsync(Arguments, ProjectDirectories, ProjectFile, TypeValue, bBuild, Cancellation).ConfigureAwait(false);
        if (Command is null)
        {
            return 1;
        }

        // Its own log, or a game started beside the editor rotates the file the editor is writing.
        if (TypeValue == TargetType.Game)
        {
            Command.Arguments.Add("--logfile=Standalone");
        }

        return RunMode.Launch(Command, bWaitForExit: false);
    }

    // Builds the project's target when asked, then resolves what to run with the project named. Null when the build failed.
    internal static async Task<RunMode.LaunchCommand?> PrepareLaunchAsync(
        CommandLine Arguments, BuildDirectories ProjectDirectories, string ProjectFile, TargetType TypeValue, bool bBuild, CancellationToken Cancellation)
    {
        BuildPlatform PlatformValue = BuildPlatformRegistry.HostPlatform;
        BuildConfiguration ConfigurationValue = Arguments.GetEnum("Configuration", BuildConfiguration.Development);
        RulesAssembly Assembly = RulesAssembly.Create(ProjectDirectories, Arguments.HasFlag("RecompileRules"));

        (string TargetName, BuildDirectories TargetDirectories) = SelectTarget(ProjectDirectories, Assembly);

        if (bBuild)
        {
            Log.Info("Building {0} before running {1}...", TargetName, Path.GetFileName(ProjectFile));

            int Result = await BuildMode.BuildTargetsAsync(
                new[] { TargetName },
                Arguments,
                TargetDirectories,
                Assembly,
                TypeValue,
                PlatformValue,
                ConfigurationValue,
                Cancellation).ConfigureAwait(false);

            if (Result != 0)
            {
                Log.Error("{0} did not build, so nothing was started.", TargetName);
                return null;
            }
        }

        RunMode.LaunchCommand Command = RunMode.ResolveLaunch(
            Assembly, TargetDirectories, Arguments, TargetName, TypeValue, PlatformValue, ConfigurationValue);

        // The rules name the project too, for the IDE's run button.
        Command.Arguments.RemoveAll(Argument => Argument.StartsWith("--Project=", StringComparison.OrdinalIgnoreCase));
        Command.Arguments.Add($"--Project={ProjectFile}");
        return Command;
    }

    // The editor for a command that prints a result, so its build reports to standard error and leaves standard output to that.
    internal static async Task<RunMode.LaunchCommand?> PrepareHeadlessEditorAsync(
        CommandLine Arguments, BuildDirectories ProjectDirectories, string ProjectFile, bool bBuild, CancellationToken Cancellation)
    {
        TextWriter Output = Console.Out;
        Console.SetOut(Console.Error);
        try
        {
            RunMode.LaunchCommand? Command = await PrepareLaunchAsync(Arguments, ProjectDirectories, ProjectFile, TargetType.Editor, bBuild, Cancellation).ConfigureAwait(false);
            Command?.Arguments.Add("--headless");
            return Command;
        }
        finally
        {
            Console.SetOut(Output);
        }
    }

    // A project without a target of its own runs on the engine's, built as the engine's unless the project's plugins hold code.
    internal static (string TargetName, BuildDirectories Directories) SelectTarget(BuildDirectories ProjectDirectories, RulesAssembly Assembly)
    {
        string ProjectTargetName = Path.GetFileNameWithoutExtension(EngineAssociation.FindProjectFile(ProjectDirectories.ProjectRoot!)!);
        if (Assembly.HasTarget(ProjectTargetName))
        {
            return (ProjectTargetName, ProjectDirectories);
        }

        bool bHasOwnCode = Assembly.ModuleNames.Any(Module => ProjectDirectories.IsProjectOwned(Assembly.GetModuleRulesFile(Module)));
        return (EngineTargetName, bHasOwnCode ? ProjectDirectories : ProjectDirectories.ToEngineOnly());
    }

    // Every editor with the project open holds this file, and the OS lets go of it when that editor exits.
    internal static bool IsEditorOpen(string ProjectRoot)
    {
        string LockFile = Path.Combine(ProjectRoot, "Intermediates", "Editor.lock");
        if (!File.Exists(LockFile))
        {
            return false;
        }

        try
        {
            using FileStream Probe = new(LockFile, FileMode.Open, FileAccess.Write, FileShare.Read);
            return false;
        }
        catch (IOException)
        {
            return true;
        }
        catch (UnauthorizedAccessException)
        {
            return false;
        }
    }

    internal static async Task WaitForEditorToCloseAsync(string ProjectRoot, CancellationToken Cancellation)
    {
        Stopwatch Waited = Stopwatch.StartNew();
        while (IsEditorOpen(ProjectRoot))
        {
            if (Waited.Elapsed > EditorCloseTimeout)
            {
                throw new BuildException("The editor did not close, so its binaries cannot be rebuilt. Close it and try again.");
            }

            await Task.Delay(250, Cancellation).ConfigureAwait(false);
        }
    }
}
