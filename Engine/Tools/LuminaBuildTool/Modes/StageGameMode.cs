using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Graph;
using LuminaBuildTool.Platform;
using LuminaBuildTool.Rules;
using LuminaBuildTool.Toolchain.Windows;

namespace LuminaBuildTool.Modes;

// Puts a built game's binaries in its package, taken from what its own target builds and loads.
public static class StageGameMode
{
    public sealed record StagedFile(string Source, string Destination, bool bOptional = false);

    public static int Run(CommandLine Arguments, BuildDirectories Directories)
    {
        string TargetName = Arguments.GetPositional(1) ?? throw new BuildException("StageGame needs the name of the game's target.");
        string Executable = Path.GetFullPath(Arguments.GetString("Executable") ?? throw new BuildException("StageGame needs -Executable=<file>, the packaged game to write."));
        string Data = Path.GetFullPath(Arguments.GetString("Data") ?? throw new BuildException("StageGame needs -Data=<folder>, where the packaged game keeps everything else."));

        TargetInfo Info = new(
            TargetName,
            Arguments.GetEnum("TargetType", TargetType.Game),
            Arguments.GetEnum("Platform", BuildPlatformRegistry.HostPlatform),
            Arguments.GetEnum("Configuration", BuildConfiguration.Development),
            Directories,
            BuildOptions.Load(Directories, Arguments));
        List<StagedFile> Files = CollectFiles(RulesAssembly.Create(Directories, bForceRecompile: false), Info, Executable, Data);

        try
        {
            RemoveEarlierBinaries(Path.GetDirectoryName(Executable)!, Data, BuildPlatformRegistry.Get(Info.Platform));
            foreach (StagedFile File in Files)
            {
                Copy(File, TargetName);
            }
        }
        catch (Exception Ex) when (Ex is IOException or UnauthorizedAccessException)
        {
            throw new BuildException($"The package could not be written, so close the packaged game if it is running. {Ex.Message}");
        }

        Log.Info("Staged {0} binaries in {1}.", Files.Count, Path.GetDirectoryName(Executable)!);
        return 0;
    }

    internal static List<StagedFile> CollectFiles(RulesAssembly Assembly, TargetInfo Info, string Executable, string Data)
    {
        IBuildPlatform Platform = BuildPlatformRegistry.Get(Info.Platform);
        BuildTarget Game = new TargetAssembler(Assembly, Info.Directories, Platform).Assemble(Info.Name, Info);
        BuildModule Application = FindApplication(Game, Assembly, Platform);
        string Folder = Path.GetDirectoryName(Executable)!;
        bool bWindows = Info.Platform == BuildPlatform.Windows64;

        List<StagedFile> Files = new() { new StagedFile(Application.OutputFile, Executable) };

        IEnumerable<BuildModule> Libraries = Game.Modules.Concat(Application.EnumerateDependencyClosure())
            .Where(Module => Module.BinaryType == ModuleBinaryType.SharedLibrary)
            .DistinctBy(Module => Module.OutputFile, StringComparer.OrdinalIgnoreCase);
        foreach (BuildModule Library in Libraries)
        {
            string Destination = Library.bIsPlugin ? Path.Combine(PluginFolder(Data, Library.Rules.PluginName), "Binaries", Info.PlatformName) : Folder;
            Files.Add(new StagedFile(Library.OutputFile, Path.Combine(Destination, Path.GetFileName(Library.OutputFile))));
        }

        // Only a monolithic Windows game delay-loads these, and any other needs them beside it to start.
        string LoadedFolder = bWindows && Game.Rules.bMonolithic ? Path.Combine(Data, "Plugins") : Folder;
        Files.AddRange(Game.RuntimeDependencies.Select(
            Loaded => new StagedFile(Loaded.StagedPath, Path.Combine(LoadedFolder, Path.GetFileName(Loaded.StagedPath)), Loaded.Dependency.bOptional)));

        Files.AddRange(Game.EnabledPlugins.Select(
            Plugin => new StagedFile(Plugin.DescriptorFile, Path.Combine(PluginFolder(Data, Plugin.Name), Plugin.Name + ".lplugin"))));

        if (bWindows)
        {
            IReadOnlyList<string> VisualCpp = VisualCppRuntime.FindLibraries();
            if (VisualCpp.Count == 0)
            {
                throw new BuildException("Visual Studio has no Visual C++ runtime to redistribute, and the game cannot start on a computer without it. "
                    + "Add it with the C++ workload in the Visual Studio Installer.");
            }
            Files.AddRange(VisualCpp.Select(Library => new StagedFile(Library, Path.Combine(Folder, Path.GetFileName(Library)))));
        }
        return Files;
    }

    // A modular game is a library the engine's own application loads, and a monolithic one links that application in.
    private static BuildModule FindApplication(BuildTarget Game, RulesAssembly Assembly, IBuildPlatform Platform)
    {
        BuildDirectories EngineOnly = Game.Directories.ToEngineOnly();
        IEnumerable<BuildTarget> Required = Game.Rules.RequiredTargetNames.Select(Name => new TargetAssembler(Assembly, EngineOnly, Platform)
            .Assemble(Name, new TargetInfo(Name, Game.Info.Type, Game.Info.Platform, Game.Info.Configuration, EngineOnly, Game.Info.Options)));

        return Required.Prepend(Game).SelectMany(Target => Target.Modules).FirstOrDefault(Module => Module.BinaryType.IsExecutable())
            ?? throw new BuildException($"Target '{Game.Name}' builds no program and needs none, so there is no game to package.");
    }

    private static string PluginFolder(string Data, string PluginName) => Path.Combine(Data, "Engine", "Plugins", PluginName);

    // The game loads what it finds here, so a library or plugin it no longer uses must not stay behind.
    private static void RemoveEarlierBinaries(string Folder, string Data, IBuildPlatform Platform)
    {
        foreach (string Owned in new[] { Path.Combine(Data, "Plugins"), Path.Combine(Data, "Engine", "Plugins") }.Where(Directory.Exists))
        {
            Directory.Delete(Owned, recursive: true);
        }

        if (Directory.Exists(Folder))
        {
            // A versioned Linux library keeps its version after the extension.
            foreach (string Library in Directory.GetFiles(Folder, $"*{Platform.SharedLibraryExtension}")
                .Union(Directory.GetFiles(Folder, $"*{Platform.SharedLibraryExtension}.*")))
            {
                File.Delete(Library);
            }
        }
    }

    private static void Copy(StagedFile File, string TargetName)
    {
        if (System.IO.File.Exists(File.Source))
        {
            PathUtils.EnsureDirectoryForFile(File.Destination);
            System.IO.File.Copy(File.Source, File.Destination, overwrite: true);
            return;
        }

        if (!File.bOptional)
        {
            throw new BuildException($"'{File.Source}' is missing. Build {TargetName} first.");
        }
        Log.Warning("'{0}' is missing, so anything in the game that loads it will fail.", File.Source);
    }
}
