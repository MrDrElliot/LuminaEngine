using System.Text.Json.Nodes;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Modes;
using LuminaBuildTool.Rules;
using Xunit;

namespace LuminaBuildTool.Tests;

// Run on this engine's own templates, so one that stops filling in is caught here.
public sealed class CreateModeTests : IDisposable
{
    private readonly string TempDirectory = Path.Combine(Directory.CreateTempSubdirectory("CreateModeTests").FullName, "Caf\u00E9 \u540D");

    private readonly BuildDirectories Engine = BuildDirectories.Discover(null, null);

    public CreateModeTests()
    {
        Directory.CreateDirectory(TempDirectory);
    }

    public void Dispose()
    {
        Directory.Delete(Path.GetDirectoryName(TempDirectory)!, recursive: true);
    }

    private BuildDirectories CreateHarbor()
    {
        return BuildDirectories.Discover(Engine.EngineRoot, CreateMode.CreateProject(Engine, "Harbor", TempDirectory, null));
    }

    private static void AssertFilledIn(string Root, string TokenStart)
    {
        string[] Files = Directory.GetFiles(Root, "*", SearchOption.AllDirectories);

        Assert.True(Files.Length > 5);
        Assert.All(Files, File => Assert.DoesNotContain(TokenStart, File));
        Assert.All(Files, File => Assert.DoesNotContain(TokenStart, System.IO.File.ReadAllText(File)));
    }

    [Fact]
    public void AProjectIsFilledInAndNamesItself()
    {
        BuildDirectories Project = CreateHarbor();

        AssertFilledIn(Project.ProjectRoot!, "$PROJECT");
        Assert.Equal("Harbor", (string?)JsonNode.Parse(File.ReadAllText(EngineAssociation.FindProjectFile(Project.ProjectRoot!)!))!["Name"]);
        Assert.Contains(new RulesScanner(Project).Scan(), File => File.Kind == RulesFileKind.Target && File.DeclaredName == "Harbor");
    }

    [Fact]
    public void APluginLoadsWithBothModulesAndItsDescriptionAsTyped()
    {
        BuildDirectories Project = CreateHarbor();
        const string Description = "Boats that \"float\", \u6CB3 \\ $PLUGINNAME";

        string PluginRoot = CreateMode.CreatePlugin(Project, "Boats", Description);

        AssertFilledIn(PluginRoot, "$RUNTIMEMODULE");
        AssertFilledIn(PluginRoot, "$EDITORMODULE");
        RulesScanner Scanner = new(Project);
        List<RulesFile> Found = Scanner.Scan();
        PluginDescriptor Plugin = Assert.Single(Scanner.DiscoveredPlugins, Plugin => Plugin.Name == "Boats");
        Assert.Equal(new[] { "BoatsEditor", "BoatsRuntime" }, Found.Where(File => File.PluginName == "Boats").Select(File => File.DeclaredName).Order());
        Assert.Equal(Description, (string?)JsonNode.Parse(File.ReadAllText(Plugin.DescriptorFile))!["Description"]);
    }

    [Theory]
    [InlineData(null)]
    [InlineData("")]
    [InlineData("my-game")]
    [InlineData("2Fast")]
    [InlineData("Harbor\n")]
    [InlineData("../Harbor")]
    public void ANameThatIsNoIdentifierIsRefused(string? Name)
    {
        Assert.Contains("cannot name a C++ class", Assert.Throws<BuildException>(() => CreateMode.CreateProject(Engine, Name, TempDirectory, null)).Message);
        Assert.Empty(Directory.GetFileSystemEntries(TempDirectory));
    }

    [Fact]
    public void ANameInUseIsRefusedWhateverItsCase()
    {
        BuildDirectories Project = CreateHarbor();

        Assert.Contains("is taken", Assert.Throws<BuildException>(() => CreateMode.CreateProject(Engine, "runtime", TempDirectory, null)).Message);
        Assert.Contains("is taken", Assert.Throws<BuildException>(() => CreateMode.CreatePlugin(Project, "networking", null)).Message);

        CreateMode.CreatePlugin(Project, "Boats", null);
        Assert.Contains("is taken", Assert.Throws<BuildException>(() => CreateMode.CreatePlugin(Project, "BOATS", null)).Message);
    }

    [Fact]
    public void WhatIsAlreadyInTheFolderIsLeftAlone()
    {
        string Existing = Path.Combine(TempDirectory, "Harbor", "Notes.txt");
        Directory.CreateDirectory(Path.GetDirectoryName(Existing)!);
        File.WriteAllText(Existing, "mine");

        Assert.Contains("already exists", Assert.Throws<BuildException>(() => CreateHarbor()).Message);
        Assert.Equal(new[] { Existing }, Directory.GetFiles(TempDirectory, "*", SearchOption.AllDirectories));
    }

    [Fact]
    public void AnInstalledEngineStartsProjectsButNoPlugins()
    {
        string Installed = Path.Combine(TempDirectory, "Installed");
        PathUtils.EnsureDirectoryForFile(Path.Combine(Installed, BuildDirectories.InstalledBuildMarker));
        File.WriteAllText(Path.Combine(Installed, BuildDirectories.InstalledBuildMarker), "{}");
        Directory.CreateDirectory(Path.Combine(Installed, "Templates", "Blank"));
        File.WriteAllText(Path.Combine(Installed, "Templates", "Blank", "$PROJECTNAME.lproject"), "{ \"Name\": \"$PROJECTNAME\" }");

        BuildDirectories Directories = BuildDirectories.Discover(Installed, null);
        Assert.True(Directories.bInstalled);
        string ProjectRoot = CreateMode.CreateProject(Directories, "Harbor", TempDirectory, null);
        Assert.True(File.Exists(Path.Combine(ProjectRoot, "Harbor.lproject")));

        BuildDirectories Project = BuildDirectories.Discover(Installed, ProjectRoot);
        Assert.Contains("installed without the source", Assert.Throws<BuildException>(() => CreateMode.CreatePlugin(Project, "Boats", null)).Message);
    }
}
