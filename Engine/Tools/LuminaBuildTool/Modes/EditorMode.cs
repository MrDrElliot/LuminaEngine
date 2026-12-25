using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Modes;

// Drives a project's editor through its tool endpoint, starting a headless one when no editor holds the project.
public static class EditorMode
{
    private const int DefaultIdleExitSeconds = 900;
    private static readonly TimeSpan StartTimeout = TimeSpan.FromMinutes(5);
    private static readonly JsonSerializerOptions Indented = new() { WriteIndented = true };

    public static async Task<int> RunAsync(CommandLine Arguments, BuildDirectories Directories, CancellationToken Cancellation)
    {
        string ProjectRoot = RequireProjectRoot(Directories, "Editor <Command|tool.name> -Project=<Path/To/Game.lproject>");
        string Command = Arguments.GetPositional(1) ?? "Status";

        switch (Command.ToLowerInvariant())
        {
            case "status":
                return PrintStatus(ProjectRoot);

            case "start":
            {
                using EditorSession Session = await EditorSession.ConnectAsync(Arguments, Directories, ProjectRoot, Cancellation).ConfigureAwait(false);
                Console.WriteLine(Session.Record.ToJsonString(Indented));
                return 0;
            }

            case "stop":
                return await StopAsync(Arguments, ProjectRoot, Cancellation).ConfigureAwait(false);

            case "tools":
            {
                using EditorSession Session = await EditorSession.ConnectAsync(Arguments, Directories, ProjectRoot, Cancellation).ConfigureAwait(false);
                string? Toolset = Arguments.GetPositional(2);
                JsonObject Request = Toolset is null ? new JsonObject() : new JsonObject { ["Toolset"] = Toolset };
                return await Session.RunAsync(Toolset is null ? "list_toolsets" : "describe_toolset", Request, Arguments, Cancellation).ConfigureAwait(false);
            }

            default:
            {
                JsonObject ToolArguments = ParseToolArguments(Arguments, 2);
                using EditorSession Session = await EditorSession.ConnectAsync(Arguments, Directories, ProjectRoot, Cancellation).ConfigureAwait(false);
                return await Session.RunAsync(Command, ToolArguments, Arguments, Cancellation).ConfigureAwait(false);
            }
        }
    }

    // Cook and PackageGame: package.build through the editor service, streaming its log until the build ends.
    public static async Task<int> RunPackageAsync(CommandLine Arguments, BuildDirectories Directories, bool bBuildExecutable, CancellationToken Cancellation)
    {
        string Mode = bBuildExecutable ? "PackageGame" : "Cook";
        string ProjectRoot = RequireProjectRoot(Directories, $"{Mode} <Path/To/Game.lproject> [-Configuration=Shipping]");

        JsonObject Build = new()
        {
            ["Configuration"] = Arguments.GetString("Configuration", "Development"),
            ["bBuildExecutable"] = bBuildExecutable,
            ["bServer"] = Arguments.HasFlag("Server"),
        };
        if (Arguments.GetString("OutputDirectory") is string OutputDirectory)
        {
            Build["OutputDirectory"] = Path.GetFullPath(OutputDirectory).Replace('\\', '/');
        }
        if (Arguments.GetString("TargetPlatform") is string TargetPlatform)
        {
            Build["Platform"] = TargetPlatform;
        }

        // -Configuration names the package, so the editor that cooks it is always the development one.
        CommandLine EditorArguments = Arguments.WithOption("Configuration", Arguments.GetString("EditorConfiguration", "Development"));
        using EditorSession Session = await EditorSession.ConnectAsync(EditorArguments, Directories, ProjectRoot, Cancellation).ConfigureAwait(false);

        try
        {
            JsonNode? Result = await Session.CallAsync("package.build", Build, Cancellation).ConfigureAwait(false);
            int LinesShown = 0;
            while (true)
            {
                Result = await Session.CallAsync("package.status", new JsonObject { ["FromLine"] = LinesShown, ["MaxLines"] = 1000 }, Cancellation).ConfigureAwait(false);
                foreach (JsonNode? Line in Result?["Log"]?.AsArray() ?? new JsonArray())
                {
                    Console.Error.WriteLine(Line?.GetValue<string>());
                }
                LinesShown = Result?["LogLineCount"]?.GetValue<int>() ?? LinesShown;

                if (Result?["bFinished"]?.GetValue<bool>() == true)
                {
                    break;
                }
                await Task.Delay(1000, Cancellation).ConfigureAwait(false);
            }

            Console.WriteLine(Result!.ToJsonString(Indented));
            bool bSucceeded = Result["bSuccess"]?.GetValue<bool>() == true;
            if (!bSucceeded)
            {
                Log.Error("{0} failed: {1}", Mode, Result["Error"]?.GetValue<string>() ?? "see the log above");
            }
            return bSucceeded ? 0 : 1;
        }
        catch (OperationCanceledException) when (Cancellation.IsCancellationRequested)
        {
            await Session.CallAsync("package.cancel", new JsonObject(), CancellationToken.None).ConfigureAwait(false);
            throw;
        }
        finally
        {
            await Session.FinishAsync(Arguments, CancellationToken.None).ConfigureAwait(false);
        }
    }

