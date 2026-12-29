using System.Security.Cryptography;
using System.Text;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Graph;
using LuminaBuildTool.Toolchain;
using LuminaBuildTool.Toolchain.Windows;

namespace LuminaBuildTool.ProjectFiles.VisualStudio;

/// <summary>Generates NMake-style vcxproj files plus a solution.</summary>
public sealed class VisualStudioGenerator : IProjectFileGenerator
{
    private readonly IToolchain Toolchain;

    private readonly SolutionFormat Format;

    public VisualStudioGenerator(IToolchain Toolchain, SolutionFormat Format)
    {
        this.Toolchain = Toolchain;
        this.Format = Format;
    }

    public string Name => "VisualStudio";

    public int Generate(
        BuildDirectories Directories,
        IReadOnlyList<ProjectTargetInfo> Targets,
        IReadOnlyList<ProjectConfiguration> Configurations,
        string RulesProjectPath)
    {
        string ProjectsDirectory = Directories.ProjectFilesDirectory;
        PathUtils.EnsureDirectory(ProjectsDirectory);

        int Changed = 0;
        List<GeneratedProject> Projects = new();

        // One buildable project per target, so a solution build never drives one output set from several.
        foreach (ProjectTargetInfo Target in Targets)
        {
            Projects.Add(new GeneratedProject
            {
                ProjectName = Target.TargetName,
                OwningTargetName = Target.TargetName,
                Module = Target.PrimaryVariant.LaunchModule,
                Target = Target,
                FilePath = Path.Combine(ProjectsDirectory, Target.TargetName + ".vcxproj"),
                Guid = ContentHash.GuidOf("Target:" + Target.TargetName),
                SolutionFolder = ResolveTargetSolutionFolder(Directories, Target),
                bBuildable = true,
                // MSBuild only resolves a solution target for a project the configuration builds, which IDE test runs ask for.
                bBuildByDefault = Target.PrimaryVariant.Rules.bBuildByDefault || Target.bIsTestSuite,
                bIsStartup = IsStartupTarget(Directories, Target),
            });
        }

        // Module projects browse only; giving them the build command ran one tool instance per module.
        Dictionary<string, GeneratedProject> ProjectsByModule = new(StringComparer.OrdinalIgnoreCase);

        // A target is named after its launch module, so emitting both would put two projects at the same path.
        HashSet<string> TakenNames = new(Targets.Select(T => T.TargetName), StringComparer.OrdinalIgnoreCase);

        foreach (ProjectTargetInfo Target in Targets)
        {
            foreach (BuildModule Module in Target.PrimaryVariant.Modules)
            {
                if (!TakenNames.Add(Module.Name))
                {
                    continue;
                }

                GeneratedProject Project = new()
                {
                    ProjectName = Module.Name,
                    OwningTargetName = Target.TargetName,
                    Module = Module,
                    Target = Target,
                    FilePath = Path.Combine(ProjectsDirectory, Module.Name + ".vcxproj"),
                    Guid = ContentHash.GuidOf(Module.Name),
                    SolutionFolder = ResolveSolutionFolder(Directories, Module),
                    bBuildable = false,
                };

                ProjectsByModule[Module.Name] = Project;
                Projects.Add(Project);
            }
        }

        foreach (GeneratedProject Project in Projects.OrderBy(P => P.ProjectName, StringComparer.OrdinalIgnoreCase))
        {
            if (PathUtils.WriteFileIfChanged(Project.FilePath, BuildProjectXml(Directories, Project, Configurations)))
            {
                Changed++;
            }

            if (PathUtils.WriteFileIfChanged(Project.FilePath + ".filters", BuildFiltersXml(Project)))
            {
                Changed++;
            }

            if (Project.bBuildable
                && PathUtils.WriteFileIfChanged(Project.FilePath + ".user", BuildUserXml(Directories, Project, Configurations)))
            {
                Changed++;
            }
        }

        // C# script projects join the same solution, so scripts are edited beside the C++ with real IntelliSense.
        BuildPlatform Platform = Targets[0].PrimaryVariant.Info.Platform;
        IReadOnlyList<ScriptProject> ScriptProjects = ScriptProjectGenerator.Discover(Directories, Targets, Platform);

        Changed += ScriptProjectGenerator.EnsureProjectFiles(Directories, ScriptProjects, Platform);

        string SolutionPath = SolutionWriter.GetPath(Directories, Format);
        List<SolutionProject> SolutionProjects = SolutionWriter.Collect(Projects, ScriptProjects, RulesProjectPath, Directories.OutputRoot);

        if (PathUtils.WriteFileIfChanged(SolutionPath, SolutionWriter.Build(Format, SolutionProjects, Configurations)))
        {
            Changed++;
        }

        // Left behind, the other format would open a solution that no longer matches the projects.
        string StaleSolutionPath = SolutionWriter.GetPath(Directories, Format == SolutionFormat.Slnx ? SolutionFormat.Sln : SolutionFormat.Slnx);

        if (File.Exists(StaleSolutionPath))
        {
            File.Delete(StaleSolutionPath);
            Changed++;
        }

        Log.Info(
            "Generated {0} target projects and {1} module projects at '{2}'.",
            Targets.Count,
            ProjectsByModule.Count,
            SolutionPath);

        return Changed;
    }

