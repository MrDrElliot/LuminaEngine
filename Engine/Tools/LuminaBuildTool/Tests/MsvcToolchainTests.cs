using LuminaBuildTool.Toolchain.Windows;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class MsvcToolchainTests : IDisposable
{
    private readonly string TempDirectory = Directory.CreateTempSubdirectory("MsvcToolchainTests").FullName;

    public void Dispose()
    {
        Directory.Delete(TempDirectory, recursive: true);
    }

    private string MakeFile(string Name, long Megabytes)
    {
        string FilePath = Path.Combine(TempDirectory, Name);
        using FileStream Stream = File.Create(FilePath);
        Stream.SetLength(Megabytes << 20);
        return FilePath;
    }

    private string ToolsetDirectory(string Version) => Path.Combine(TempDirectory, "VC", "Tools", "MSVC", Version);

    private void InstallToolsets(string Default, params string[] Versions)
    {
        foreach (string Version in Versions)
        {
            string Bin = Path.Combine(ToolsetDirectory(Version), "bin", "Hostx64", "x64");
            Directory.CreateDirectory(Bin);
            File.WriteAllText(Path.Combine(Bin, "cl.exe"), string.Empty);
        }
        string Build = Path.Combine(TempDirectory, "VC", "Auxiliary", "Build");
        Directory.CreateDirectory(Build);
        File.WriteAllText(Path.Combine(Build, "Microsoft.VCToolsVersion.default.txt"), Default + "\r\n");
    }

    [Theory]
    [InlineData(null, "14.52.37025")]
    [InlineData("", "14.52.37025")]
    [InlineData("14.51", "14.51.36300")]
    [InlineData("14.51.36231", "14.51.36231")]
    [InlineData("14.5", null)]
    [InlineData("14.44", null)]
    public void PickToolset_TakesTheOneAskedForOverTheDefault(string? Wanted, string? Expected)
    {
        InstallToolsets("14.52.37025", "14.51.36231", "14.51.36300", "14.52.37025");
        Directory.CreateDirectory(ToolsetDirectory("14.44.35207"));

        Assert.Equal(Expected, VisualStudioLocator.PickToolset(TempDirectory, Wanted, Prompted: null));
    }

    [Fact]
    public void PickToolset_TakesTheOneItsDeveloperPromptWasOpenedWith()
    {
        InstallToolsets("14.52.37025", "14.51.36231", "14.52.37025");

        Assert.Equal("14.51.36231", VisualStudioLocator.PickToolset(TempDirectory, null, ToolsetDirectory("14.51.36231") + "\\"));
        Assert.Equal("14.52.37025", VisualStudioLocator.PickToolset(TempDirectory, "14.52", ToolsetDirectory("14.51.36231") + "\\"));
        Assert.Equal("14.52.37025", VisualStudioLocator.PickToolset(TempDirectory, null, @"C:\AnotherStudio\VC\Tools\MSVC\14.51.36231\"));
    }

    [Fact]
    public void PickToolset_TakesTheNewestWhenTheDefaultIsGone()
    {
        InstallToolsets("14.50.1", "14.9.1", "14.51.36231");

        Assert.Equal("14.51.36231", VisualStudioLocator.PickToolset(TempDirectory, null, null));
    }

    [Theory]
    [InlineData(400, 60, true)]
    [InlineData(80, 60, false)]
    [InlineData(40, 5, false)]
    public void DiscardOutgrownPdb_OnlyStartsOverOnceItIsFarLargerThanItsLinkState(long PdbMegabytes, long LinkMegabytes, bool bDiscarded)
    {
        string Pdb = MakeFile("Game.pdb", PdbMegabytes);
        string LinkState = MakeFile("Game.ilk", LinkMegabytes);

        MsvcToolchain.DiscardOutgrownPdb(Pdb);

        Assert.Equal(!bDiscarded, File.Exists(Pdb));
        Assert.Equal(!bDiscarded, File.Exists(LinkState));
    }

    [Fact]
    public void DiscardOutgrownPdb_LeavesAPdbNoIncrementalLinkMade()
    {
        string Pdb = MakeFile("Game.pdb", 400);
        MsvcToolchain.DiscardOutgrownPdb(Pdb);
        Assert.True(File.Exists(Pdb));
    }
}
