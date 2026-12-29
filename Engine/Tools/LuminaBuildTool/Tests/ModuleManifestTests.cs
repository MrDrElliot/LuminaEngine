using System.Text.Json;
using System.Text.Json.Nodes;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Graph;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class ModuleManifestTests : IDisposable
{
    private readonly string EngineRoot = Path.Combine(Path.GetTempPath(), $"ModuleManifestTests-{Guid.NewGuid():N}");

    private readonly string HeaderPath;

    public ModuleManifestTests()
    {
        HeaderPath = Path.Combine(EngineRoot, "Engine", "Source", "Runtime", "Module.h");
        Directory.CreateDirectory(Path.GetDirectoryName(HeaderPath)!);
        File.WriteAllText(HeaderPath, "struct A { int X; };");
    }

    public void Dispose()
    {
        Directory.Delete(EngineRoot, recursive: true);
    }

    [Fact]
    public void UnchangedSignatureReusesRecordedBuildIdWithoutReadingHeaders()
    {
        BuildDirectories Directories = BuildDirectories.Discover(EngineRoot, null);
        string FirstId = ModuleManifest.LoadOrHashEngineHeaders(Directories);
        DateTime Stamp = File.GetLastWriteTimeUtc(HeaderPath);

        // Same length and timestamp, so only a content read could notice the edit.
        File.WriteAllText(HeaderPath, "struct A { int Y; };");
        File.SetLastWriteTimeUtc(HeaderPath, Stamp);
        Assert.Equal(FirstId, ModuleManifest.LoadOrHashEngineHeaders(Directories));

        File.SetLastWriteTimeUtc(HeaderPath, Stamp.AddSeconds(1));
        Assert.NotEqual(FirstId, ModuleManifest.LoadOrHashEngineHeaders(Directories));
    }

    [Fact]
    public void AFeatureSwitchChangesTheBuildId()
    {
        BuildTarget Target = new TestTarget("Lumina", EngineRoot).Target;
        Target.Rules.GlobalDefinitions.AddRange(["WITH_TRACY=1", "NDEBUG"]);
        string First = ModuleManifest.ComputeBuildId(Target);

        Target.Rules.GlobalDefinitions.Reverse();
        Assert.Equal(First, ModuleManifest.ComputeBuildId(Target));

        Target.Rules.GlobalDefinitions[1] = "WITH_TRACY=0";
        Assert.NotEqual(First, ModuleManifest.ComputeBuildId(Target));
    }

    [Fact]
    public void OnlyTheModulesThatWereBuiltAreStamped()
    {
        string Binaries = Directory.CreateDirectory(Path.Combine(EngineRoot, "Binaries")).FullName;
        TestTarget Fixture = new("Lumina", EngineRoot);
        BuildModule Runtime = AddImage(Fixture, "Runtime", ModuleBinaryType.SharedLibrary, Binaries);
        BuildModule Editor = AddImage(Fixture, "Editor", ModuleBinaryType.SharedLibrary, Binaries, Runtime);
        BuildModule Program = AddImage(Fixture, "Lumina", ModuleBinaryType.WindowedApplication, Binaries, Editor);
        BuildModule Alone = AddImage(Fixture, "Standalone", ModuleBinaryType.ConsoleApplication, Binaries);

        ModuleManifest.Write(Fixture.Target, "old", _ => true);
        ModuleManifest.Write(Fixture.Target, "new", Module => Module == Runtime);

        string Manifest = File.ReadAllText(ModuleManifest.GetManifestPath(Binaries, Fixture.Target.Rules.OutputSuffix));
        Dictionary<string, string> Stamps = JsonNode.Parse(Manifest)!["Modules"].Deserialize<Dictionary<string, string>>()!;
        Assert.Equal(new Dictionary<string, string> { ["Editor"] = "old", ["Lumina"] = "old", ["Runtime"] = "new" }, Stamps);
        Assert.True(ModuleManifest.IsListed(Fixture.Target, Program));
        Assert.False(ModuleManifest.IsListed(Fixture.Target, Alone));
    }

    private static BuildModule AddImage(TestTarget Fixture, string Name, ModuleBinaryType Type, string Binaries, params BuildModule[] Dependencies)
    {
        BuildModule Module = Fixture.AddModule(Name, Dependencies: Dependencies);
        Module.BinaryType = Type;
        Module.OutputDirectory = Binaries;
        Module.OutputFile = Path.Combine(Binaries, Name + ".bin");
        return Module;
    }
}