    internal sealed class GeneratedProject
    {
        public required string ProjectName { get; init; }

        public required string OwningTargetName { get; init; }

        /// <summary>Module whose sources and IntelliSense settings this project shows.</summary>
        public required BuildModule? Module { get; init; }

        /// <summary>Whether building this project actually runs the build tool.</summary>
        public required bool bBuildable { get; init; }

        /// <summary>Whether a whole-solution build includes it.</summary>
        public bool bBuildByDefault { get; init; }

        /// <summary>Whether this is the target the IDE runs by default.</summary>
        public bool bIsStartup { get; init; }

        public required ProjectTargetInfo Target { get; init; }

        public required string FilePath { get; init; }

        public required Guid Guid { get; init; }

        public required string SolutionFolder { get; init; }
    }

    /// <summary>Groups projects as the source tree does, with the game project's own under Games/&lt;Project&gt;.</summary>
    private static string ResolveSolutionFolder(BuildDirectories Directories, BuildModule Module)
    {
        string? GameFolder = ResolveGameFolder(Directories, Module.Rules.ModuleDirectory);

        if (Module.bIsPlugin)
        {
            // A plugin under the project belongs to the project, not beside the engine's.
            return GameFolder is not null
                ? $"{GameFolder}/Plugins/{Module.Rules.PluginName}"
                : "Plugins/" + Module.Rules.PluginName;
        }

        if (GameFolder is not null)
        {
            return GameFolder + "/Source";
        }

        if (PathUtils.IsUnder(Module.Rules.ModuleDirectory, Directories.ThirdPartyDirectory))
        {
            return "ThirdParty";
        }

        if (PathUtils.IsUnder(Module.Rules.ModuleDirectory, Directories.EngineApplicationsDirectory))
        {
            return "Applications";
        }

        return "Engine";
    }

    /// <summary>Whether this is the target the IDE should start with.</summary>
    private static bool IsStartupTarget(BuildDirectories Directories, ProjectTargetInfo Target)
    {
        if (Target.bIsTestSuite)
        {
            return false;
        }

        if (Directories.ProjectRoot is null)
        {
            return Target.PrimaryVariant.Rules.bIsStartupTarget;
        }

        return Directories.IsProjectOwned(Target.PrimaryVariant.Rules.RulesDirectory);
    }

