using System.Diagnostics;
using LuminaBuildTool.Core;
using LuminaBuildTool.Execution;

namespace LuminaBuildTool.Toolchain.Windows;

/// <summary>A located MSVC toolset, with compiler, linker, archiver, and their include and library paths.</summary>
public sealed class MsvcInstallation
{
    public required string InstallationPath { get; init; }

    public required string DisplayName { get; init; }

    public required string ToolsVersion { get; init; }

    /// <summary>Root of the versioned toolset, VC/Tools/MSVC/&lt;version&gt;.</summary>
    public required string ToolsRoot { get; init; }

    /// <summary>Directory containing cl.exe, link.exe and lib.exe for the host and target architecture.</summary>
    public required string BinDirectory { get; init; }

    public string CompilerPath => Path.Combine(BinDirectory, "cl.exe");

    public string LinkerPath => Path.Combine(BinDirectory, "link.exe");

    public string ArchiverPath => Path.Combine(BinDirectory, "lib.exe");

    public string IncludeDirectory => Path.Combine(ToolsRoot, "include");

    public string LibraryDirectory => Path.Combine(ToolsRoot, "lib", "x64");

    public override string ToString() => $"{DisplayName} (MSVC {ToolsVersion})";
}

/// <summary>Finds an installed Visual Studio C++ toolset.</summary>
public static class VisualStudioLocator
{
    // Names the toolset to build with, whole or in part, such as 14.51.
    public const string VersionVariable = "LUMINA_MSVC_VERSION";

    private const string ReportedFaultyVersion = "14.52";

    private static MsvcInstallation? Cached;

    public static MsvcInstallation Locate()
    {
        if (Cached is not null)
        {
            return Cached;
        }

        List<string> Candidates = new();

        string? FromVsWhere = QueryVsWhere();

        if (FromVsWhere is not null)
        {
            Candidates.Add(FromVsWhere);
        }

        Candidates.AddRange(EnumerateWellKnownInstallRoots());

        string? Wanted = Environment.GetEnvironmentVariable(VersionVariable)?.Trim();
        string? Prompted = Environment.GetEnvironmentVariable("VCToolsInstallDir");

        foreach (string InstallPath in Candidates)
        {
            MsvcInstallation? Installation = TryCreate(InstallPath, Wanted, Prompted);

            if (Installation is not null)
            {
                Log.Verbose("Using {0} at '{1}'", Installation, Installation.InstallationPath);

                if (IsToolset(Installation.ToolsVersion, ReportedFaultyVersion))
                {
                    Log.Warning(
                        "MSVC {0} is reported to build a Reflector that does not work. If generating reflection fails, add the "
                        + "MSVC 14.51 build tools in the Visual Studio Installer and set {1}=14.51.",
                        ReportedFaultyVersion, VersionVariable);
                }

                Cached = Installation;
                return Installation;
            }
        }

        if (!string.IsNullOrEmpty(Wanted))
        {
            string[] Installed = Candidates.SelectMany(EnumerateToolsets).Distinct().ToArray();

            throw new BuildException(
                $"{VersionVariable} asks for MSVC {Wanted}, which is not installed. "
                + (Installed.Length == 0 ? "No other toolset is either." : $"Installed are {string.Join(", ", Installed)}."));
        }

        throw new BuildException(
            "No Visual Studio C++ toolset was found. Install the 'Desktop development with C++' "
            + "workload, or set VCToolsInstallDir to a toolset outside Program Files.");
    }

    private static string? QueryVsWhere()
    {
        string? ProgramFilesX86 = Environment.GetEnvironmentVariable("ProgramFiles(x86)")
            ?? Environment.GetEnvironmentVariable("ProgramFiles");

        if (ProgramFilesX86 is null)
        {
            return null;
        }

        string VsWherePath = Path.Combine(ProgramFilesX86, "Microsoft Visual Studio", "Installer", "vswhere.exe");

        if (!File.Exists(VsWherePath))
        {
            return null;
        }

        ProcessStartInfo StartInfo = new(VsWherePath);

        foreach (string Argument in new[]
        {
            "-latest",
            "-products", "*",
            "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-property", "installationPath",
            "-prerelease",
        })
        {
            StartInfo.ArgumentList.Add(Argument);
        }

        string? First = ProcessRunner.RunCaptured(StartInfo, 30_000)?.Output
            .Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .FirstOrDefault();

        return string.IsNullOrEmpty(First) ? null : First;
    }

