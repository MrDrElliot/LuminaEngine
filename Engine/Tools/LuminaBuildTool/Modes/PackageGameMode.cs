using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Execution;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Modes;

// Cook and PackageGame. The project's editor makes the package in a windowless process of its own, the one its Package window starts too.
public static class PackageGameMode
{
    // What the process reports, one message a line, among whatever else it prints. The engine writes them in Cooker/PackageStatus.cpp.
    internal const string MessagePrefix = "@package ";

    private static readonly TimeSpan DrainTimeout = TimeSpan.FromSeconds(2);

    public static async Task<int> RunAsync(CommandLine Arguments, BuildDirectories Directories, bool bBuildExecutable, CancellationToken Cancellation)
    {
        string Mode = bBuildExecutable ? "PackageGame" : "Cook";
        string ProjectFile = Directories.ProjectRoot is string Root ? EngineAssociation.FindProjectFile(Root)! :
            throw new BuildException($"{Mode} needs a project. Usage: LuminaBuild {Mode} <Path/To/Game.lproject> [-Configuration=Shipping]");
        JsonObject Request = CreateRequest(Arguments, bBuildExecutable);

        // An open editor holds its own binaries, so the package is made with what that editor runs.
        bool bBuild = !Arguments.HasFlag("NoBuild") && !OpenMode.IsEditorOpen(Directories.ProjectRoot);

        // -Configuration and -Platform name the package, while the editor that makes it is always this machine's development one.
        CommandLine EditorArguments = Arguments
            .WithOption("Configuration", Arguments.GetString("EditorConfiguration", nameof(BuildConfiguration.Development)))
            .WithOption("Platform", BuildPlatformRegistry.HostPlatform.ToString());
        RunMode.LaunchCommand? Command = await OpenMode.PrepareHeadlessEditorAsync(EditorArguments, Directories, ProjectFile, bBuild, Cancellation).ConfigureAwait(false);
        if (Command is null)
        {
            return 1;
        }

        string RequestFile = Path.Combine(Directories.ProjectRoot, "Intermediates", $"Package-{Environment.ProcessId}.json");
        Directory.CreateDirectory(Path.GetDirectoryName(RequestFile)!);
        await File.WriteAllTextAsync(RequestFile, Request.ToJsonString(), Cancellation).ConfigureAwait(false);
        Command.Arguments.AddRange([$"--package={RequestFile}", "--logfile=Package", .. Arguments.ForwardedArguments]);

        try
        {
            (int ExitCode, JsonObject? Status) = await MakePackageAsync(Command, Cancellation).ConfigureAwait(false);
            if (Status is not null)
            {
                Console.WriteLine(Status.ToJsonString(EditorSession.Indented));
            }
            if (ExitCode == 0 && ReadString(Status, "Stage") == "Succeeded")
            {
                return 0;
            }

            string Reason = ReadString(Status, "Error") is { Length: > 0 } Error ? Error
                : $"the packaging process stopped with exit code {ExitCode}. Its log is {Path.Combine(Directories.ProjectRoot, "Logs", "Package.log")}";
            Log.Error("{0} failed. {1}", Mode, Reason);
            return 1;
        }
        finally
        {
            File.Delete(RequestFile);
        }
    }

    // The options the process reads, which refuses one it does not know. Key=Value pairs reach those with no switch here.
    internal static JsonObject CreateRequest(CommandLine Arguments, bool bBuildExecutable)
    {
        JsonObject Request = new()
        {
            ["Configuration"] = Arguments.GetEnum("Configuration", BuildConfiguration.Development).ToString(),
            ["Platform"] = Arguments.GetEnum("Platform", BuildPlatformRegistry.HostPlatform).ToString(),
            ["BuildExecutable"] = bBuildExecutable,
            ["Server"] = Arguments.HasFlag("Server"),
        };
        if (Arguments.GetString("OutputDirectory") is string OutputDirectory)
        {
            Request["OutputDirectory"] = Path.GetFullPath(OutputDirectory).Replace('\\', '/');
        }

        int FirstPair = Arguments.GetString("Project") is null ? 2 : 1;
        foreach ((string Key, JsonNode? Value) in EditorMode.ParseToolArguments(Arguments, FirstPair))
        {
            Request[Key] = Value?.DeepClone();
        }
        return Request;
    }

    internal static bool TryReadMessage(string Line, out JsonObject Message)
    {
        Message = [];
        if (!Line.StartsWith(MessagePrefix, StringComparison.Ordinal))
        {
            return false;
        }

        try
        {
            Message = JsonNode.Parse(Line[MessagePrefix.Length..]) as JsonObject ?? [];
        }
        catch (JsonException)
        {
        }
        return Message.Count > 0;
    }

    private static async Task<(int ExitCode, JsonObject? Status)> MakePackageAsync(RunMode.LaunchCommand Command, CancellationToken Cancellation)
    {
        ProcessStartInfo StartInfo = new(Command.Executable, Command.Arguments)
        {
            WorkingDirectory = Command.WorkingDirectory,
            RedirectStandardOutput = true,
            UseShellExecute = false,
            CreateNoWindow = true,
            StandardOutputEncoding = Encoding.UTF8,
        };

        JsonObject? Status = null;
        TaskCompletionSource Drained = new(TaskCreationOptions.RunContinuationsAsynchronously);
        TaskCompletionSource Exited = new(TaskCreationOptions.RunContinuationsAsynchronously);
        using Process Packager = new() { StartInfo = StartInfo, EnableRaisingEvents = true };
        Packager.Exited += (_, _) => Exited.TrySetResult();
        Packager.OutputDataReceived += (_, Args) =>
        {
            if (Args.Data is null)
            {
                Drained.TrySetResult();
            }
            else if (!TryReadMessage(Args.Data, out JsonObject Message))
            {
                Log.Verbose("{0}", Args.Data);
            }
            else if (Message["Line"] is JsonObject Line)
            {
                Console.Error.WriteLine(ReadString(Line, "Text"));
            }
            else if (Message["Status"] is JsonObject Sent)
            {
                Status = Sent;
            }
        };

        ProcessRunner.Start(Packager);
        Packager.BeginOutputReadLine();
        try
        {
            await Exited.Task.WaitAsync(Cancellation).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            ProcessRunner.TryKill(Packager);
            throw;
        }

        // A program it started may outlive it and hold the pipe open, so what is left to read gets a moment rather than forever.
        await Task.WhenAny(Drained.Task, Task.Delay(DrainTimeout, Cancellation)).ConfigureAwait(false);
        return (Packager.ExitCode, Status);
    }

    private static string? ReadString(JsonObject? From, string Key) => From?[Key] is JsonValue Value && Value.TryGetValue(out string? Text) ? Text : null;
}
