using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.RegularExpressions;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;

namespace LuminaBuildTool.Modes;

// Fills in a new project or plugin from the engine's templates, then writes the solution that builds it.
public static class CreateMode
{
    private const int LongestName = 64;

    public static async Task<int> RunProjectAsync(CommandLine Arguments, BuildDirectories Directories, CancellationToken Cancellation)
    {
        if (Directories.ProjectRoot is not null)
        {
            throw new BuildException("CreateProject starts a new project, so it takes the folder to put it in as -Location rather than -Project.");
        }

        string Location = Path.GetFullPath(Arguments.GetString("Location", Directory.GetCurrentDirectory()));
        string ProjectRoot = CreateProject(Directories, Arguments.GetPositional(1), Location, Arguments.GetString("Description"));

        return await PrepareAsync(Arguments, Directories, ProjectRoot, Cancellation).ConfigureAwait(false);
    }

    public static async Task<int> RunPluginAsync(CommandLine Arguments, BuildDirectories Directories, CancellationToken Cancellation)
    {
        CreatePlugin(Directories, Arguments.GetPositional(1), Arguments.GetString("Description"));

        return await PrepareAsync(Arguments, Directories, Directories.ProjectRoot!, Cancellation).ConfigureAwait(false);
    }

    internal static string CreateProject(BuildDirectories Directories, string? RequestedName, string Location, string? Description)
    {
        string Name = CheckName(Directories, RequestedName, "");
        if (!Directory.Exists(Location))
        {
            throw new BuildException($"The folder '{Location}' does not exist.");
        }

        string ProjectRoot = Path.Combine(Location, Name);
        CopyTemplate(Directories, "Blank", ProjectRoot, new()
        {
            ["$PROJECTNAME"] = Name,
            ["$PROJECTNAMEUPPER"] = Name.ToUpperInvariant(),
            ["$PROJECTGUID"] = Guid.NewGuid().ToString("B").ToUpperInvariant(),
            ["$PROJECTDESCRIPTION"] = string.IsNullOrWhiteSpace(Description) ? "A Lumina game project" : Description,
        });

        Log.Info("Created project {0} in {1}", Name, ProjectRoot);
        return ProjectRoot;
    }

    internal static string CreatePlugin(BuildDirectories Directories, string? RequestedName, string? Description)
    {
        if (Directories.ProjectRoot is null)
        {
            throw new BuildException("CreatePlugin adds a plugin to a project, so it needs -Project=<path>.");
        }
        if (Directories.bInstalled)
        {
            throw new BuildException("A plugin is C++ code, and this engine was installed without the source to build it.");
        }

        string Name = CheckName(Directories, RequestedName, "Runtime", "Editor");
        string PluginRoot = Path.Combine(Directories.ProjectPluginsDirectory, Name);
        CopyTemplate(Directories, "Plugin", PluginRoot, new()
        {
            ["$PLUGINNAME"] = Name,
            ["$PLUGINDESCRIPTION"] = string.IsNullOrWhiteSpace(Description) ? "A Lumina plugin" : Description,
            ["$RUNTIMEMODULE"] = Name + "Runtime",
            ["$RUNTIMEMODULEUPPER"] = Name.ToUpperInvariant() + "RUNTIME",
            ["$EDITORMODULE"] = Name + "Editor",
            ["$EDITORMODULEUPPER"] = Name.ToUpperInvariant() + "EDITOR",
        });

        Log.Info("Created plugin {0} in {1}", Name, PluginRoot);
        return PluginRoot;
    }

    // The name becomes a folder, C++ and C# classes, and one module for each suffix.
    private static string CheckName(BuildDirectories Directories, string? Name, params string[] Suffixes)
    {
        if (Name is null || Name.Length > LongestName || !Regex.IsMatch(Name, @"^[A-Za-z_][A-Za-z0-9_]*\z"))
        {
            throw new BuildException($"'{Name}' cannot name a C++ class. Use up to {LongestName} letters, digits and underscores, starting with a letter.");
        }

        RulesScanner Scanner = new(Directories);
        foreach (RulesFile File in Scanner.Scan().Where(File => File.Kind != RulesFileKind.Shared))
        {
            if (Suffixes.Any(Suffix => string.Equals(Name + Suffix, File.DeclaredName, StringComparison.OrdinalIgnoreCase)))
            {
                throw new BuildException($"'{Name}' is taken, since '{File.Location}' already uses the name {File.DeclaredName}.");
            }
        }

        if (Scanner.DiscoveredPlugins.Find(Plugin => string.Equals(Plugin.Name, Name, StringComparison.OrdinalIgnoreCase)) is PluginDescriptor Taken)
        {
            throw new BuildException($"'{Name}' is taken by the plugin at '{Taken.DescriptorFile}'.");
        }

        return Name;
    }

