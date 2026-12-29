using System.Diagnostics;
using System.Formats.Tar;
using System.IO.Compression;
using System.Text.Json;
using System.Text.RegularExpressions;
using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Execution;
using LuminaBuildTool.Graph;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Platform.Linux;
using LuminaBuildTool.Rules;
using LuminaBuildTool.Toolchain.Windows;

namespace LuminaBuildTool.Modes;

// Stages a prebuilt engine in the source tree's layout, since the engine resolves its root from its exe.
public static class PackageMode
{
    private const string LauncherTarget = "LuminaLauncher";
    private const string LauncherBaseName = "Lumina Editor";
    private const string EngineTarget = "Lumina";
    private const string BuildToolDirectory = "Binaries/DotNet/BuildTool";

    public static async Task<int> RunAsync(CommandLine Arguments, BuildDirectories Directories, CancellationToken Cancellation)
    {
        if (Directories.ProjectRoot is not null)
        {
            throw new BuildException("Package stages the engine itself, so it does not take -Project.");
        }

        BuildPlatform PlatformValue = Arguments.GetEnum("Platform", BuildPlatformRegistry.HostPlatform);
        bool bWindows = PlatformValue == BuildPlatform.Windows64;

        BuildConfiguration ConfigurationValue = Arguments.GetEnum("Configuration", BuildConfiguration.Development);
        if (ConfigurationValue == BuildConfiguration.Debug)
        {
            throw new BuildException(
                "A Debug package would need the debug C runtime, which may not be redistributed. Use Development or Shipping.");
        }

        bool bIncludeGame = !Arguments.HasFlag("NoGame");
        bool bIncludeSymbols = Arguments.HasFlag("Symbols");

        Stopwatch Timer = Stopwatch.StartNew();
        RulesAssembly Assembly = RulesAssembly.Create(Directories, Arguments.HasFlag("RecompileRules"));

        // Every engine plugin is built, since a designer's project may opt into one the engine leaves off.
        Arguments = EnableEnginePlugins(Arguments, Assembly, Directories);

        if (!Arguments.HasFlag("NoBuild"))
        {
            int Result = await BuildEverything(Arguments, Directories, Assembly, PlatformValue, ConfigurationValue, bIncludeGame, Cancellation)
                .ConfigureAwait(false);
            if (Result != 0)
            {
                return Result;
            }
        }

        string Version = ReadEngineVersion(Directories);
        string PackageName = $"Lumina-{Version}-{PlatformValue.GetOutputDirectoryName()}-{ConfigurationValue}";
        string OutputDirectory = Path.GetFullPath(Arguments.GetString("Output", Path.Combine(Directories.EngineRoot, "Saved", "Packages")));
        string FinalDirectory = Path.Combine(OutputDirectory, PackageName);

        // Staged apart and moved into place once complete, so a package that fails leaves the last good one alone.
        string StageDirectory = Path.Combine(OutputDirectory, ".staging", PackageName);

        Log.Info("Staging {0} in {1}", PackageName, FinalDirectory);

        DeleteStage(StageDirectory);
        Directory.CreateDirectory(StageDirectory);

        PackageStager Stager = new(Directories.EngineRoot, StageDirectory, bIncludeSymbols);

        IBuildPlatform PlatformSupport = BuildPlatformRegistry.Get(PlatformValue);
        BuildOptions Options = BuildOptions.Load(Directories, Arguments);

        List<TargetType> Types = new() { TargetType.Editor };
        if (bIncludeGame)
        {
            Types.Add(TargetType.Game);
        }

        HashSet<string> StagedPlugins = new(StringComparer.OrdinalIgnoreCase);
        foreach (TargetType Type in Types)
        {
            // An assembler keeps the modules it resolved, so reusing one would carry editor modules into the game.
            TargetInfo Info = new(EngineTarget, Type, PlatformValue, ConfigurationValue, Directories, Options);
            BuildTarget Target = new TargetAssembler(Assembly, Directories, PlatformSupport).Assemble(EngineTarget, Info);
            StageTargetBinaries(Stager, Target);

            foreach (PluginDescriptor Plugin in Target.EnabledPlugins)
            {
                if (StagedPlugins.Add(Plugin.Name))
                {
                    Stager.CopyTree(Plugin.RootDirectory, ExcludedPluginFolder);
                }
            }
        }

        StageLauncher(Stager, new TargetAssembler(Assembly, Directories, PlatformSupport), Directories, PlatformValue, Options);
        if (bWindows)
        {
            StageRuntimeLibraries(Stager, Directories.BinariesDirectory(PlatformValue));
        }

        Stager.CopyTree(Path.Combine(Directories.EngineRoot, "Engine", "Resources"));
        Stager.CopyTree(Path.Combine(Directories.EngineEditorDirectory, "Config"));
        Stager.CopyTree(Path.Combine(Directories.EngineEditorDirectory, "Resources"));

        // DotNetHost resolves runtime/<rid>, and a Windows host may also hold the win-x64 runtime.
        string DotNetRuntime = Path.Combine(Directories.EngineRoot, "External", "DotNet", "runtime");
        string LinuxRuntime = Path.Combine(DotNetRuntime, "linux-x64");
        if (bWindows)
        {
            Stager.CopyTree(DotNetRuntime);
        }
        else
        {
            Stager.CopyTree(Directory.Exists(LinuxRuntime) ? LinuxRuntime : WslBuild.SyncedDotNetRuntime(Directories.EngineRoot),
                RelativeRoot: Path.GetRelativePath(Directories.EngineRoot, LinuxRuntime));
        }
        StageTemplates(Stager, Directories);

        // The packaged editor starts projects through it, on the .NET runtime staged above.
        string BuildTool = WslBuild.IsNeeded(PlatformValue) ? WslBuild.SyncedBuildTool(Directories.EngineRoot) : PublishBuildTool(Directories);
        Stager.CopyTree(BuildTool, RelativeRoot: BuildToolDirectory);

        // Last, so a packaged README or template file replaces the source tree's version of it.
        Stager.CopyTree(Path.Combine(Directories.EngineRoot, "Engine", "Build", "Package", "Overlay"), RelativeRoot: "");

        WriteInstalledBuildMarker(StageDirectory, Version, ConfigurationValue, PlatformValue, Directories);

        Log.Info("Staged {0} files, {1:F1} MB.", Stager.FileCount, Stager.ByteCount / (1024.0 * 1024.0));

        DeleteStage(FinalDirectory);
        Directory.Move(StageDirectory, FinalDirectory);
        Directory.Delete(Path.GetDirectoryName(StageDirectory)!);

        if (!Arguments.HasFlag("NoZip"))
        {
            string ArchivePath = FinalDirectory + (bWindows ? ".zip" : ".tar.gz");
            Log.Info("Compressing {0}", ArchivePath);

            if (File.Exists(ArchivePath))
            {
                File.Delete(ArchivePath);
            }

            if (bWindows)
            {
                ZipFile.CreateFromDirectory(FinalDirectory, ArchivePath, CompressionLevel.Optimal, includeBaseDirectory: true);
            }
            else
            {
                WriteTarball(FinalDirectory, ArchivePath);
            }
            Log.Info("Package written to {0} ({1:F1} MB).", ArchivePath, new FileInfo(ArchivePath).Length / (1024.0 * 1024.0));
        }

        Log.Info("Total package time: {0:F2}s.", Timer.Elapsed.TotalSeconds);
        return 0;
    }

