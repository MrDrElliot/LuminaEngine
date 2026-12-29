using System.Text.Json.Nodes;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Modes;
using LuminaBuildTool.Rules;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class StageGameModeTests : IDisposable
{
    private readonly string TempDirectory = Directory.CreateTempSubdirectory("StageGameModeTests").FullName;

    private readonly BuildDirectories Engine = BuildDirectories.Discover(null, null);

    public void Dispose()
    {
        Directory.Delete(TempDirectory, recursive: true);
    }

    // Harbor has a plugin of its own, Boats, and turns on whichever engine plugins are named.
    private string[] Collect(BuildPlatform Platform, BuildConfiguration Configuration, params string[] EnabledPlugins)
    {
        string ProjectRoot = CreateMode.CreateProject(Engine, "Harbor", TempDirectory, null);
        BuildDirectories Project = BuildDirectories.Discover(Engine.EngineRoot, ProjectRoot);
        CreateMode.CreatePlugin(Project, "Boats", null);

        string ProjectFile = EngineAssociation.FindProjectFile(ProjectRoot)!;
        JsonNode Descriptor = JsonNode.Parse(File.ReadAllText(ProjectFile))!;
        Descriptor["Plugins"] = new JsonArray(EnabledPlugins.Select(Name => (JsonNode)new JsonObject { ["Name"] = Name, ["Enabled"] = true }).ToArray());
        File.WriteAllText(ProjectFile, Descriptor.ToJsonString());

        BuildOptions Options = BuildOptions.Load(Project, new CommandLine([]));
        TargetInfo Info = new("Harbor", TargetType.Game, Platform, Configuration, Project, Options);
        string Package = Path.Combine(TempDirectory, "Package");

        return StageGameMode.CollectFiles(RulesAssembly.Create(Project, bForceRecompile: false), Info, Path.Combine(Package, "Harbor.exe"), Path.Combine(Package, "Harbor_Data"))
            .Select(File => Path.GetRelativePath(Package, File.Destination).Replace('\\', '/'))
            .ToArray();
    }

    [Fact]
    public void AShippingGameHoldsOnlyTheLibrariesItsOwnPluginsLoad()
    {
        string[] Files = Collect(BuildPlatform.Windows64, BuildConfiguration.Shipping);

        Assert.Contains("Harbor.exe", Files);
        Assert.Contains("vcruntime140.dll", Files);
        Assert.Contains("Harbor_Data/Plugins/slang.dll", Files);
        Assert.Contains("Harbor_Data/Engine/Plugins/Boats/Boats.lplugin", Files);
        Assert.DoesNotContain("Harbor_Data/Engine/Plugins/MCP/MCP.lplugin", Files);
        Assert.All(Files.Where(File => File.StartsWith("Harbor_Data/Plugins/")), File => Assert.StartsWith("Harbor_Data/Plugins/slang", File));
    }

    [Fact]
    public void APluginTheProjectTurnsOnBringsItsLibrary()
    {
        Assert.Contains("Harbor_Data/Plugins/nvngx_dlss.dll", Collect(BuildPlatform.Windows64, BuildConfiguration.Shipping, "DLSS"));
    }

    [Fact]
    public void ADevelopmentGameHoldsEachModuleWhereItIsLoadedFrom()
    {
        string[] Files = Collect(BuildPlatform.Windows64, BuildConfiguration.Development);

        Assert.Contains("Harbor.exe", Files);
        Assert.Contains("Runtime-Development.dll", Files);
        Assert.Contains("Harbor-Development.dll", Files);
        Assert.Contains("slang.dll", Files);
        Assert.Contains("Harbor_Data/Engine/Plugins/Boats/Binaries/Windows64/BoatsRuntime-Development.dll", Files);
        Assert.DoesNotContain(Files, File => File.Contains("Editor") || File.Contains("BugSplat") || File.Contains("libclang"));
        Assert.Equal(Files.Length, Files.Distinct(StringComparer.OrdinalIgnoreCase).Count());
    }

    [Fact]
    public void ALinuxGameKeepsItsLibrariesBesideIt()
    {
        string[] Files = Collect(BuildPlatform.Linux64, BuildConfiguration.Shipping);

        Assert.Contains(Files, File => File.StartsWith("libslang"));
        Assert.DoesNotContain(Files, File => File.EndsWith(".dll") || File.StartsWith("Harbor_Data/Plugins/"));
    }
}
