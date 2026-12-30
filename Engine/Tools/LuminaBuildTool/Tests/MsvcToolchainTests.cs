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
