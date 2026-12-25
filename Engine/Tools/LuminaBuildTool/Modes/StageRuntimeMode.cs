using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Toolchain.Windows;

namespace LuminaBuildTool.Modes;

// Copies the Visual C++ runtime beside a packaged game, which cannot start on a computer without it.
public static class StageRuntimeMode
{
    public static int Run(CommandLine Arguments, BuildDirectories Directories)
    {
        string Output = Arguments.GetString("Output") ?? throw new BuildException("StageRuntime needs -Output=<folder>.");
        IReadOnlyList<string> Libraries = FindRuntimeLibraries();
        if (Libraries.Count == 0)
        {
            throw new BuildException("Visual Studio has no Visual C++ runtime to redistribute. Add it with the C++ workload in the Visual Studio Installer.");
        }

        Directory.CreateDirectory(Output);
        foreach (string Library in Libraries)
        {
            File.Copy(Library, Path.Combine(Output, Path.GetFileName(Library)), overwrite: true);
        }
        Log.Info($"Copied {Libraries.Count} Visual C++ runtime libraries to {Output}.");
        return 0;
    }

    public static IReadOnlyList<string> FindRuntimeLibraries()
    {
        string RedistRoot = Path.Combine(VisualStudioLocator.Locate().InstallationPath, "VC", "Redist", "MSVC");
        if (!Directory.Exists(RedistRoot))
        {
            return [];
        }

        string? Newest = Directory.EnumerateDirectories(RedistRoot)
            .Where(Candidate => Version.TryParse(Path.GetFileName(Candidate), out _))
            .OrderByDescending(Candidate => Version.Parse(Path.GetFileName(Candidate)))
            .Select(Candidate => Path.Combine(Candidate, "x64"))
            .Where(Directory.Exists)
            .SelectMany(Architecture => Directory.EnumerateDirectories(Architecture, "Microsoft.VC*.CRT"))
            .FirstOrDefault();
        return Newest is null ? [] : Directory.GetFiles(Newest, "*.dll");
    }
}