    /// <summary>Solution folder for a target's own project.</summary>
    private static string ResolveTargetSolutionFolder(BuildDirectories Directories, ProjectTargetInfo Target)
    {
        if (Target.bIsTestSuite)
        {
            // Placed by the suite's own sources, since its rules are synthesized and live nowhere in the tree.
            BuildModule? SuiteModule = Target.PrimaryVariant.LaunchModule;
            string? SuiteGameFolder = SuiteModule is null ? null : ResolveGameFolder(Directories, SuiteModule.Rules.ModuleDirectory);
            return (SuiteGameFolder ?? "Engine") + "/Tests";
        }

        string? GameFolder = ResolveGameFolder(Directories, Target.PrimaryVariant.Rules.RulesDirectory);

        return GameFolder is not null ? GameFolder + "/Source" : "Targets";
    }

    /// <summary>"Games/&lt;ProjectName&gt;" when a path belongs to the game project being built, else null.</summary>
    private static string? ResolveGameFolder(BuildDirectories Directories, string Location)
    {
        if (Directories.ProjectRoot is null || !Directories.IsProjectOwned(Location))
        {
            return null;
        }

        return "Games/" + Path.GetFileName(PathUtils.Normalize(Directories.ProjectRoot));
    }

    // vcxproj.

    private string BuildProjectXml(
        BuildDirectories Directories,
        GeneratedProject Project,
        IReadOnlyList<ProjectConfiguration> Configurations)
    {
        BuildModule? Module = Project.Module;

        StringBuilder Xml = new();
        Xml.AppendLine("""<?xml version="1.0" encoding="utf-8"?>""");
        Xml.AppendLine("""<Project DefaultTargets="Build" ToolsVersion="Current" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">""");

        Xml.AppendLine("""  <ItemGroup Label="ProjectConfigurations">""");

        foreach (ProjectConfiguration Configuration in Configurations)
        {
            Xml.AppendLine($"""    <ProjectConfiguration Include="{Configuration.DisplayName}|{SolutionWriter.PlatformName}">""");
            Xml.AppendLine($"      <Configuration>{Configuration.DisplayName}</Configuration>");
            Xml.AppendLine($"      <Platform>{SolutionWriter.PlatformName}</Platform>");
            Xml.AppendLine("    </ProjectConfiguration>");
        }

        Xml.AppendLine("  </ItemGroup>");

        Xml.AppendLine("""  <PropertyGroup Label="Globals">""");
        Xml.AppendLine($"    <ProjectGuid>{{{Project.Guid.ToString().ToUpperInvariant()}}}</ProjectGuid>");
        Xml.AppendLine($"    <RootNamespace>{Escape(Project.ProjectName)}</RootNamespace>");
        Xml.AppendLine("    <Keyword>MakeFileProj</Keyword>");
        Xml.AppendLine("    <WindowsTargetPlatformVersion>10.0</WindowsTargetPlatformVersion>");
        Xml.AppendLine("  </PropertyGroup>");

        Xml.AppendLine("""  <Import Project="$(VCTargetsPath)\Microsoft.Cpp.Default.props" />""");

        foreach (ProjectConfiguration Configuration in Configurations)
        {
            Xml.AppendLine($"""  <PropertyGroup Condition="'$(Configuration)|$(Platform)'=='{Configuration.DisplayName}|{SolutionWriter.PlatformName}'" Label="Configuration">""");
            Xml.AppendLine("    <ConfigurationType>Makefile</ConfigurationType>");
            Xml.AppendLine($"    <PlatformToolset>{Toolchain.ProjectToolsetName}</PlatformToolset>");
            Xml.AppendLine("  </PropertyGroup>");
        }

        Xml.AppendLine("""  <Import Project="$(VCTargetsPath)\Microsoft.Cpp.props" />""");

        string ToolInvocation = BuildToolInvocation(Directories);
        string ToolGuard = BuildToolGuard(Directories) + Environment.NewLine;

        foreach (ProjectConfiguration Configuration in Configurations)
        {
            BuildTarget? Variant = Project.Target.Variants.GetValueOrDefault(Configuration) ?? Project.Target.PrimaryVariant;
            BuildModule? VariantModule = Module is null ? null : Variant.FindModule(Module.Name) ?? Module;

            string CommonArguments =
                $"{Project.OwningTargetName} -Platform={Variant.Info.Platform} "
                + $"-Configuration={Configuration.Configuration} -TargetType={Configuration.Type}";

            Xml.AppendLine($"""  <PropertyGroup Condition="'$(Configuration)|$(Platform)'=='{Configuration.DisplayName}|{SolutionWriter.PlatformName}'">""");

            // MSBuild creates both anyway and would otherwise litter the repo root with an empty x64/<Config>.
            string MsBuildScratch = Path.Combine(
                Directories.ProjectFilesDirectory, "MSBuild", Project.ProjectName, Configuration.DisplayName);

            Xml.AppendLine($"    <OutDir>{Escape(MsBuildScratch)}\\</OutDir>");
            Xml.AppendLine($"    <IntDir>{Escape(MsBuildScratch)}\\</IntDir>");

            // The IDE's up-to-date check knows nothing about what this build reads, so left on it never invokes the tool.
            Xml.AppendLine("    <DisableFastUpToDateCheck>true</DisableFastUpToDateCheck>");

            if (Project.bBuildable)
            {
                Xml.AppendLine($"    <NMakeBuildCommandLine>{Escape($"{ToolGuard}{ToolInvocation} Build {CommonArguments}")}</NMakeBuildCommandLine>");
                Xml.AppendLine($"    <NMakeReBuildCommandLine>{Escape($"{ToolGuard}{ToolInvocation} Build {CommonArguments} -Clean")}</NMakeReBuildCommandLine>");
                Xml.AppendLine($"    <NMakeCleanCommandLine>{Escape($"{ToolGuard}{ToolInvocation} Clean {CommonArguments}")}</NMakeCleanCommandLine>");
            }
            else
            {
                // Source and IntelliSense only, since building this would run a second copy of the same target's build.
                Xml.AppendLine(
                    "    <NMakeBuildCommandLine>"
                    + Escape($"echo {Project.ProjectName} is built as part of the {Project.OwningTargetName} target.")
                    + "</NMakeBuildCommandLine>");
                Xml.AppendLine(
                    "    <NMakeReBuildCommandLine>"
                    + Escape($"echo {Project.ProjectName} is built as part of the {Project.OwningTargetName} target.")
                    + "</NMakeReBuildCommandLine>");
                Xml.AppendLine("    <NMakeCleanCommandLine></NMakeCleanCommandLine>");
            }

            if (VariantModule is not null)
            {
                // Rider makes any project with an NMakeOutput a run configuration, so only targets name one.
                if (Project.bBuildable)
                {
                    Xml.AppendLine($"    <NMakeOutput>{Escape(VariantModule.OutputFile)}</NMakeOutput>");
                }

                Xml.AppendLine($"    <NMakePreprocessorDefinitions>{Escape(string.Join(';', VariantModule.CompileDefinitions))}</NMakePreprocessorDefinitions>");
                Xml.AppendLine($"    <NMakeIncludeSearchPath>{Escape(string.Join(';', VariantModule.AllIncludePaths))}</NMakeIncludeSearchPath>");
                Xml.AppendLine($"    <NMakeForcedIncludes>{Escape(string.Join(';', VariantModule.ForceIncludeFiles))}</NMakeForcedIncludes>");
            }

            // Matches the compile, since USING(flag) expands differently under the legacy preprocessor.
            Xml.AppendLine($"    <AdditionalOptions>/std:{Variant.Rules.CppStandard} /Zc:__cplusplus /Zc:preprocessor</AdditionalOptions>");

            if (Project.bBuildable)
            {
                AppendDebuggerSettings(Xml, Directories, Variant, VariantModule);
            }

            Xml.AppendLine("  </PropertyGroup>");
        }

        AppendSourceItems(Xml, Project);

        Xml.AppendLine("""  <Import Project="$(VCTargetsPath)\Microsoft.Cpp.targets" />""");
        Xml.AppendLine("</Project>");

        return Xml.ToString();
    }