    private static string RequireProjectRoot(BuildDirectories Directories, string Usage)
    {
        return Directories.ProjectRoot ?? throw new BuildException($"This mode needs a project. Usage: LuminaBuild {Usage}");
    }

    private static int PrintStatus(string ProjectRoot)
    {
        if (EditorSession.FindLiveRecord(ProjectRoot) is JsonObject Record)
        {
            Console.WriteLine(Record.ToJsonString(Indented));
            return 0;
        }

        Console.Error.WriteLine(OpenMode.IsEditorOpen(ProjectRoot)
            ? "An editor holds the project but publishes no endpoint, so the MCP plugin is off there."
            : "No editor holds the project.");
        return 1;
    }

    private static async Task<int> StopAsync(CommandLine Arguments, string ProjectRoot, CancellationToken Cancellation)
    {
        if (EditorSession.FindLiveRecord(ProjectRoot) is not JsonObject Record)
        {
            Console.Error.WriteLine("No editor holds the project.");
            return 0;
        }

        // Someone is working in a windowed editor, so closing it takes asking for that by name.
        if (Record["bHeadless"]?.GetValue<bool>() != true && !Arguments.HasFlag("Force"))
        {
            Log.Error("The project is open in a windowed editor, process {0}. Pass -Force to close it.", Record["ProcessId"]?.ToString() ?? "?");
            return 1;
        }

        using EditorSession Session = EditorSession.Attach(ProjectRoot)!;
        JsonObject Quit = new() { ["bSaveFirst"] = Arguments.HasFlag("Save"), ["bDiscardUnsaved"] = Arguments.HasFlag("Discard") };
        JsonNode? Result = await Session.CallAsync("editor.quit", Quit, Cancellation).ConfigureAwait(false);
        if (Result?["bQuitting"]?.GetValue<bool>() != true)
        {
            Console.WriteLine(Result?.ToJsonString(Indented));
            Log.Error("The editor has unsaved changes, so it stayed open. Pass -Save or -Discard.");
            return 1;
        }

        await OpenMode.WaitForEditorToCloseAsync(ProjectRoot, Cancellation).ConfigureAwait(false);
        return 0;
    }

    // Key=Value pairs after the tool name, each value read as JSON when it parses and as a string otherwise.
    internal static JsonObject ParseToolArguments(CommandLine Arguments, int FirstPositional)
    {
        JsonObject Result = new();
        if (Arguments.GetString("JsonFile") is string JsonFile)
        {
            Merge(Result, File.ReadAllText(JsonFile), JsonFile);
        }
        if (Arguments.GetString("Json") is string Json)
        {
            Merge(Result, Json, "-Json");
        }

        for (int Index = FirstPositional; Arguments.GetPositional(Index) is string Pair; ++Index)
        {
            int Split = Pair.IndexOf('=');
            if (Split <= 0)
            {
                throw new BuildException($"'{Pair}' is not a Key=Value argument.");
            }

            string Value = Pair[(Split + 1)..];
            Result[Pair[..Split]] = TryParse(Value) ?? JsonValue.Create(Value);
        }
        return Result;
    }

    private static void Merge(JsonObject Into, string Json, string Source)
    {
        if (TryParse(Json) is not JsonObject Parsed)
        {
            throw new BuildException($"{Source} is not a JSON object.");
        }
        foreach ((string Key, JsonNode? Value) in Parsed.ToList())
        {
            Parsed.Remove(Key);
            Into[Key] = Value;
        }
    }

    private static JsonNode? TryParse(string Text)
    {
        try
        {
            return JsonNode.Parse(Text);
        }
        catch (JsonException)
        {
            return null;
        }
    }

    private sealed class EditorSession : IDisposable
    {
        private readonly HttpClient Client = new() { Timeout = Timeout.InfiniteTimeSpan };
        private readonly Uri Endpoint;
        private readonly bool bStartedHere;
        private int NextId = 1;

        public JsonObject Record { get; }

        private EditorSession(JsonObject InRecord, bool bInStartedHere)
        {
            Record = InRecord;
            bStartedHere = bInStartedHere;
            Endpoint = new Uri($"http://127.0.0.1:{InRecord["Port"]!.GetValue<int>()}{InRecord["Endpoint"]?.GetValue<string>() ?? "/mcp"}");
        }

