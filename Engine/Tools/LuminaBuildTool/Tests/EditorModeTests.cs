using System.Text.Json.Nodes;
using LuminaBuildTool.Core;
using LuminaBuildTool.Modes;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class EditorModeTests
{
    private static JsonObject Parse(params string[] Args) => EditorMode.ParseToolArguments(new CommandLine(Args), 2);

    [Fact]
    public void ToolArguments_ReadValuesAsJsonWhenTheyParse()
    {
        JsonObject Result = Parse("Editor", "assets.search", "Contains=Ball", "Limit=5", "bForce=true", "Tags=[\"a\",\"b\"]");

        Assert.Equal("Ball", Result["Contains"]!.GetValue<string>());
        Assert.Equal(5, Result["Limit"]!.GetValue<int>());
        Assert.True(Result["bForce"]!.GetValue<bool>());
        Assert.Equal(2, Result["Tags"]!.AsArray().Count);
    }

    [Fact]
    public void ToolArguments_KeepEverythingAfterTheFirstEquals()
    {
        JsonObject Result = Parse("Editor", "console_exec", "Command=r.Vsync=0");

        Assert.Equal("r.Vsync=0", Result["Command"]!.GetValue<string>());
    }

    [Fact]
    public void ToolArguments_PairsOverrideTheJsonObject()
    {
        JsonObject Result = Parse("Editor", "assets.validate", "-Json={\"Folder\":\"/Game/A\",\"bLoad\":true}", "Folder=/Game/B");

        Assert.Equal("/Game/B", Result["Folder"]!.GetValue<string>());
        Assert.True(Result["bLoad"]!.GetValue<bool>());
    }

    [Fact]
    public void ToolArguments_RejectAWordWithNoValue()
    {
        Assert.Throws<BuildException>(() => Parse("Editor", "assets.search", "Ball"));
    }
}