    /// <summary>What the IDE runs for this target.</summary>
    private static void AppendDebuggerSettings(
        StringBuilder Xml,
        BuildDirectories Directories,
        BuildTarget Variant,
        BuildModule? LaunchModule)
    {
        string Command = ResolveDebuggerCommand(Variant, LaunchModule);

        if (Command.Length == 0)
        {
            return;
        }

        string WorkingDirectory = Variant.Rules.DebuggerWorkingDirectory.Length > 0
            ? Variant.Rules.DebuggerWorkingDirectory
            : Directories.EngineRoot;

        Xml.AppendLine($"    <LocalDebuggerCommand>{Escape(Command)}</LocalDebuggerCommand>");
        Xml.AppendLine($"    <LocalDebuggerWorkingDirectory>{Escape(WorkingDirectory)}</LocalDebuggerWorkingDirectory>");

        if (Variant.Rules.DebuggerArguments.Length > 0)
        {
            Xml.AppendLine($"    <LocalDebuggerCommandArguments>{Escape(Variant.Rules.DebuggerArguments)}</LocalDebuggerCommandArguments>");
        }

        // A console app imports its module DLLs at load, and they sit in each owner's Binaries folder rather than beside it.
        if (LaunchModule is not null && LaunchModule.BinaryType == ModuleBinaryType.ConsoleApplication)
        {
            IEnumerable<string> LibraryDirectories = Variant.Modules
                .Where(M => M.BinaryType == ModuleBinaryType.SharedLibrary && M.OutputFile.Length > 0)
                .Select(M => Path.GetDirectoryName(M.OutputFile)!)
                .Distinct(StringComparer.OrdinalIgnoreCase)
                .OrderBy(D => D, StringComparer.OrdinalIgnoreCase);

            Xml.AppendLine($"    <LocalDebuggerEnvironment>{Escape($"PATH={string.Join(';', LibraryDirectories)};$(PATH)")}</LocalDebuggerEnvironment>");
        }

        Xml.AppendLine("    <LocalDebuggerAttach>false</LocalDebuggerAttach>");
        Xml.AppendLine("    <DebuggerFlavor>WindowsLocalDebugger</DebuggerFlavor>");
    }

