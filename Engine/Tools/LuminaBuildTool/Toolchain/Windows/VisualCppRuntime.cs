namespace LuminaBuildTool.Toolchain.Windows;

// The Visual C++ runtime Visual Studio lets a program ship with, which a computer without it cannot start the program without.
public static class VisualCppRuntime
{
    public static IReadOnlyList<string> FindLibraries()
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
