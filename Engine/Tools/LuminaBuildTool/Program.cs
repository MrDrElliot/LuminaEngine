using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Modes;

namespace LuminaBuildTool;

public static class Program
{
    public static async Task<int> Main(string[] Args)
    {
        Log.UseUtf8WhenRedirected();

        using CancellationTokenSource Cancellation = new();

        Console.CancelKeyPress += (_, EventArgs) =>
        {
            EventArgs.Cancel = true;
            Log.Warning("Cancelling...");
            Cancellation.Cancel();
        };

        try
        {
            return await RunAsync(new CommandLine(Args), Args, Cancellation.Token).ConfigureAwait(false);
        }
        catch (BuildException Ex)
        {
            Log.Error("{0}", Ex.Message);
            return 1;
        }
        catch (OperationCanceledException)
        {
            Log.Error("Build cancelled.");
            return 130;
        }
        catch (Exception Ex)
        {
            Log.Error("Unhandled {0}: {1}{2}{3}", Ex.GetType().Name, Ex.Message, Environment.NewLine, Ex.StackTrace ?? string.Empty);
            return 1;
        }
    }

    private static async Task<int> RunAsync(CommandLine Arguments, string[] Args, CancellationToken Cancellation)
    {
        if (Arguments.HasFlag("Verbose"))
        {
            Log.MinLevel = LogLevel.Verbose;
        }

        if (Arguments.HasFlag("Trace"))
        {
            Log.MinLevel = LogLevel.Trace;
        }

        string Mode = Arguments.GetPositional(0) ?? (Arguments.HasFlag("Help") ? "Help" : string.Empty);

        if (Mode.Length == 0 || Mode.Equals("Help", StringComparison.OrdinalIgnoreCase))
        {
            HelpMode.Print();
            return Mode.Length == 0 ? 1 : 0;
        }

        // Open, Launch and SwitchEngine name their project by its .lproject rather than -Project.
        string? ProjectFileArgument = Arguments.GetPositional(1) is string Positional
            && Positional.EndsWith(".lproject", StringComparison.OrdinalIgnoreCase) ? Positional : null;

        BuildDirectories Directories = BuildDirectories.Discover(
            Arguments.GetString("EngineRoot"),
            Arguments.GetString("Project") ?? ProjectFileArgument);

        Log.Verbose("Engine root: {0}", Directories.EngineRoot);

        if (!Directories.bInstalled)
        {
            EngineAssociation.Register(Directories.EngineRoot);
            FileTypeRegistration.EnsureRegistered(Directories.EngineRoot);
        }
        else if (!Mode.StartsWith("Create", StringComparison.OrdinalIgnoreCase))
        {
            throw new BuildException($"{Mode} needs an engine with its source, and the one at '{Directories.EngineRoot}' was installed without it.");
        }

        // SwitchEngine stays here, since it is how a project naming the wrong engine gets fixed.
        bool bSwitchingEngine = Mode.Equals("SwitchEngine", StringComparison.OrdinalIgnoreCase);
        if (!bSwitchingEngine && Directories.ProjectRoot is not null
            && EngineAssociation.TryForward(Directories.ProjectRoot, Directories.EngineRoot, Args, out int ForwardedExitCode))
        {
            return ForwardedExitCode;
        }

        // After forwarding, since the project's own engine may know options this one does not.
        KnownOptions.Check(Arguments);
        if (Directories.ProjectRoot is not null && EngineAssociation.FindProjectFile(Directories.ProjectRoot) is null)
        {
            throw new BuildException($"'{Directories.ProjectRoot}' has no .lproject, so it is not a game project.");
        }

        return Mode.ToLowerInvariant() switch
        {
            "build" => await BuildMode.RunAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "run" => RunMode.Run(Arguments, Directories),
            "open" => await OpenMode.RunAsync(Arguments, Directories, TargetType.Editor, Cancellation).ConfigureAwait(false),
            "launch" => await OpenMode.RunAsync(Arguments, Directories, TargetType.Game, Cancellation).ConfigureAwait(false),
            "switchengine" => SwitchEngineMode.Run(Arguments, Directories),
            "test" => await TestMode.RunAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "profile" => await ProfileMode.RunAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "createproject" => await CreateMode.RunProjectAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "createplugin" => await CreateMode.RunPluginAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "clean" => CleanMode.Run(Arguments, Directories),
            "query" => QueryMode.Run(Arguments, Directories),
            "includes" => AnalyzeMode.RunIncludes(Arguments, Directories),
            "deps" => AnalyzeMode.RunDependencies(Arguments, Directories),
            "unityconflicts" => AnalyzeMode.RunUnityConflicts(Arguments, Directories),
            "tidy" => await TidyMode.RunAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "headers" => await HeadersMode.RunAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "setup" => await SetupMode.RunAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "package" => await PackageMode.RunAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "stagegame" => StageGameMode.Run(Arguments, Directories),
            "editor" => await EditorMode.RunAsync(Arguments, Directories, Cancellation).ConfigureAwait(false),
            "cook" => await PackageGameMode.RunAsync(Arguments, Directories, bBuildExecutable: false, Cancellation).ConfigureAwait(false),
            "packagegame" => await PackageGameMode.RunAsync(Arguments, Directories, bBuildExecutable: true, Cancellation).ConfigureAwait(false),
            "generateprojectfiles" or "genprojects" => ProjectFilesMode.Run(Arguments, Directories),
            _ => UnknownMode(Mode),
        };
    }

    private static int UnknownMode(string Mode)
    {
        Log.Error("Unknown mode '{0}'.", Mode);
        HelpMode.Print();
        return 1;
    }
}
