using System.Text;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Toolchain.Windows;

namespace LuminaBuildTool.ProjectFiles.VisualStudio;

public enum SolutionFormat
{
    Sln,
    Slnx,
}

// One entry per project, shared by both formats so they list the same projects in the same order.
internal sealed record SolutionProject(string Name, string RelativePath, Guid Guid, string Folder, bool bManaged, bool bBuildByDefault);

// Lists the generated projects in either solution format.
internal static class SolutionWriter
{
    /// <summary>MSBuild's own platform axis.</summary>
    internal const string PlatformName = "x64";

    private const string ManagedBuildType = "Debug";

    private const string ManagedPlatform = "Any CPU";

    internal static IEnumerable<string> GetPaths(BuildDirectories Directories)
    {
        return Enum.GetValues<SolutionFormat>().Select(Format => GetPath(Directories, Format));
    }

    internal static string GetPath(BuildDirectories Directories, SolutionFormat Format)
    {
        string Name = Directories.ProjectRoot is null ? "Lumina" : Path.GetFileName(Directories.ProjectRoot);
        return Path.Combine(Directories.OutputRoot, Name + (Format == SolutionFormat.Slnx ? ".slnx" : ".sln"));
    }

    internal static List<SolutionProject> Collect(
        IEnumerable<VisualStudioGenerator.GeneratedProject> Projects,
        IReadOnlyList<ScriptProject> ScriptProjects,
        string RulesProjectPath,
        string SolutionDirectory)
    {
        // Neither format has a startup-project field; the IDE picks the first listed, so the startup target goes first.
        List<SolutionProject> Result = Projects
            .OrderByDescending(P => P.bIsStartup)
            .ThenByDescending(P => P.bBuildable)
            .ThenBy(P => P.ProjectName, StringComparer.OrdinalIgnoreCase)
            .Select(P => new SolutionProject(
                P.ProjectName,
                PathUtils.MakeRelativeTo(P.FilePath, SolutionDirectory),
                P.Guid,
                P.SolutionFolder,
                bManaged: false,
                bBuildByDefault: P.bBuildable && P.bBuildByDefault))
            .ToList();

        // Left out of the build, since the engine compiles scripts at run time and an IDE build would race its emit.
        Result.AddRange(ScriptProjects.Select(P => new SolutionProject(
            P.Name + ".Scripts",
            PathUtils.MakeRelativeTo(P.ProjectPath, SolutionDirectory),
            ContentHash.GuidOf("Scripts:" + P.Name),
            P.SolutionFolder,
            bManaged: true,
            bBuildByDefault: false)));

        // Here purely so the IDE resolves Build.cs and Target.cs files, and left out of the build since the tool compiles them.
        if (RulesProjectPath.Length > 0)
        {
            Result.Add(new SolutionProject(
                RulesProjectGenerator.ProjectName,
                PathUtils.MakeRelativeTo(RulesProjectPath, SolutionDirectory),
                ContentHash.GuidOf("Project:" + RulesProjectGenerator.ProjectName),
                string.Empty,
                bManaged: true,
                bBuildByDefault: false));
        }

        return Result;
    }

    // Every level of each nested folder path, in first-use order, so the solution tree resolves.
    private static Dictionary<string, Guid> CollectFolders(IEnumerable<SolutionProject> Projects)
    {
        Dictionary<string, Guid> FolderGuids = new(StringComparer.OrdinalIgnoreCase);

        foreach (SolutionProject Project in Projects)
        {
            string Accumulated = string.Empty;

            foreach (string Segment in Project.Folder.Split('/', StringSplitOptions.RemoveEmptyEntries))
            {
                Accumulated = Accumulated.Length == 0 ? Segment : Accumulated + "/" + Segment;
                FolderGuids.TryAdd(Accumulated, ContentHash.GuidOf("Folder:" + Accumulated));
            }
        }

        return FolderGuids;
    }