    private static string ResolveDebuggerCommand(BuildTarget Variant, BuildModule? LaunchModule)
    {
        if (Variant.Rules.DebuggerCommand.Length > 0)
        {
            return Variant.Rules.DebuggerCommand;
        }

        return LaunchModule is not null && LaunchModule.BinaryType.IsExecutable()
            ? LaunchModule.OutputFile
            : string.Empty;
    }

    /// <summary>Debugger settings live in a .user file, which is what Visual Studio and Rider read and write.</summary>
    private static string BuildUserXml(
        BuildDirectories Directories,
        GeneratedProject Project,
        IReadOnlyList<ProjectConfiguration> Configurations)
    {
        StringBuilder Xml = new();
        Xml.AppendLine("""<?xml version="1.0" encoding="utf-8"?>""");
        Xml.AppendLine("""<Project ToolsVersion="Current" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">""");

        foreach (ProjectConfiguration Configuration in Configurations)
        {
            BuildTarget Variant = Project.Target.Variants.GetValueOrDefault(Configuration) ?? Project.Target.PrimaryVariant;
            BuildModule? VariantModule = Project.Module is null
                ? null
                : Variant.FindModule(Project.Module.Name) ?? Project.Module;

            Xml.AppendLine($"""  <PropertyGroup Condition="'$(Configuration)|$(Platform)'=='{Configuration.DisplayName}|{SolutionWriter.PlatformName}'">""");
            AppendDebuggerSettings(Xml, Directories, Variant, VariantModule);
            Xml.AppendLine("  </PropertyGroup>");
        }

        Xml.AppendLine("</Project>");

        return Xml.ToString();
    }