    // Only a published program looks for .NET in the package, and a plain build of it needs .NET installed.
    internal static string PublishBuildTool(BuildDirectories Directories)
    {
        string Output = Path.Combine(Directories.BuildToolIntermediatesDirectory, "Publish");
        PathUtils.TryDeleteDirectory(Output);

        ProcessStartInfo StartInfo = new(ManagedProjectStep.ResolveDotNet()) { UseShellExecute = false };
        string ProjectFile = Path.Combine(Directories.EngineRoot, "Engine", "Tools", "LuminaBuildTool", "LuminaBuildTool.csproj");
        foreach (string Argument in new[] { "publish", ProjectFile, "-c", "Debug", "--no-build", "-v", "quiet", "--nologo" })
        {
            StartInfo.ArgumentList.Add(Argument);
        }
        if (ProcessRunner.RunAttached(StartInfo) != 0)
        {
            throw new BuildException("The build tool could not be published for the package.");
        }
        return Output;
    }

    private static CommandLine EnableEnginePlugins(CommandLine Arguments, RulesAssembly Assembly, BuildDirectories Directories)
    {
        List<string> EnginePlugins = new();
        foreach (PluginDescriptor Plugin in Assembly.Plugins.Where(Plugin => PathUtils.IsUnder(Plugin.RootDirectory, Directories.EngineRoot)))
        {
            // A plugin whose SDK is not installed here is left out of the package rather than failing the whole build.
            string? Missing = Plugin.FindMissingRequiredFile();
            if (Missing is not null)
            {
                Log.Warning("Leaving plugin '{0}' out of the package, since {1} is missing", Plugin.Name, Missing);
                continue;
            }
            EnginePlugins.Add(Plugin.Name);
        }

        string? Requested = Arguments.GetString("EnablePlugin");
        IEnumerable<string> All = Requested is null ? EnginePlugins : EnginePlugins.Append(Requested);
        return Arguments.WithOption("EnablePlugin", string.Join(",", All));
    }