    internal static string Build(
        SolutionFormat Format,
        IReadOnlyList<SolutionProject> Projects,
        IReadOnlyList<ProjectConfiguration> Configurations)
    {
        Dictionary<string, Guid> FolderGuids = CollectFolders(Projects);

        return Format == SolutionFormat.Slnx
            ? BuildSlnx(Projects, FolderGuids, Configurations)
            : BuildSln(Projects, FolderGuids, Configurations);
    }

    private static string BuildSln(
        IReadOnlyList<SolutionProject> Projects,
        Dictionary<string, Guid> FolderGuids,
        IReadOnlyList<ProjectConfiguration> Configurations)
    {
        const string VcxProjTypeGuid = "8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942";
        const string FolderTypeGuid = "2150E333-8FDC-42A3-9474-1A3956D46DE8";
        const string CSharpProjTypeGuid = "9A19103F-16F7-4668-BE54-9A1E7A4F7556";

        // The shell picks which IDE opens the solution from these, so a stale version opens one that cannot build it.
        Version IdeVersion = VisualStudioLocator.TryGetIdeVersion() ?? new Version(18, 0, 0, 0);

        StringBuilder Solution = new();
        Solution.AppendLine();
        Solution.AppendLine("Microsoft Visual Studio Solution File, Format Version 12.00");
        Solution.AppendLine($"# Visual Studio Version {IdeVersion.Major}");
        Solution.AppendLine($"VisualStudioVersion = {IdeVersion}");
        Solution.AppendLine("MinimumVisualStudioVersion = 10.0.40219.1");

        foreach ((string FolderPath, Guid FolderGuid) in FolderGuids.OrderBy(P => P.Key, StringComparer.OrdinalIgnoreCase))
        {
            string DisplayName = FolderPath.Split('/').Last();
            Solution.AppendLine($"Project(\"{{{FolderTypeGuid}}}\") = \"{DisplayName}\", \"{DisplayName}\", \"{{{FormatGuid(FolderGuid)}}}\"");
            Solution.AppendLine("EndProject");
        }

        foreach (SolutionProject Project in Projects)
        {
            string TypeGuid = Project.bManaged ? CSharpProjTypeGuid : VcxProjTypeGuid;
            Solution.AppendLine($"Project(\"{{{TypeGuid}}}\") = \"{Project.Name}\", \"{Project.RelativePath}\", \"{{{FormatGuid(Project.Guid)}}}\"");
            Solution.AppendLine("EndProject");
        }

        Solution.AppendLine("Global");
        Solution.AppendLine("\tGlobalSection(SolutionConfigurationPlatforms) = preSolution");

        foreach (ProjectConfiguration Configuration in Configurations)
        {
            Solution.AppendLine($"\t\t{Configuration.DisplayName}|{PlatformName} = {Configuration.DisplayName}|{PlatformName}");
        }

        Solution.AppendLine("\tEndGlobalSection");
        Solution.AppendLine("\tGlobalSection(ProjectConfigurationPlatforms) = postSolution");

        foreach (SolutionProject Project in Projects)
        {
            string ProjectGuid = "{" + FormatGuid(Project.Guid) + "}";

            foreach (ProjectConfiguration Configuration in Configurations)
            {
                string Key = $"{Configuration.DisplayName}|{PlatformName}";
                string ProjectKey = Project.bManaged ? $"{ManagedBuildType}|{ManagedPlatform}" : Key;
                Solution.AppendLine($"\t\t{ProjectGuid}.{Key}.ActiveCfg = {ProjectKey}");

                // Only build-by-default projects get a Build entry; the rest stay individually buildable.
                if (Project.bBuildByDefault)
                {
                    Solution.AppendLine($"\t\t{ProjectGuid}.{Key}.Build.0 = {Key}");
                }
            }
        }

        Solution.AppendLine("\tEndGlobalSection");
        Solution.AppendLine("\tGlobalSection(SolutionProperties) = preSolution");
        Solution.AppendLine("\t\tHideSolutionNode = FALSE");
        Solution.AppendLine("\tEndGlobalSection");
        Solution.AppendLine("\tGlobalSection(NestedProjects) = preSolution");

        foreach ((string FolderPath, Guid FolderGuid) in FolderGuids)
        {
            int Split = FolderPath.LastIndexOf('/');

            if (Split > 0 && FolderGuids.TryGetValue(FolderPath.Substring(0, Split), out Guid ParentGuid))
            {
                Solution.AppendLine($"\t\t{{{FormatGuid(FolderGuid)}}} = {{{FormatGuid(ParentGuid)}}}");
            }
        }

        foreach (SolutionProject Project in Projects)
        {
            if (FolderGuids.TryGetValue(Project.Folder, out Guid FolderGuid))
            {
                Solution.AppendLine($"\t\t{{{FormatGuid(Project.Guid)}}} = {{{FormatGuid(FolderGuid)}}}");
            }
        }

        Solution.AppendLine("\tEndGlobalSection");
        Solution.AppendLine("EndGlobal");

        return Solution.ToString();
    }