        public static string RecordPath(string ProjectRoot) => Path.Combine(ProjectRoot, "Intermediates", "EditorService.json");

        // The record of the editor holding the project, or null when it is stale or missing.
        public static JsonObject? FindLiveRecord(string ProjectRoot)
        {
            string FilePath = RecordPath(ProjectRoot);
            if (!File.Exists(FilePath) || !OpenMode.IsEditorOpen(ProjectRoot))
            {
                return null;
            }

            try
            {
                if (JsonNode.Parse(File.ReadAllText(FilePath)) is JsonObject Record && IsRunning(Record["ProcessId"]?.GetValue<int>() ?? 0))
                {
                    return Record;
                }
            }
            catch (Exception Ex) when (Ex is IOException or JsonException)
            {
            }
            return null;
        }

        public static EditorSession? Attach(string ProjectRoot)
        {
            return FindLiveRecord(ProjectRoot) is JsonObject Record ? new EditorSession(Record, bInStartedHere: false) : null;
        }

        public static async Task<EditorSession> ConnectAsync(CommandLine Arguments, BuildDirectories Directories, string ProjectRoot, CancellationToken Cancellation)
        {
            if (Attach(ProjectRoot) is EditorSession Existing)
            {
                Console.Error.WriteLine($"Using the {(Existing.Record["bHeadless"]?.GetValue<bool>() == true ? "headless" : "open")} editor, process {Existing.Record["ProcessId"]}.");
                return Existing;
            }

            if (OpenMode.IsEditorOpen(ProjectRoot))
            {
                throw new BuildException("An editor holds the project but publishes no endpoint, so the MCP plugin is off there.");
            }

            string ProjectFile = EngineAssociation.FindProjectFile(ProjectRoot)
                ?? throw new BuildException($"No .lproject in '{ProjectRoot}'.");

            RunMode.LaunchCommand? Command = await OpenMode.PrepareLaunchAsync(
                Arguments, Directories, ProjectFile, TargetType.Editor, bBuild: !Arguments.HasFlag("NoBuild"), Cancellation).ConfigureAwait(false);
            if (Command is null)
            {
                throw new BuildException("The editor did not build, so no headless editor was started.");
            }

            int IdleExitSeconds = Arguments.GetInt("IdleExit", DefaultIdleExitSeconds);
            Command.Arguments.AddRange(new[] { "--headless", "--mcpport=0", $"--idleexit={IdleExitSeconds}", "--logfile=EditorService" });
            Command.Arguments.AddRange(Arguments.ForwardedArguments);

            Console.Error.WriteLine($"Starting a headless editor for {Path.GetFileName(ProjectFile)}...");
            Stopwatch Started = Stopwatch.StartNew();
            using Process Editor = StartDetached(Command);

            while (Started.Elapsed < StartTimeout)
            {
                JsonObject? Record = FindLiveRecord(ProjectRoot);
                if (Record is not null && Record["ProcessId"]?.GetValue<int>() == Editor.Id)
                {
                    Console.Error.WriteLine($"Headless editor ready in {Started.Elapsed.TotalSeconds:0.0}s, process {Editor.Id}.");
                    return new EditorSession(Record, bInStartedHere: true);
                }

                if (Editor.HasExited)
                {
                    // Another command started one at the same moment and won the project, so that one serves this call too.
                    if (Record is not null)
                    {
                        Console.Error.WriteLine($"Using the headless editor another command started, process {Record["ProcessId"]}.");
                        return new EditorSession(Record, bInStartedHere: false);
                    }
                    if (!OpenMode.IsEditorOpen(ProjectRoot))
                    {
                        string LogFile = Path.Combine(ProjectRoot, "Logs", "EditorService.log");
                        string EarlyLogFile = Path.Combine(Path.GetDirectoryName(Command.Executable) ?? "", "Logs", "EditorService.log");
                        throw new BuildException($"The headless editor exited with code {Editor.ExitCode} before it was ready. Its log is {LogFile}, or {EarlyLogFile} if it failed before opening the project.");
                    }
                }
                await Task.Delay(200, Cancellation).ConfigureAwait(false);
            }

            throw new BuildException($"The headless editor was not ready after {StartTimeout.TotalMinutes} minutes.");
        }

