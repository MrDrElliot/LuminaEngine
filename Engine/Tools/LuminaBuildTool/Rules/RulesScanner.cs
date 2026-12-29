using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;

namespace LuminaBuildTool.Rules;

/// <summary>One discovered rules file on disk.</summary>
public sealed class RulesFile
{
    public RulesFile(string Location, RulesFileKind Kind, string? PluginName)
    {
        this.Location = Location;
        this.Kind = Kind;
        this.PluginName = PluginName;
    }

    public string Location { get; }

    public RulesFileKind Kind { get; }

    /// <summary>Owning plugin, or null for engine and project rules.</summary>
    public string? PluginName { get; }

    /// <summary>Declared name, taken from the file name with its suffix removed.</summary>
    public string DeclaredName
    {
        get
        {
            string FileName = Path.GetFileName(Location);
            int Suffix = FileName.IndexOf('.');
            return Suffix > 0 ? FileName.Substring(0, Suffix) : FileName;
        }
    }

    public string Directory => Path.GetDirectoryName(Location)!;

    public override string ToString() => Location;
}

public enum RulesFileKind
{
    Target,
    Module,

    /// <summary>Shared helper code compiled into the rules assembly but never instantiated.</summary>
    Shared,
}

/// <summary>Walks the engine, project and plugin trees collecting rules files.</summary>
public sealed class RulesScanner
{
    private static readonly string[] AlsoIgnored = { ".claude", "node_modules", "External", "CrashDumps", "Logs" };

    private readonly BuildDirectories Directories;

    public RulesScanner(BuildDirectories Directories)
    {
        this.Directories = Directories;
    }

    public List<PluginDescriptor> DiscoveredPlugins { get; } = new();

    public List<RulesFile> Scan()
    {
        List<RulesFile> Results = new();

        ScanTree(Path.Combine(Directories.EngineRoot, "Engine"), PluginName: null, Results);

        if (Directories.ProjectRoot is not null)
        {
            ScanTree(Directories.ProjectRoot, PluginName: null, Results);
        }

        foreach (PluginDescriptor Plugin in DiscoverPlugins())
        {
            DiscoveredPlugins.Add(Plugin);
            ScanTree(Plugin.RootDirectory, Plugin.Name, Results);
        }

        // Later entries win so a project can override an engine module by name.
        Dictionary<string, RulesFile> Deduplicated = new(StringComparer.OrdinalIgnoreCase);
        List<RulesFile> Ordered = new();

        foreach (RulesFile File in Results)
        {
            string Key = File.Kind == RulesFileKind.Shared ? File.Location : $"{File.Kind}:{File.DeclaredName}";

            if (Deduplicated.TryGetValue(Key, out RulesFile? Existing))
            {
                // A plugin's own files come up twice, first with the tree it sits in and then with its name attached.
                if (!string.Equals(File.Location, Existing.Location, StringComparison.OrdinalIgnoreCase))
                {
                    Log.Info("{0} is used in place of {1}", File.Location, Existing.Location);
                }

                Ordered.Remove(Existing);
            }

            Deduplicated[Key] = File;
            Ordered.Add(File);
        }

        return Ordered;
    }

    // One folder per plugin directly under a Plugins folder, since that is all the engine's loader looks at.
    private List<PluginDescriptor> DiscoverPlugins()
    {
        List<PluginDescriptor> Plugins = new();

        foreach (string Root in EnumeratePluginRoots())
        {
            if (!System.IO.Directory.Exists(Root))
            {
                continue;
            }

            foreach (string PluginRoot in System.IO.Directory.GetDirectories(Root).Order(StringComparer.OrdinalIgnoreCase))
            {
                if (FindDescriptor(PluginRoot) is not string DescriptorFile)
                {
                    continue;
                }

                PluginDescriptor Plugin = PluginDescriptor.Load(DescriptorFile);

                if (Plugins.Find(Known => string.Equals(Known.Name, Plugin.Name, StringComparison.OrdinalIgnoreCase)) is PluginDescriptor Taken)
                {
                    throw new BuildException(
                        $"Two plugins are named '{Plugin.Name}', '{Taken.DescriptorFile}' and '{Plugin.DescriptorFile}', and the engine would load only the first. Rename or remove one.");
                }

                Plugins.Add(Plugin);
            }
        }

        return Plugins;
    }

    // The one named after its folder wins, as in the engine's loader.
    private static string? FindDescriptor(string PluginRoot)
    {
        string Conventional = Path.Combine(PluginRoot, Path.GetFileName(PluginRoot) + ".lplugin");

        return File.Exists(Conventional)
            ? Conventional
            : System.IO.Directory.GetFiles(PluginRoot, "*.lplugin").Order(StringComparer.OrdinalIgnoreCase).FirstOrDefault();
    }

    private IEnumerable<string> EnumeratePluginRoots()
    {
        yield return Directories.EnginePluginsDirectory;

        if (Directories.ProjectRoot is not null)
        {
            yield return Directories.ProjectPluginsDirectory;
        }
    }

    private void ScanTree(string Root, string? PluginName, List<RulesFile> Results)
    {
        if (!System.IO.Directory.Exists(Root))
        {
            return;
        }

        foreach (string Candidate in System.IO.Directory.EnumerateFiles(Root, "*.cs", SearchOption.AllDirectories))
        {
            if (GeneratedDirectories.HoldsFile(Candidate, Root, AlsoIgnored))
            {
                continue;
            }

            RulesFileKind? Kind = ClassifyFile(Candidate);

            if (Kind is not null)
            {
                Results.Add(new RulesFile(PathUtils.Normalize(Candidate), Kind.Value, PluginName));
            }
        }
    }

    private static RulesFileKind? ClassifyFile(string FilePath)
    {
        string FileName = Path.GetFileName(FilePath);

        if (FileName.EndsWith(".Target.cs", StringComparison.OrdinalIgnoreCase))
        {
            return RulesFileKind.Target;
        }

        if (FileName.EndsWith(".Build.cs", StringComparison.OrdinalIgnoreCase))
        {
            return RulesFileKind.Module;
        }

        if (FileName.EndsWith(".BuildRules.cs", StringComparison.OrdinalIgnoreCase))
        {
            return RulesFileKind.Shared;
        }

        return null;
    }
}
