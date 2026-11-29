using LuminaBuildTool.Configuration;
using LuminaBuildTool.Modes;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class ProjectFilesModeTests : IDisposable
{
    private readonly string TempDirectory = Directory.CreateTempSubdirectory("ProjectFilesModeTests").FullName;

    private string EngineRoot => Path.Combine(TempDirectory, "Engine");

    private string ProjectRoot => Path.Combine(TempDirectory, "Project");

    private readonly Dictionary<string, string> Locations;

    public ProjectFilesModeTests()
    {
        Directory.CreateDirectory(Path.Combine(EngineRoot, "Engine", "Source", "Runtime"));
        Directory.CreateDirectory(ProjectRoot);

        Locations = new Dictionary<string, string>
        {
            ["Lumina"] = Path.Combine(EngineRoot, "Engine", "Source", "Lumina.Target.cs"),
            ["Reflector"] = Path.Combine(EngineRoot, "Engine", "Source", "Programs", "Reflector.Target.cs"),
            ["RuntimeTests"] = Path.Combine(EngineRoot, "Engine", "Source", "Runtime", "Tests"),
            ["MyGame"] = Path.Combine(ProjectRoot, "Source", "MyGame.Target.cs"),
            ["MyGameTests"] = Path.Combine(ProjectRoot, "Source", "MyGame", "Tests"),
            ["MyPluginTests"] = Path.Combine(ProjectRoot, "Plugins", "MyPlugin", "Source", "Tests"),
        };
    }

    public void Dispose()
    {
        Directory.Delete(TempDirectory, recursive: true);
    }

    private IReadOnlyList<string> Select(string? Project, IEnumerable<string> Names)
    {
        BuildDirectories Directories = BuildDirectories.Discover(EngineRoot, Project);
        return ProjectFilesMode.SelectWorkspaceTargets(Directories, Names, N => Locations[N]);
    }

    [Fact]
    public void AProjectWorkspaceListsOnlyTheProjectsOwnTargetsAndSuites()
    {
        IReadOnlyList<string> Selected = Select(ProjectRoot, Locations.Keys);

        Assert.Equal(new[] { "MyGame", "MyGameTests", "MyPluginTests" }, Selected.Order());
    }

    [Fact]
    public void AScriptOnlyProjectOpensThroughTheEngineTarget()
    {
        IReadOnlyList<string> Selected = Select(ProjectRoot, new[] { "Lumina", "Reflector", "RuntimeTests" });

        Assert.Equal(new[] { "Lumina" }, Selected);
    }

    [Fact]
    public void TheEngineWorkspaceListsEveryTarget()
    {
        IReadOnlyList<string> Selected = Select(null, new[] { "Lumina", "Reflector", "RuntimeTests" });

        Assert.Equal(new[] { "Lumina", "Reflector", "RuntimeTests" }, Selected);
    }
}