    private static IEnumerable<string> EnumerateWellKnownInstallRoots()
    {
        // An already-initialized developer prompt points straight at the toolset.
        string? VcTools = Environment.GetEnvironmentVariable("VCToolsInstallDir");

        if (!string.IsNullOrEmpty(VcTools) && Directory.Exists(VcTools))
        {
            // Walk back up from VC/Tools/MSVC/<version> to the installation root.
            DirectoryInfo? Walk = new DirectoryInfo(VcTools).Parent?.Parent?.Parent?.Parent;

            if (Walk is not null)
            {
                yield return Walk.FullName;
            }
        }

        foreach (string ProgramFiles in new[]
        {
            Environment.GetEnvironmentVariable("ProgramFiles") ?? string.Empty,
            Environment.GetEnvironmentVariable("ProgramFiles(x86)") ?? string.Empty,
        })
        {
            if (ProgramFiles.Length == 0)
            {
                continue;
            }

            string VisualStudioRoot = Path.Combine(ProgramFiles, "Microsoft Visual Studio");

            if (!Directory.Exists(VisualStudioRoot))
            {
                continue;
            }

            // Newest release year first, then edition.
            foreach (string YearDirectory in Directory.EnumerateDirectories(VisualStudioRoot).OrderByDescending(D => D))
            {
                foreach (string EditionDirectory in Directory.EnumerateDirectories(YearDirectory))
                {
                    yield return EditionDirectory;
                }
            }
        }
    }

    private static MsvcInstallation? TryCreate(string InstallationPath, string? Wanted, string? Prompted)
    {
        string? ToolsVersion = PickToolset(InstallationPath, Wanted, Prompted);

        if (ToolsVersion is null)
        {
            return null;
        }

        string ToolsRoot = Path.Combine(GetMsvcRoot(InstallationPath), ToolsVersion);
        string BinDirectory = GetBinDirectory(ToolsRoot);

        return new MsvcInstallation
        {
            InstallationPath = PathUtils.Normalize(InstallationPath),
            DisplayName = Path.GetFileName(Path.GetDirectoryName(InstallationPath) ?? InstallationPath)
                + " " + Path.GetFileName(InstallationPath),
            ToolsVersion = ToolsVersion,
            ToolsRoot = ToolsRoot,
            BinDirectory = BinDirectory,
        };
    }

    private static string GetMsvcRoot(string InstallationPath) => Path.Combine(InstallationPath, "VC", "Tools", "MSVC");

    private static string GetBinDirectory(string ToolsRoot) => Path.Combine(ToolsRoot, "bin", "Hostx64", "x64");

    // The one asked for, else the one a developer prompt was opened with, else the installation's default.
    internal static string? PickToolset(string InstallationPath, string? Wanted, string? Prompted)
    {
        string[] Installed = EnumerateToolsets(InstallationPath).ToArray();

        if (!string.IsNullOrEmpty(Wanted))
        {
            return Installed.FirstOrDefault(Name => IsToolset(Name, Wanted));
        }

        string MsvcRoot = GetMsvcRoot(InstallationPath);
        string? FromPrompt = string.IsNullOrEmpty(Prompted) ? null : Path.GetRelativePath(MsvcRoot, Path.TrimEndingDirectorySeparator(Prompted));
        string?[] Preferred = { FromPrompt, ReadDefaultToolsVersion(InstallationPath, MsvcRoot) };

        return Preferred.FirstOrDefault(Name => Installed.Contains(Name, StringComparer.OrdinalIgnoreCase)) ?? Installed.FirstOrDefault();
    }

    // 14.51 names every 14.51.x and not 14.5.
    private static bool IsToolset(string Version, string Wanted) => (Version + ".").StartsWith(Wanted + ".", StringComparison.Ordinal);

    /// <summary>Honors the installation's pinned default toolset so builds match what the IDE uses.</summary>
    private static string? ReadDefaultToolsVersion(string InstallationPath, string MsvcRoot)
    {
        string VersionFile = Path.Combine(
            InstallationPath, "VC", "Auxiliary", "Build", "Microsoft.VCToolsVersion.default.txt");

        if (!File.Exists(VersionFile))
        {
            return null;
        }

        string Version = File.ReadAllText(VersionFile).Trim();

        return Version.Length > 0 && Directory.Exists(Path.Combine(MsvcRoot, Version)) ? Version : null;
    }

    // Newest first, leaving out the folders an uninstalled toolset leaves behind.
    private static IEnumerable<string> EnumerateToolsets(string InstallationPath)
    {
        string MsvcRoot = GetMsvcRoot(InstallationPath);

        return !Directory.Exists(MsvcRoot)
            ? Enumerable.Empty<string>()
            : Directory.EnumerateDirectories(MsvcRoot)
                .Where(Toolset => File.Exists(Path.Combine(GetBinDirectory(Toolset), "cl.exe")))
                .Select(Toolset => Path.GetFileName(Toolset))
                .OrderByDescending(WindowsSdkLocator.ParseVersion);
    }

    /// <summary>Product version of the installed IDE, which is what a solution file's version fields carry.</summary>
    public static Version? TryGetIdeVersion()
    {
        try
        {
            string DevEnv = Path.Combine(Locate().InstallationPath, "Common7", "IDE", "devenv.exe");

            if (!File.Exists(DevEnv))
            {
                return null;
            }

            FileVersionInfo Info = FileVersionInfo.GetVersionInfo(DevEnv);

            return Info.FileMajorPart > 0
                ? new Version(Info.FileMajorPart, Info.FileMinorPart, Info.FileBuildPart, Info.FilePrivatePart)
                : null;
        }
        catch (Exception Ex) when (Ex is BuildException or IOException or UnauthorizedAccessException)
        {
            Log.Verbose("Could not read the IDE version: {0}", Ex.Message);
            return null;
        }
    }
}
