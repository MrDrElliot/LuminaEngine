using System.Diagnostics;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Execution;
using LuminaBuildTool.Modes;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class PackageModeTests
{
    [Fact]
    public void ThePackagedToolRunsOnThePackagedRuntime()
    {
        BuildDirectories Engine = BuildDirectories.Discover(null, null);
        string Tool = Path.Combine(PackageMode.PublishBuildTool(Engine), OperatingSystem.IsWindows() ? "LuminaBuildTool.exe" : "LuminaBuildTool");

        // The published folder is as deep in the engine as the packaged one, so it finds the same runtime.
        ProcessStartInfo StartInfo = new(Tool, "Help") { UseShellExecute = false };
        StartInfo.Environment["COREHOST_TRACE"] = "1";
        StartInfo.Environment.Remove("DOTNET_ROOT");
        ProcessResult? Result = ProcessRunner.RunCaptured(StartInfo, TimeoutMs: 60000);

        Assert.NotNull(Result);
        Assert.True(Result.bSucceeded, Result.Error);
        string Runtime = Path.Combine(Engine.EngineRoot, "External", "DotNet", "runtime");
        Assert.Contains(Result.Error.Split('\n'), Line => Line.StartsWith("Resolved fxr") && Path.GetFullPath(Line[(Line.IndexOf('[') + 1)..Line.IndexOf(']')]).StartsWith(Runtime, StringComparison.OrdinalIgnoreCase));
    }
}