    // Earlier stages may hold read-only files, which Directory.Delete refuses.
    private static void DeleteStage(string StageDirectory)
    {
        if (!Directory.Exists(StageDirectory))
        {
            return;
        }

        foreach (string File in Directory.EnumerateFiles(StageDirectory, "*", SearchOption.AllDirectories))
        {
            System.IO.File.SetAttributes(File, FileAttributes.Normal);
        }
        Directory.Delete(StageDirectory, recursive: true);
    }

    // Zip and a Windows host both lose the executable bit, so every ELF image is marked executable explicitly.
    private static void WriteTarball(string StageDirectory, string ArchivePath)
    {
        const UnixFileMode Readable = UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.GroupRead | UnixFileMode.OtherRead;
        const UnixFileMode Executable = Readable | UnixFileMode.UserExecute | UnixFileMode.GroupExecute | UnixFileMode.OtherExecute;

        using FileStream Output = File.Create(ArchivePath);
        using GZipStream Compressed = new(Output, CompressionLevel.Optimal);
        using TarWriter Writer = new(Compressed, TarEntryFormat.Pax);

        string BaseName = Path.GetFileName(StageDirectory);
        foreach (string File in Directory.EnumerateFiles(StageDirectory, "*", SearchOption.AllDirectories))
        {
            using FileStream Data = System.IO.File.OpenRead(File);
            string EntryName = Path.Combine(BaseName, Path.GetRelativePath(StageDirectory, File)).Replace('\\', '/');
            Writer.WriteEntry(new PaxTarEntry(TarEntryType.RegularFile, EntryName)
            {
                Mode = IsElfImage(Data) ? Executable : Readable,
                DataStream = Data,
            });
        }
    }

    private static bool IsElfImage(FileStream Data)
    {
        Span<byte> Magic = stackalloc byte[4];
        bool bElf = Data.ReadAtLeast(Magic, Magic.Length, throwOnEndOfStream: false) == Magic.Length
            && Magic.SequenceEqual("\u007FELF"u8);
        Data.Position = 0;
        return bElf;
    }

    private static async Task<int> BuildEverything(
        CommandLine Arguments,
        BuildDirectories Directories,
        RulesAssembly Assembly,
        BuildPlatform PlatformValue,
        BuildConfiguration ConfigurationValue,
        bool bIncludeGame,
        CancellationToken Cancellation)
    {
        List<(string Name, TargetType Type)> Targets = new()
        {
            (EngineTarget, TargetType.Editor),
            (LauncherTarget, TargetType.Program),
        };
        if (bIncludeGame)
        {
            // Standalone play launches these, and an installed build cannot compile them on demand.
            Targets.Add((EngineTarget, TargetType.Game));
        }

        foreach ((string Name, TargetType Type) in Targets)
        {
            Log.Info("Building {0} ({1} {2})", Name, Type, ConfigurationValue);

            int Result = await BuildMode.BuildTargetsAsync(
                new[] { Name }, Arguments, Directories, Assembly, Type, PlatformValue, ConfigurationValue, Cancellation)
                .ConfigureAwait(false);
            if (Result != 0)
            {
                return Result;
            }
        }

        return 0;
    }

    private static void StageTargetBinaries(PackageStager Stager, BuildTarget Target)
    {
        foreach (BuildModule Module in Target.Modules)
        {
            bool bProducesBinary = Module.BinaryType is ModuleBinaryType.SharedLibrary
                or ModuleBinaryType.ConsoleApplication
                or ModuleBinaryType.WindowedApplication;

            if (bProducesBinary && Module.OutputFile.Length > 0)
            {
                Stager.CopyBinary(Module.OutputFile);
            }
        }

        // Without its manifest a packaged engine has no BuildId and would load any plugin binary unchecked.
        IEnumerable<string> ManifestPaths = Target.Modules
            .Where(Module => ModuleManifest.IsListed(Target, Module))
            .Select(Module => ModuleManifest.GetManifestPath(Module.OutputDirectory, Target.Rules.OutputSuffix))
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .Where(File.Exists);
        foreach (string ManifestPath in ManifestPaths)
        {
            Stager.CopyFile(ManifestPath);
        }

        foreach ((RuntimeDependency Dependency, string Staged) in Target.RuntimeDependencies)
        {
            if (File.Exists(Staged))
            {
                Stager.CopyFile(Staged);
            }
            else if (!Dependency.bOptional)
            {
                throw new BuildException($"Runtime dependency '{Staged}' is missing. Build {Target.Name} first.");
            }
        }

        // LuminaSharp brings its Roslyn and satellite assemblies, and scripts compile against all of them.
        foreach (ManagedProject Project in Target.Rules.ManagedProjects)
        {
            string ManagedDirectory = Path.GetDirectoryName(Project.OutputAssembly)!;
            if (!File.Exists(Project.OutputAssembly))
            {
                throw new BuildException($"Managed assembly '{Project.OutputAssembly}' is missing. Build {Target.Name} first.");
            }
            Stager.CopyTree(ManagedDirectory);
        }
    }