        // Holding none of this console's handles, or a caller piping this command's output waits until the editor exits.
        private static Process StartDetached(RunMode.LaunchCommand Command)
        {
            ProcessStartInfo StartInfo;
            if (OperatingSystem.IsWindows())
            {
                StartInfo = new ProcessStartInfo(Command.Executable, Command.Arguments) { UseShellExecute = true, WindowStyle = ProcessWindowStyle.Hidden };
            }
            else
            {
                // The shell execs into the editor, so the process id stays the editor's.
                string[] ShellArguments = ["-c", "exec \"$0\" \"$@\" </dev/null >/dev/null 2>&1", Command.Executable, .. Command.Arguments];
                StartInfo = new ProcessStartInfo("/bin/sh", ShellArguments) { UseShellExecute = false };
            }

            if (Command.WorkingDirectory.Length > 0 && Directory.Exists(Command.WorkingDirectory))
            {
                StartInfo.WorkingDirectory = Command.WorkingDirectory;
            }
            return Process.Start(StartInfo) ?? throw new BuildException($"Could not start '{Command.Executable}'.");
        }

        private static bool IsRunning(int ProcessId)
        {
            try
            {
                using Process Found = Process.GetProcessById(ProcessId);
                return !Found.HasExited;
            }
            catch (Exception Ex) when (Ex is ArgumentException or InvalidOperationException)
            {
                return false;
            }
        }

        // The tool's structured result, or a BuildException carrying the tool's own error.
        public async Task<JsonNode?> CallAsync(string Tool, JsonObject ToolArguments, CancellationToken Cancellation)
        {
            JsonNode? Result = await RpcAsync("tools/call", new JsonObject { ["name"] = Tool, ["arguments"] = ToolArguments }, Cancellation).ConfigureAwait(false);
            if (Result?["isError"]?.GetValue<bool>() == true)
            {
                throw new BuildException($"{Tool}: {ContentText(Result)}");
            }
            return Result?["structuredContent"] ?? Result;
        }

        // Prints the result on stdout, so a script reads it as JSON, and fails the command when the tool did.
        public async Task<int> RunAsync(string Tool, JsonObject ToolArguments, CommandLine Arguments, CancellationToken Cancellation)
        {
            try
            {
                JsonNode? Result = await CallAsync(Tool, ToolArguments, Cancellation).ConfigureAwait(false);
                Console.WriteLine(Result?.ToJsonString(Indented) ?? "null");
                return 0;
            }
            catch (BuildException Failed)
            {
                Log.Error("{0}", Failed.Message);
                return 1;
            }
            finally
            {
                await FinishAsync(Arguments, Cancellation).ConfigureAwait(false);
            }
        }

        // -Once stops an editor this command started, and leaves one it found running alone.
        public async Task FinishAsync(CommandLine Arguments, CancellationToken Cancellation)
        {
            if (!bStartedHere || !Arguments.HasFlag("Once"))
            {
                return;
            }

            JsonNode? Result = await RpcAsync("tools/call", new JsonObject { ["name"] = "editor.quit", ["arguments"] = new JsonObject() }, Cancellation).ConfigureAwait(false);
            if (Result?["structuredContent"]?["bQuitting"]?.GetValue<bool>() != true)
            {
                Log.Warning("The headless editor kept running, since it has unsaved changes: {0}", ContentText(Result));
                return;
            }

            string ProjectRoot = Record["Project"]!.GetValue<string>();
            await OpenMode.WaitForEditorToCloseAsync(ProjectRoot, Cancellation).ConfigureAwait(false);
        }

        private async Task<JsonNode?> RpcAsync(string Method, JsonObject Params, CancellationToken Cancellation)
        {
            JsonObject Message = new() { ["jsonrpc"] = "2.0", ["id"] = NextId++, ["method"] = Method, ["params"] = Params };
            using StringContent Body = new(Message.ToJsonString(), Encoding.UTF8, "application/json");

            HttpResponseMessage Response;
            try
            {
                Response = await Client.PostAsync(Endpoint, Body, Cancellation).ConfigureAwait(false);
            }
            catch (HttpRequestException Ex)
            {
                throw new BuildException($"The editor stopped answering on {Endpoint}: {Ex.Message}");
            }

            using (Response)
            {
                string Text = await Response.Content.ReadAsStringAsync(Cancellation).ConfigureAwait(false);
                if (!Response.IsSuccessStatusCode)
                {
                    throw new BuildException($"The editor answered {(int)Response.StatusCode} {Response.ReasonPhrase}.");
                }

                JsonNode? Reply = JsonNode.Parse(Text);
                if (Reply?["error"] is JsonNode Error)
                {
                    throw new BuildException($"{Method} failed: {Error["message"]?.GetValue<string>() ?? Error.ToJsonString()}");
                }
                return Reply?["result"];
            }
        }

        private static string ContentText(JsonNode? Result)
        {
            return string.Join(Environment.NewLine, (Result?["content"]?.AsArray() ?? new JsonArray())
                .Select(Item => Item?["text"]?.GetValue<string>() ?? string.Empty));
        }

        public void Dispose() => Client.Dispose();
    }
}
