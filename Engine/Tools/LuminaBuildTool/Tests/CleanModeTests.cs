using LuminaBuildTool.Configuration;
using LuminaBuildTool.Modes;
using LuminaBuildTool.ProjectFiles.VisualStudio;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class CleanModeTests : IDisposable
{
    private readonly string TempDirectory = Directory.CreateTempSubdirectory("CleanModeTests").FullName;

    public void Dispose()
    {
        Directory.Delete(TempDirectory, recursive: true);
    }

    private BuildDirectories MakeEngine()
    {
        Directory.CreateDirectory(Path.Combine(TempDirectory, "Engine", "Source", "Runtime"));
        return BuildDirectories.Discover(TempDirectory, null);
    }

    [Fact]
    public void DeleteBinaries_KeepsDotNetButDeletesSiblings()
    {
        string BinariesDirectory = Path.Combine(TempDirectory, "Binaries");
        string DotNetDirectory = Path.Combine(BinariesDirectory, "DotNet");
        string Win64Directory = Path.Combine(BinariesDirectory, "Win64");

        Directory.CreateDirectory(DotNetDirectory);
        Directory.CreateDirectory(Win64Directory);

        bool bDeleted = CleanMode.DeleteBinaries(BinariesDirectory, bDryRun: false);

        Assert.True(bDeleted);
        Assert.True(Directory.Exists(DotNetDirectory));
        Assert.False(Directory.Exists(Win64Directory));
    }

    [Fact]
    public void FullClean_DeletesOnlyTheSolutionTheToolGenerates()
    {
        BuildDirectories Directories = MakeEngine();
        string[] Generated = [Path.Combine(TempDirectory, "Lumina.sln"), Path.Combine(TempDirectory, "Lumina.slnx")];
        string[] Kept = [Path.Combine(TempDirectory, "MyOwn.sln"), Path.Combine(TempDirectory, "Lumina.sln.DotSettings.user")];
        foreach (string FilePath in Generated.Concat(Kept))
        {
            File.WriteAllText(FilePath, string.Empty);
        }

        Assert.Equal(Generated, SolutionWriter.GetPaths(Directories).Order(StringComparer.Ordinal));
        Assert.True(CleanMode.CleanRoot(Directories, bFull: true, bDryRun: false));

        Assert.All(Generated, FilePath => Assert.False(File.Exists(FilePath)));
        Assert.All(Kept, FilePath => Assert.True(File.Exists(FilePath)));
    }

    [Fact]
    public void ForwardedOptions_DropsCleanOnlyOptionsAndPositionals()
    {
        string[] Arguments =
        [
            "Clean", "-Full", "-regenerate", "-Project=Game.lproject", "-EngineRoot:H:/Engine",
            "-Configuration=Debug", "-Verbose", "--", "-Platform=Linux",
        ];

        Assert.Equal(["-Configuration=Debug", "-Verbose"], CleanMode.ForwardedOptions(Arguments));
    }
}
