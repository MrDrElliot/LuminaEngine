using System.Text;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;

namespace LuminaBuildTool.ProjectFiles;

public sealed class ScriptProject
{
    public required string Name { get; init; }

    public required string ScriptsDirectory { get; init; }

    public required string ProjectPath { get; init; }

    public required string SolutionFolder { get; init; }

    public required string OutputPath { get; init; }

    public required string IntermediateOutputPath { get; init; }

    public required IReadOnlyList<string> Dependencies { get; init; }

    // The half compiled from Scripts/Editor, which the editor alone loads and which may use the compiler LuminaSharp ships.
    public bool bEditorOnly { get; init; }
}

public static class ScriptProjectGenerator
{
    public const string ProjectSuffix = ".Scripts.csproj";

    // Match kEditorScriptFolder and kEditorUnitSuffix in ScriptUnits.h.
    private const string EditorFolder = "Editor";
    private const string EditorSuffix = ".Editor";

    // Mirrors BuildScriptUnits in DotNetHost.cpp, every enabled plugin, the game, the engine library.
    public static IReadOnlyList<ScriptProject> Discover(
        BuildDirectories Directories,
        IReadOnlyList<ProjectTargetInfo> Targets,
        BuildPlatform Platform)
    {
        List<ScriptProject> Discovered = new();
        List<string> PluginsWithScripts = new();

        // Projects of EditorOnly plugins, which the game's own scripts must not see since a package leaves them out.
        List<string> EditorPlugins = new();

        // A standalone tool loads no scripts, and the Reflector's target enables every plugin to build their generators.
        IEnumerable<PluginDescriptor> Plugins = Targets
            .Where(Target => Target.PrimaryVariant.Rules.Type != TargetType.Program)
            .SelectMany(Target => Target.PrimaryVariant.EnabledPlugins)
            .DistinctBy(Plugin => Plugin.Name, StringComparer.OrdinalIgnoreCase)
            .OrderBy(Plugin => Plugin.Name, StringComparer.OrdinalIgnoreCase);

        foreach (PluginDescriptor Plugin in Plugins)
        {
            string ScriptsDirectory = Path.Combine(Plugin.RootDirectory, "Scripts");

            if (!Directory.Exists(ScriptsDirectory))
            {
                continue;
            }

            bool bUnderProject = Directories.IsProjectOwned(Plugin.RootDirectory);
            List<string> Dependencies = Plugin.Dependencies.Select(Dependency => Dependency.Name).ToList();

            ScriptProject Project = new()
            {
                Name = Plugin.Name,
                ScriptsDirectory = PathUtils.Normalize(ScriptsDirectory),
                ProjectPath = MakeProjectPath(ScriptsDirectory, Plugin.Name),
                SolutionFolder = bUnderProject
                    ? $"{ResolveGameFolder(Directories)}/Plugins/{Plugin.Name}"
                    : "Plugins/" + Plugin.Name,
                OutputPath = PathUtils.Combine(Plugin.RootDirectory, "Binaries/DotNet") + "/",
                IntermediateOutputPath = PathUtils.Combine(Plugin.RootDirectory, "Intermediates/DotNet", Plugin.Name) + "/",
                Dependencies = Plugin.EditorOnly
                    ? Dependencies.Concat(Dependencies.Select(Dependency => Dependency + EditorSuffix)).ToList()
                    : Dependencies,
                bEditorOnly = Plugin.EditorOnly,
            };

            if (Plugin.EditorOnly)
            {
                Discovered.Add(Project);
                EditorPlugins.Add(Plugin.Name);
                continue;
            }

            AddWithEditorHalf(Discovered, Project, Array.Empty<string>());
            PluginsWithScripts.Add(Plugin.Name);
        }

        if (Directories.ProjectRoot is not null)
        {
            string ScriptsDirectory = Path.Combine(Directories.ProjectRoot, "Game", "Scripts");

            if (Directory.Exists(ScriptsDirectory))
            {
                AddWithEditorHalf(Discovered, new ScriptProject
                {
                    Name = "Game",
                    ScriptsDirectory = PathUtils.Normalize(ScriptsDirectory),
                    ProjectPath = MakeProjectPath(ScriptsDirectory, "Game"),
                    SolutionFolder = ResolveGameFolder(Directories) + "/Scripts",
                    OutputPath = PathUtils.Combine(Directories.ProjectRoot, "Binaries/DotNet") + "/",
                    IntermediateOutputPath = PathUtils.Combine(Directories.ProjectRoot, "Intermediates/DotNet/Game") + "/",
                    Dependencies = PluginsWithScripts,
                }, EditorPlugins);
            }
        }

        string EngineScriptsDirectory = Path.Combine(Directories.EngineRoot, "Engine", "Resources", "Scripts");

        if (Directory.Exists(EngineScriptsDirectory))
        {
            // Engine scripts are emitted beside the editor executable, not under an Engine/Binaries/DotNet root.
            string EngineDotNet = PathUtils.Combine(EngineBinariesDirectory(Directories, Platform), "DotNet");

            AddWithEditorHalf(Discovered, new ScriptProject
            {
                Name = "Engine",
                ScriptsDirectory = PathUtils.Normalize(EngineScriptsDirectory),
                ProjectPath = MakeProjectPath(EngineScriptsDirectory, "Engine"),
                SolutionFolder = "Engine/Scripts",
                OutputPath = EngineDotNet + "/",
                IntermediateOutputPath = PathUtils.Combine(EngineDotNet, "obj/Engine") + "/",
                Dependencies = Array.Empty<string>(),
            }, Array.Empty<string>());
        }

        return Discovered;
    }

