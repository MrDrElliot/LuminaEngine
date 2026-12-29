using System.Runtime.CompilerServices;
using System.Text.Json.Nodes;
using LuminaBuildTool.Core;
using LuminaBuildTool.Modes;
using LuminaBuildTool.Platform;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class PackageGameModeTests
{
    private static string CookerDirectory([CallerFilePath] string ThisFile = "") =>
        Path.GetFullPath(Path.Combine(Path.GetDirectoryName(ThisFile)!, "..", "..", "..", "Editor", "Source", "Cooker"));

    private static JsonObject Request(params string[] Args) => PackageGameMode.CreateRequest(new CommandLine(Args), bBuildExecutable: true);

    [Fact]
    public void Request_NamesWhatTheSwitchesAskFor()
    {
        JsonObject Result = Request("PackageGame", "Game.lproject", "-Configuration=shipping", "-Server");

        Assert.Equal("Shipping", Result["Configuration"]!.GetValue<string>());
        Assert.Equal(BuildPlatformRegistry.HostPlatform.ToString(), Result["Platform"]!.GetValue<string>());
        Assert.True(Result["BuildExecutable"]!.GetValue<bool>());
        Assert.True(Result["Server"]!.GetValue<bool>());
        Assert.False(Result.ContainsKey("OutputDirectory"));
    }

    [Theory]
    [InlineData("PackageGame", "Game.lproject", "CheckStart=false")]
    [InlineData("PackageGame", "-Project=Game.lproject", "CheckStart=false")]
    public void Request_TakesOptionsWithoutASwitchAsPairs(params string[] Args)
    {
        Assert.False(Request(Args)["CheckStart"]!.GetValue<bool>());
    }

    [Fact]
    public void Request_RefusesAConfigurationThereIsNot()
    {
        Assert.Throws<BuildException>(() => Request("PackageGame", "Game.lproject", "-Configuration=Fast"));
    }

    [Fact]
    public void Message_IsReadFromAmongOtherOutput()
    {
        Assert.True(PackageGameMode.TryReadMessage("@package {\"Status\":{\"Stage\":\"Cooking\"}}", out JsonObject Message));
        Assert.Equal("Cooking", Message["Status"]!["Stage"]!.GetValue<string>());
        Assert.False(PackageGameMode.TryReadMessage("[12:00:00] [info] cooking", out _));
        Assert.False(PackageGameMode.TryReadMessage("@package {\"Status\":", out _));
    }

    [Fact]
    public void Request_AndMessagesUseTheNamesTheEngineReads()
    {
        string Options = File.ReadAllText(Path.Combine(CookerDirectory(), "ProjectPackager.cpp"));
        foreach ((string Key, _) in Request("PackageGame", "Game.lproject", "-OutputDirectory=Out"))
        {
            Assert.Contains($"Name == \"{Key}\"", Options);
        }
        Assert.Contains($"\"{PackageGameMode.MessagePrefix}\"", File.ReadAllText(Path.Combine(CookerDirectory(), "PackageStatus.cpp")));
    }
}
