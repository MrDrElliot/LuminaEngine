using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Execution;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Modes;

// Drives a project's editor through its tool endpoint, starting a headless one when no editor holds the project.
public static class EditorMode
{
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
                Console.WriteLine(Session.Record.ToJsonString(EditorSession.Indented));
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

    private static string RequireProjectRoot(BuildDirectories Directories, string Usage)
    {
        return Directories.ProjectRoot ?? throw new BuildException($"This mode needs a project. Usage: LuminaBuild {Usage}");
    }

    private static int PrintStatus(string ProjectRoot)
    {
        if (EditorSession.FindLiveRecord(ProjectRoot) is JsonObject Record)
        {
            Console.WriteLine(Record.ToJsonString(EditorSession.Indented));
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
            Console.WriteLine(Result?.ToJsonString(EditorSession.Indented));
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
}