    // Tokens stand in file and folder names as well as in the text.
    private static void CopyTemplate(BuildDirectories Directories, string TemplateName, string Destination, Dictionary<string, string> Tokens)
    {
        string Template = Path.Combine(Directories.EngineRoot, "Templates", TemplateName);
        if (!Directory.Exists(Template))
        {
            throw new BuildException($"The template '{Template}' is missing from this engine.");
        }
        if (File.Exists(Destination) || (Directory.Exists(Destination) && Directory.EnumerateFileSystemEntries(Destination).Any()))
        {
            throw new BuildException($"'{Destination}' already exists and is not empty.");
        }

        // Longest first, since one token can start another.
        Regex Pattern = new(string.Join('|', Tokens.Keys.OrderByDescending(Token => Token.Length).Select(Regex.Escape)));

        try
        {
            foreach (string Source in Directory.EnumerateFiles(Template, "*", SearchOption.AllDirectories))
            {
                string Written = Path.Combine(Destination, Pattern.Replace(Path.GetRelativePath(Template, Source), Found => Tokens[Found.Value]));
                bool bJson = Path.GetExtension(Source) is ".lproject" or ".lplugin" or ".json";

                // Latin1 maps every byte to one character and back, which keeps whatever encoding the template file is in.
                string Text = Pattern.Replace(Encoding.Latin1.GetString(File.ReadAllBytes(Source)), Found =>
                {
                    string Value = Tokens[Found.Value];
                    return Encoding.Latin1.GetString(Encoding.UTF8.GetBytes(
                        bJson ? JsonEncodedText.Encode(Value, JavaScriptEncoder.UnsafeRelaxedJsonEscaping).Value : Value));
                });

                PathUtils.EnsureDirectoryForFile(Written);
                File.WriteAllBytes(Written, Encoding.Latin1.GetBytes(Text));

                // GenerateProject.sh has to stay executable.
                if (!OperatingSystem.IsWindows())
                {
                    File.SetUnixFileMode(Written, File.GetUnixFileMode(Source) | UnixFileMode.UserWrite);
                }
            }
        }
        catch (Exception Ex) when (Ex is IOException or UnauthorizedAccessException)
        {
            // It was missing or empty before, and a partial copy would only block the next try.
            PathUtils.TryDeleteDirectory(Destination);
            throw new BuildException($"'{Destination}' could not be written: {Ex.Message}");
        }
    }

    private static async Task<int> PrepareAsync(CommandLine Arguments, BuildDirectories Directories, string ProjectRoot, CancellationToken Cancellation)
    {
        // Its projects hold scripts and content, so there is nothing to build.
        if (Directories.bInstalled)
        {
            return 0;
        }

        BuildDirectories ProjectDirectories = BuildDirectories.Discover(Directories.EngineRoot, ProjectRoot);
        RulesAssembly Assembly = RulesAssembly.Create(ProjectDirectories, bForceRecompile: false);
        ProjectFilesMode.Generate(Arguments, ProjectDirectories, Assembly);

        if (!Arguments.HasFlag("Build"))
        {
            return 0;
        }

        (string TargetName, BuildDirectories TargetDirectories) = OpenMode.SelectTarget(ProjectDirectories, Assembly);
        return await BuildMode.BuildTargetsAsync(
            new[] { TargetName },
            Arguments,
            TargetDirectories,
            Assembly,
            TargetType.Editor,
            BuildPlatformRegistry.HostPlatform,
            Arguments.GetEnum("Configuration", BuildConfiguration.Development),
            Cancellation).ConfigureAwait(false);
    }
}