    // Where a module's generated bindings go under a Scripts folder. An editor module's join the editor half, so no package compiles types its modules lack.
    public static string BindingsDirectory(string ScriptsDirectory, bool bEditorModule)
    {
        return bEditorModule
            ? Path.Combine(ScriptsDirectory, EditorFolder, "Generated")
            : Path.Combine(ScriptsDirectory, "Generated");
    }

    // Mirrors AddUnitWithEditorHalf in ScriptUnits.cpp, the editor project seeing its own unit, what that sees, and their editor halves.
    private static void AddWithEditorHalf(List<ScriptProject> Discovered, ScriptProject Project, IReadOnlyList<string> EditorOnlyDependencies)
    {
        Discovered.Add(Project);

        string EditorDirectory = Path.Combine(Project.ScriptsDirectory, EditorFolder);
        if (!Directory.Exists(EditorDirectory))
        {
            return;
        }

        string Name = Project.Name + EditorSuffix;
        Discovered.Add(new ScriptProject
        {
            Name = Name,
            ScriptsDirectory = PathUtils.Normalize(EditorDirectory),
            ProjectPath = MakeProjectPath(EditorDirectory, Name),
            SolutionFolder = Project.SolutionFolder,
            OutputPath = Project.OutputPath,
            IntermediateOutputPath = Project.IntermediateOutputPath.TrimEnd('/') + EditorSuffix + "/",
            Dependencies = Project.Dependencies
                .Concat(Project.Dependencies.Select(Dependency => Dependency + EditorSuffix))
                .Append(Project.Name)
                .Concat(EditorOnlyDependencies)
                .ToList(),
            bEditorOnly = true,
        });
    }

    // Bootstrap only, since the editor owns these files and rewrites them on load, so an existing one is left alone.
    public static int EnsureProjectFiles(
        BuildDirectories Directories,
        IReadOnlyList<ScriptProject> ScriptProjects,
        BuildPlatform Platform)
    {
        int Written = 0;

        foreach (ScriptProject Project in ScriptProjects)
        {
            if (File.Exists(Project.ProjectPath))
            {
                continue;
            }

            if (PathUtils.WriteFileIfChanged(Project.ProjectPath, BuildCsprojXml(Directories, Project, ScriptProjects, Platform), bByteOrderMark: false))
            {
                Written++;
            }
        }

        return Written;
    }

