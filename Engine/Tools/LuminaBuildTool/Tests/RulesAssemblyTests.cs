using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Graph;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class RulesAssemblyTests : IDisposable
{
    private readonly string EngineRoot = Directory.CreateTempSubdirectory("RulesAssemblyTests").FullName;

    private string CachedAssembly => Path.Combine(EngineRoot, "Intermediates", "BuildTool", "Rules", "LuminaRules.dll");

    public RulesAssemblyTests()
    {
        Directory.CreateDirectory(Path.Combine(EngineRoot, "Engine", "Source", "Runtime"));
    }

    public void Dispose() => Directory.Delete(EngineRoot, recursive: true);

    private void WriteModule(string Name, string Dependency = "")
    {
        string Line = Dependency.Length > 0 ? $"PrivateDependencyModuleNames.Add(\"{Dependency}\");" : string.Empty;
        WriteRules($"Engine/Source/{Name}/{Name}.Build.cs", $"public class {Name} : ModuleRules {{ public {Name}(TargetInfo Target) : base(Target) {{ {Line} }} }}");
        File.WriteAllText(Path.Combine(EngineRoot, "Engine", "Source", Name, Name + ".h"), "#pragma once\n");
    }

    private void WriteTarget(string Name, string LaunchModule)
    {
        WriteRules($"Engine/Source/{Name}.Target.cs", $"public class {Name}Target : TargetRules {{ public {Name}Target(TargetInfo Target) : base(Target) {{ LaunchModuleName = \"{LaunchModule}\"; }} }}");
    }

    private void WriteRules(string RelativePath, string Declaration)
    {
        string FilePath = Path.Combine(EngineRoot, RelativePath);
        Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
        File.WriteAllText(FilePath, "using LuminaBuildTool.Configuration;\n" + Declaration);
    }

    private BuildDirectories Directories => BuildDirectories.Discover(EngineRoot, null);

    [Fact]
    public void ADamagedCacheIsCompiledAgain()
    {
        WriteModule("Water");
        RulesAssembly.Create(Directories, bForceRecompile: false);

        File.WriteAllBytes(CachedAssembly, File.ReadAllBytes(CachedAssembly)[..200]);

        Assert.True(RulesAssembly.Create(Directories, bForceRecompile: false).HasModule("Water"));
        Assert.True(new FileInfo(CachedAssembly).Length > 200);
    }

    private ModuleRules CreatePluginModule(string Constructor)
    {
        string Root = Path.Combine(EngineRoot, "Engine", "Plugins", "Water");
        Directory.CreateDirectory(Root);
        File.WriteAllText(Path.Combine(Root, "Water.lplugin"), """{ "Name": "Water", "Modules": [ { "Name": "WaterTools", "Type": "Editor" } ] }""");
        WriteRules("Engine/Plugins/Water/Source/WaterTools/WaterTools.Build.cs",
            $"public class WaterTools : ModuleRules {{ public WaterTools(TargetInfo Target) : base(Target) {{ {Constructor} }} }}");
        TargetInfo Info = new("Game", TargetType.Editor, BuildPlatformRegistry.HostPlatform, BuildConfiguration.Development, Directories);
        return RulesAssembly.Create(Directories, bForceRecompile: false).CreateModuleRules("WaterTools", Info);
    }

    [Fact]
    public void APluginModuleTakesItsHostTypeFromTheDescriptor()
    {
        Assert.Equal(ModuleHostType.Editor, CreatePluginModule("if (HostType == ModuleHostType.Editor) PrivateDefinitions.Add(\"SEEN\");").HostType);
    }

    [Fact]
    public void ABuildFileThatContradictsTheDescriptorIsRefused()
    {
        BuildException Failed = Assert.Throws<BuildException>(() => CreatePluginModule("HostType = ModuleHostType.Runtime;"));

        Assert.Contains("lists WaterTools as Editor", Failed.Message);
    }

    [Fact]
    public void AModuleCycleNamesEveryModuleOnIt()
    {
        WriteModule("Water", "Boats");
        WriteModule("Boats", "Harbor");
        WriteModule("Harbor", "Water");
        WriteTarget("Game", "Water");
        RulesAssembly Assembly = RulesAssembly.Create(Directories, bForceRecompile: false);
        TargetInfo Info = new("Game", TargetType.Editor, BuildPlatformRegistry.HostPlatform, BuildConfiguration.Development, Directories);

        BuildException Failed = Assert.Throws<BuildException>(() => new TargetAssembler(Assembly, Directories, BuildPlatformRegistry.Get(Info.Platform)).Assemble("Game", Info));

        Assert.Contains("Water -> Boats -> Harbor -> Water", Failed.Message);
    }
}