    private static void AppendSourceItems(StringBuilder Xml, GeneratedProject Project)
    {
        BuildModule? Module = Project.Module;

        if (Module is null)
        {
            // A target with no launch module still needs its rules file listed so the project is not empty in the IDE.
            Xml.AppendLine("  <ItemGroup>");
            Xml.AppendLine($"""    <None Include="{Escape(Project.Target.PrimaryVariant.Rules.RulesFile)}" />""");
            Xml.AppendLine("  </ItemGroup>");
            return;
        }

        Xml.AppendLine("  <ItemGroup>");

        foreach (FileItem Source in Module.Sources.CppFiles.Concat(Module.Sources.CFiles).OrderBy(F => F.Location, StringComparer.OrdinalIgnoreCase))
        {
            Xml.AppendLine($"""    <ClCompile Include="{Escape(Source.Location)}" />""");
        }

        Xml.AppendLine("  </ItemGroup>");
        Xml.AppendLine("  <ItemGroup>");

        foreach (FileItem Header in Module.Sources.HeaderFiles.OrderBy(F => F.Location, StringComparer.OrdinalIgnoreCase))
        {
            Xml.AppendLine($"""    <ClInclude Include="{Escape(Header.Location)}" />""");
        }

        Xml.AppendLine("  </ItemGroup>");
        Xml.AppendLine("  <ItemGroup>");

        Xml.AppendLine($"""    <None Include="{Escape(Module.Rules.RulesFile)}" />""");

        foreach (FileItem Resource in Module.Sources.ResourceFiles.OrderBy(F => F.Location, StringComparer.OrdinalIgnoreCase))
        {
            Xml.AppendLine($"""    <None Include="{Escape(Resource.Location)}" />""");
        }

        Xml.AppendLine("  </ItemGroup>");
    }

    // vcxproj.filters, mirroring the on-disk directory layout.

    private static string BuildFiltersXml(GeneratedProject Project)
    {
        BuildModule? Module = Project.Module;

        if (Module is null)
        {
            return """
                <?xml version="1.0" encoding="utf-8"?>
                <Project ToolsVersion="4.0" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">
                </Project>
                """;
        }

        string Root = Module.Rules.ResolveSourceRoot();

        SortedSet<string> Filters = new(StringComparer.OrdinalIgnoreCase);
        List<(string Element, FileItem Item, string Filter)> Entries = new();

        void Add(string Element, IEnumerable<FileItem> Items)
        {
            foreach (FileItem Item in Items)
            {
                string Filter = ResolveFilter(Item, Root);

                if (Filter.Length > 0)
                {
                    // Every ancestor filter must be declared or VS drops the leaf.
                    string Accumulated = string.Empty;

                    foreach (string Segment in Filter.Split('\\', StringSplitOptions.RemoveEmptyEntries))
                    {
                        Accumulated = Accumulated.Length == 0 ? Segment : Accumulated + "\\" + Segment;
                        Filters.Add(Accumulated);
                    }
                }

                Entries.Add((Element, Item, Filter));
            }
        }

        Add("ClCompile", Module.Sources.CppFiles.Concat(Module.Sources.CFiles));
        Add("ClInclude", Module.Sources.HeaderFiles);
        Add("None", Module.Sources.ResourceFiles);

        StringBuilder Xml = new();
        Xml.AppendLine("""<?xml version="1.0" encoding="utf-8"?>""");
        Xml.AppendLine("""<Project ToolsVersion="4.0" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">""");

        Xml.AppendLine("  <ItemGroup>");

        foreach (string Filter in Filters)
        {
            Xml.AppendLine($"""    <Filter Include="{Escape(Filter)}">""");
            Xml.AppendLine($"      <UniqueIdentifier>{{{ContentHash.GuidOf(Project.ProjectName + "/" + Filter).ToString().ToUpperInvariant()}}}</UniqueIdentifier>");
            Xml.AppendLine("    </Filter>");
        }

        Xml.AppendLine("  </ItemGroup>");
        Xml.AppendLine("  <ItemGroup>");

        foreach ((string Element, FileItem Item, string Filter) in Entries.OrderBy(E => E.Item.Location, StringComparer.OrdinalIgnoreCase))
        {
            if (Filter.Length == 0)
            {
                Xml.AppendLine($"""    <{Element} Include="{Escape(Item.Location)}" />""");
                continue;
            }

            Xml.AppendLine($"""    <{Element} Include="{Escape(Item.Location)}">""");
            Xml.AppendLine($"      <Filter>{Escape(Filter)}</Filter>");
            Xml.AppendLine($"    </{Element}>");
        }

        Xml.AppendLine("  </ItemGroup>");
        Xml.AppendLine("</Project>");

        return Xml.ToString();
    }