    internal static string BuildCsprojXml(
        BuildDirectories Directories,
        ScriptProject Project,
        IReadOnlyList<ScriptProject> AllProjects,
        BuildPlatform Platform)
    {
        string LuminaSharp = PathUtils.Combine(
            EngineBinariesDirectory(Directories, Platform), "DotNet/Managed/LuminaSharp.dll");

        StringBuilder Xml = new();
        Xml.AppendLine("""<Project Sdk="Microsoft.NET.Sdk">""");
        Xml.AppendLine();
        Xml.AppendLine("  <!-- Generated for IDE IntelliSense only; the engine compiles these scripts at run time. -->");
        Xml.AppendLine();
        Xml.AppendLine("  <PropertyGroup>");
        Xml.AppendLine("    <TargetFramework>net10.0</TargetFramework>");
        Xml.AppendLine("    <Nullable>enable</Nullable>");
        Xml.AppendLine("    <ImplicitUsings>disable</ImplicitUsings>");
        Xml.AppendLine("    <EnableDefaultItems>true</EnableDefaultItems>");
        Xml.AppendLine("    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>");
        Xml.AppendLine($"    <AssemblyName>{Escape(Project.Name)}</AssemblyName>");
        Xml.AppendLine("    <AppendTargetFrameworkToOutputPath>false</AppendTargetFrameworkToOutputPath>");
        Xml.AppendLine($"    <OutputPath>{Escape(Project.OutputPath)}</OutputPath>");
        Xml.AppendLine($"    <IntermediateOutputPath>{Escape(Project.IntermediateOutputPath)}</IntermediateOutputPath>");
        Xml.AppendLine("  </PropertyGroup>");
        Xml.AppendLine();
        Xml.AppendLine("  <ItemGroup>");
        Xml.AppendLine("""    <Reference Include="LuminaSharp">""");
        Xml.AppendLine($"      <HintPath>{Escape(LuminaSharp)}</HintPath>");
        // The runtime pins scripts to the engine's own LuminaSharp, so an IDE build copying it and Roslyn into the output only leaves a stale copy behind.
        Xml.AppendLine("      <Private>false</Private>");
        Xml.AppendLine("    </Reference>");

        // The generator the runtime compile loads; without it partial NativeCall bodies are missing.
        string Generators = PathUtils.Combine(Path.GetDirectoryName(LuminaSharp)!, "LuminaSharp.Generators.dll");
        Xml.AppendLine($"""    <Analyzer Include="{Escape(Generators)}" />""");

        if (Project.bEditorOnly)
        {
            foreach (string Tooling in new[] { "Microsoft.CodeAnalysis", "Microsoft.CodeAnalysis.CSharp" })
            {
                Xml.AppendLine($"""    <Reference Include="{Tooling}">""");
                Xml.AppendLine($"      <HintPath>{Escape(PathUtils.Combine(Path.GetDirectoryName(LuminaSharp)!, Tooling + ".dll"))}</HintPath>");
                Xml.AppendLine("      <Private>false</Private>");
                Xml.AppendLine("    </Reference>");
            }
        }
        else
        {
            // The editor half has a project of its own in that folder.
            Xml.AppendLine($"""    <Compile Remove="{EditorFolder}/**" />""");
        }
        Xml.AppendLine("  </ItemGroup>");

        List<ScriptProject> References = Project.Dependencies
            .Select(Name => AllProjects.FirstOrDefault(P => string.Equals(P.Name, Name, StringComparison.OrdinalIgnoreCase)))
            .Where(Dependency => Dependency is not null)
            .Select(Dependency => Dependency!)
            .ToList();

        if (References.Count > 0)
        {
            Xml.AppendLine();
            Xml.AppendLine("  <ItemGroup>");

            foreach (ScriptProject Reference in References)
            {
                Xml.AppendLine($"""    <ProjectReference Include="{Escape(Reference.ProjectPath)}" />""");
            }

            Xml.AppendLine("  </ItemGroup>");
        }

        Xml.AppendLine();
        Xml.AppendLine("</Project>");

        return Xml.ToString();
    }

    private static string MakeProjectPath(string ScriptsDirectory, string Name)
    {
        return PathUtils.Normalize(Path.Combine(ScriptsDirectory, Name + ProjectSuffix));
    }

    private static string EngineBinariesDirectory(BuildDirectories Directories, BuildPlatform Platform)
    {
        return PathUtils.Combine(Directories.EngineRoot, "Binaries", Platform.GetOutputDirectoryName());
    }

    private static string ResolveGameFolder(BuildDirectories Directories)
    {
        return "Games/" + Path.GetFileName(PathUtils.Normalize(Directories.ProjectRoot!));
    }

    private static string Escape(string Value)
    {
        return XmlUtils.Escape(Value);
    }
}