    private static string BuildSlnx(
        IReadOnlyList<SolutionProject> Projects,
        Dictionary<string, Guid> FolderGuids,
        IReadOnlyList<ProjectConfiguration> Configurations)
    {
        StringBuilder Xml = new();
        Xml.AppendLine("<Solution>");
        Xml.AppendLine("  <Configurations>");

        foreach (ProjectConfiguration Configuration in Configurations)
        {
            Xml.AppendLine($"""    <BuildType Name="{XmlUtils.Escape(Configuration.DisplayName)}" />""");
        }

        Xml.AppendLine($"""    <Platform Name="{PlatformName}" />""");
        Xml.AppendLine("  </Configurations>");

        // In first-use order, so the folder holding the startup target, and with it that target, is listed first.
        foreach (string FolderPath in FolderGuids.Keys)
        {
            string FolderName = XmlUtils.Escape("/" + FolderPath + "/");
            List<SolutionProject> Members = Projects
                .Where(P => P.Folder.Equals(FolderPath, StringComparison.OrdinalIgnoreCase))
                .ToList();

            if (Members.Count == 0)
            {
                Xml.AppendLine($"""  <Folder Name="{FolderName}" />""");
                continue;
            }

            Xml.AppendLine($"""  <Folder Name="{FolderName}">""");

            foreach (SolutionProject Project in Members)
            {
                AppendSlnxProject(Xml, Project, "    ");
            }

            Xml.AppendLine("  </Folder>");
        }

        foreach (SolutionProject Project in Projects.Where(P => !FolderGuids.ContainsKey(P.Folder)))
        {
            AppendSlnxProject(Xml, Project, "  ");
        }

        Xml.AppendLine("</Solution>");

        return Xml.ToString();
    }

    private static void AppendSlnxProject(StringBuilder Xml, SolutionProject Project, string Indent)
    {
        string Element = $"""{Indent}<Project Path="{XmlUtils.Escape(Project.RelativePath.Replace('\\', '/'))}" Id="{Project.Guid}" """;

        // Solution and project configurations share names, so a built native project needs no mapping.
        if (!Project.bManaged && Project.bBuildByDefault)
        {
            Xml.AppendLine(Element + "/>");
            return;
        }

        Xml.AppendLine(Element.TrimEnd() + ">");

        if (Project.bManaged)
        {
            Xml.AppendLine($"""{Indent}  <BuildType Project="{ManagedBuildType}" />""");
            Xml.AppendLine($"""{Indent}  <Platform Project="{ManagedPlatform}" />""");
        }

        Xml.AppendLine($"""{Indent}  <Build Project="false" />""");
        Xml.AppendLine($"{Indent}</Project>");
    }

    private static string FormatGuid(Guid Value)
    {
        return Value.ToString().ToUpperInvariant();
    }

    /// <summary>Command that reinvokes this tool.</summary>
}