    private static void StageLauncher(
        PackageStager Stager, TargetAssembler Assembler, BuildDirectories Directories, BuildPlatform PlatformValue, BuildOptions Options)
    {
        TargetInfo Info = new(LauncherTarget, TargetType.Program, PlatformValue, BuildConfiguration.Development, Directories, Options);
        BuildTarget Target = Assembler.Assemble(LauncherTarget, Info);

        string Launcher = Target.LaunchModule?.OutputFile ?? string.Empty;
        if (!File.Exists(Launcher))
        {
            throw new BuildException($"The launcher '{Launcher}' is missing. Build {LauncherTarget} first.");
        }

        Stager.CopyFileAs(Launcher, LauncherBaseName + PlatformValue.GetExecutableExtension());
    }

    // The editor links the dynamic MSVC runtime, which a designer's machine may not have installed.
    private static void StageRuntimeLibraries(PackageStager Stager, string BinariesDirectory)
    {
        IReadOnlyList<string> Libraries = VisualCppRuntime.FindLibraries();
        if (Libraries.Count == 0)
        {
            Log.Warning("No MSVC redistributable runtime was found. The package will need the Visual C++ runtime installed.");
        }

        foreach (string Library in Libraries)
        {
            Stager.CopyFileTo(Library, Path.Combine(BinariesDirectory, Path.GetFileName(Library)));
        }
    }

    // A designer has no toolchain, so the project template ships without its C++ module and generators.
    private static void StageTemplates(PackageStager Stager, BuildDirectories Directories)
    {
        string Templates = Path.Combine(Directories.EngineRoot, "Templates");
        string Blank = Path.Combine(Templates, "Blank");

        Stager.CopyTree(Templates, Relative =>
        {
            // The plugin template is a pair of C++ modules, and the editor offers it only in source builds.
            if (!PathUtils.IsUnder(Path.Combine(Templates, Relative), Blank))
            {
                return true;
            }

            string WithinBlank = Path.GetRelativePath(Blank, Path.Combine(Templates, Relative));
            string First = WithinBlank.Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)[0];
            return First.Equals("Source", StringComparison.OrdinalIgnoreCase)
                || First.StartsWith("GenerateProject.", StringComparison.OrdinalIgnoreCase);
        });
    }

    private static bool ExcludedPluginFolder(string Relative)
    {
        string First = Relative.Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)[0];

        // Plugin binaries arrive through their modules' own output files, in the configuration packaged.
        return First.Equals("Source", StringComparison.OrdinalIgnoreCase)
            || First.Equals("Binaries", StringComparison.OrdinalIgnoreCase);
    }

    private static string ReadEngineVersion(BuildDirectories Directories)
    {
        string Header = File.ReadAllText(Path.Combine(Directories.EngineRuntimeDirectory, "Source", "Lumina.h"));

        string Part(string Name)
        {
            Match Found = Regex.Match(Header, $@"#define\s+LUMINA_VERSION_{Name}\s+(\d+)");
            if (!Found.Success)
            {
                throw new BuildException($"LUMINA_VERSION_{Name} was not found in Lumina.h.");
            }
            return Found.Groups[1].Value;
        }

        return $"{Part("MAJOR")}.{Part("MINOR")}.{Part("PATCH")}";
    }

    private static void WriteInstalledBuildMarker(
        string StageDirectory, string Version, BuildConfiguration ConfigurationValue, BuildPlatform PlatformValue, BuildDirectories Directories)
    {
        Dictionary<string, string> Marker = new()
        {
            ["Version"] = Version,
            ["Configuration"] = ConfigurationValue.ToString(),
            ["Platform"] = PlatformValue.GetOutputDirectoryName(),
            ["Commit"] = ReadCommit(Directories.EngineRoot),
            ["PackagedAt"] = DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ"),
        };

        string MarkerPath = Path.Combine(StageDirectory, BuildDirectories.InstalledBuildMarker);
        PathUtils.EnsureDirectoryForFile(MarkerPath);
        File.WriteAllText(MarkerPath, JsonSerializer.Serialize(Marker, new JsonSerializerOptions { WriteIndented = true }));
    }

    private static string ReadCommit(string EngineRoot)
    {
        ProcessResult? Git = ProcessRunner.RunCaptured(
            new ProcessStartInfo("git", "rev-parse --short HEAD") { WorkingDirectory = EngineRoot },
            30_000);

        return Git is { bSucceeded: true } ? Git.Output.Trim() : string.Empty;
    }
}
