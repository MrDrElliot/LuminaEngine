using LuminaBuildTool.Core;
using Xunit;

namespace LuminaBuildTool.Tests;

public class CommandLineTests
{
    [Theory]
    [InlineData("true", true)]
    [InlineData("1", true)]
    [InlineData("on", true)]
    [InlineData("yes", true)]
    [InlineData("TRUE", true)]
    [InlineData("On", true)]
    [InlineData("false", false)]
    [InlineData("0", false)]
    [InlineData("off", false)]
    [InlineData("no", false)]
    [InlineData("FALSE", false)]
    [InlineData("Off", false)]
    public void GetBool_ParsesKnownSpellings(string Value, bool Expected)
    {
        CommandLine Args = new(new[] { $"-KeepGoing={Value}" });

        Assert.Equal(Expected, Args.GetBool("KeepGoing", !Expected));
    }

    [Theory]
    [InlineData("-Clean", true)]
    [InlineData("--Clean", true)]
    [InlineData("-Clean=true", true)]
    [InlineData("-Clean=false", false)]
    [InlineData("-Other", false)]
    public void HasFlag_ReadsTheValueAndNotJustTheName(string Argument, bool Expected)
    {
        Assert.Equal(Expected, new CommandLine([Argument]).HasFlag("Clean"));
    }

    [Theory]
    [InlineData("-Full", "Full", "true")]
    [InlineData("--Key=Value", "Key", "Value")]
    [InlineData("-Key:Value", "Key", "Value")]
    [InlineData("-Path=\"C:/With Space\"", "Path", "C:/With Space")]
    public void SplitOption_ParsesFlagsAndKeyValuePairs(string Argument, string Name, string Value)
    {
        Assert.Equal((Name, Value), CommandLine.SplitOption(Argument));
    }

    [Fact]
    public void SplitOption_ReturnsNullForPositionals()
    {
        Assert.Null(CommandLine.SplitOption("SomeTarget"));
        Assert.Equal(OperatingSystem.IsWindows(), CommandLine.SplitOption("/home/me/Game.lproject") is not null);
    }

    [Fact]
    public void GetBool_ReturnsDefaultWhenAbsent()
    {
        CommandLine Args = new(Array.Empty<string>());

        Assert.True(Args.GetBool("KeepGoing", true));
        Assert.False(Args.GetBool("KeepGoing", false));
    }

    [Fact]
    public void GetBool_ThrowsOnInvalidValue()
    {
        CommandLine Args = new(new[] { "-KeepGoing=yepp" });

        Assert.Throws<BuildException>(() => Args.GetBool("KeepGoing", false));
    }
}
