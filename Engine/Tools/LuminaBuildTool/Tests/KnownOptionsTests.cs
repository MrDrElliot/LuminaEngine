using System.Runtime.CompilerServices;
using System.Text.RegularExpressions;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class KnownOptionsTests
{
    private static string ToolDirectory([CallerFilePath] string ThisFile = "") => Path.GetDirectoryName(Path.GetDirectoryName(ThisFile))!;

    [Fact]
    public void EveryOptionTheToolReadsIsKnown()
    {
        Regex Read = new(@"\b(?:HasFlag|GetBool|GetInt|GetString|GetEnum|WithOption)\w*(?:<\w+>)?\(\s*""(\w+)""");
        string[] Modes = Directory.GetFiles(Path.Combine(ToolDirectory(), "Modes"), "*.cs", SearchOption.AllDirectories);
        string[] Sources = [.. Modes, Path.Combine(ToolDirectory(), "Program.cs"), Path.Combine(ToolDirectory(), "Configuration", "BuildOptions.cs")];

        string[] Names = Sources.SelectMany(Source => Read.Matches(File.ReadAllText(Source))).Select(Found => Found.Groups[1].Value).Distinct().ToArray();

        Assert.True(Names.Length > 40, "The scan no longer matches how the tool reads its options.");
        Assert.All(Names, Name => Assert.Contains(Name, KnownOptions.Names));
    }

    [Theory]
    [InlineData("-Configuration=Debug")]
    [InlineData("-configuration=Debug")]
    [InlineData("-Tracy=off")]
    [InlineData("-SomeProjectFeature=on")]
    public void KnownOptionsAndFeatureSwitchesPass(string Argument)
    {
        KnownOptions.Check(new CommandLine(["Build", Argument]));
    }

    [Theory]
    [InlineData("-Configuraton=Debug")]
    [InlineData("-NoUnitty")]
    [InlineData("-Tracy=maybe")]
    public void AnythingElseIsRefusedByName(string Argument)
    {
        BuildException Refused = Assert.Throws<BuildException>(() => KnownOptions.Check(new CommandLine(["Build", Argument])));

        Assert.Contains(Argument.Split('=')[0], Refused.Message);
    }
}