    private static string ResolveFilter(FileItem Item, string Root)
    {
        string Relative = PathUtils.MakeRelativeTo(Item.Directory, Root);

        if (Relative == "." || Relative.StartsWith("..", StringComparison.Ordinal) || Path.IsPathRooted(Relative))
        {
            return string.Empty;
        }

        return Relative.Replace('/', '\\');
    }

    private static string BuildToolInvocation(BuildDirectories Directories)
    {
        string ToolPath = Environment.ProcessPath ?? string.Empty;
        string Roots = $"-EngineRoot={PathUtils.Quote(Directories.EngineRoot)}";

        if (Directories.ProjectRoot is not null)
        {
            Roots += $" -Project={PathUtils.Quote(Directories.ProjectRoot)}";
        }

        if (ToolPath.EndsWith("dotnet.exe", StringComparison.OrdinalIgnoreCase))
        {
            return $"{PathUtils.Quote(ToolPath)} {PathUtils.Quote(BuildToolAssemblyPath())} {Roots}";
        }

        return $"{PathUtils.Quote(ToolPath)} {Roots}";
    }

    /// <summary>The file whose absence stops a generated project from building anything.</summary>
    private static string BuildToolAssemblyPath()
    {
        string ToolPath = Environment.ProcessPath ?? string.Empty;

        return ToolPath.EndsWith("dotnet.exe", StringComparison.OrdinalIgnoreCase)
            ? System.Reflection.Assembly.GetExecutingAssembly().Location
            : ToolPath;
    }

    /// <summary>Batch prefix that fails an IDE build with something actionable when the build tool is missing.</summary>
    private static string BuildToolGuard(BuildDirectories Directories)
    {
        string ToolPath = BuildToolAssemblyPath();
        string Script = Path.Combine(Directories.EngineRoot, "LuminaBuild.bat");
        string ToolProject = Path.Combine(
            Directories.EngineRoot, "Engine", "Tools", "LuminaBuildTool", "LuminaBuildTool.csproj");

        string Test = $"if not exist \"{ToolPath}\" ";

        // Rebuild first, since a stale tool fails the rules against an API that does not exist yet, and blocks Clean.
        return $"dotnet build \"{ToolProject}\" -v quiet --nologo"
            + Environment.NewLine
            + "if errorlevel 1 echo error: LuminaBuildTool failed to build; the engine tree and the build"
            + " tool are out of step."
            + Environment.NewLine
            + "if errorlevel 1 exit /b 1"
            + Environment.NewLine
            + Test
            + $"echo error: LuminaBuildTool is missing at \"{ToolPath}\"."
            + $" Run \"{Script}\" once to rebuild it, then regenerate project files."
            + Environment.NewLine
            + Test
            + "exit /b 1";
    }

    /// <summary>Stable GUID from a name, so regenerating projects never churns the solution.</summary>
    private static string Escape(string Value)
    {
        return XmlUtils.Escape(Value);
    }
}
