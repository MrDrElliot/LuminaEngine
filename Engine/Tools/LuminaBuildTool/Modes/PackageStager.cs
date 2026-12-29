using LuminaBuildTool.Core;

namespace LuminaBuildTool.Modes;

// Copies engine files into a staged folder in the source tree's own layout, each at most once.
internal sealed class PackageStager
{
    // Build and IDE leftovers that only ever appear inside otherwise shipped folders.
    internal static readonly HashSet<string> ExcludedDirectoryNames = new(StringComparer.OrdinalIgnoreCase)
    {
        "obj", "bin", ".idea", ".vs", "Intermediates", "Saved",
    };

    private static readonly HashSet<string> ExcludedExtensions = new(StringComparer.OrdinalIgnoreCase)
    {
        ".csproj", ".user", ".ilk", ".exp", ".lib", ".a", ".o",
    };

    private static readonly HashSet<string> SymbolExtensions = new(StringComparer.OrdinalIgnoreCase)
    {
        ".pdb", ".debug",
    };

    private readonly string EngineRoot;
    private readonly string StageRoot;
    private readonly bool bIncludeSymbols;
    private readonly HashSet<string> Staged = new(StringComparer.OrdinalIgnoreCase);

    public PackageStager(string EngineRoot, string StageRoot, bool bIncludeSymbols)
    {
        this.EngineRoot = Path.GetFullPath(EngineRoot);
        this.StageRoot = StageRoot;
        this.bIncludeSymbols = bIncludeSymbols;
    }

    public int FileCount => Staged.Count;

    public long ByteCount { get; private set; }

    public void CopyBinary(string SourcePath)
    {
        CopyFile(SourcePath);
        if (!bIncludeSymbols)
        {
            return;
        }

        foreach (string Symbols in SymbolExtensions.Select(Extension => Path.ChangeExtension(SourcePath, Extension)).Where(File.Exists))
        {
            CopyFile(Symbols);
        }
    }

    public void CopyFile(string SourcePath)
    {
        CopyFileTo(SourcePath, SourcePath);
    }

    // Places the file where DestinationLike would sit in the stage, for a file staged under another name or place.
    public void CopyFileTo(string SourcePath, string DestinationLike)
    {
        string Full = Path.GetFullPath(DestinationLike);
        if (!PathUtils.IsUnder(Full, EngineRoot))
        {
            throw new BuildException($"'{Full}' is outside the engine root, so it has no place in the package.");
        }

        Write(SourcePath, Path.GetRelativePath(EngineRoot, Full));
    }

    public void CopyFileAs(string SourcePath, string RelativeDestination)
    {
        Write(SourcePath, RelativeDestination);
    }

    public void CopyTree(string SourceDirectory, Func<string, bool>? bExclude = null, string? RelativeRoot = null)
    {
        if (!Directory.Exists(SourceDirectory))
        {
            return;
        }

        string Full = Path.GetFullPath(SourceDirectory);
        string Prefix = RelativeRoot ?? Path.GetRelativePath(EngineRoot, Full);

        foreach (string File in Directory.EnumerateFiles(Full, "*", SearchOption.AllDirectories))
        {
            string Relative = Path.GetRelativePath(Full, File);
            if (IsJunk(Relative) || (bExclude?.Invoke(Relative) ?? false))
            {
                continue;
            }

            if (!bIncludeSymbols && SymbolExtensions.Contains(Path.GetExtension(File)))
            {
                continue;
            }

            Write(File, Path.Combine(Prefix, Relative));
        }
    }

    private static bool IsJunk(string Relative)
    {
        string[] Parts = Relative.Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        for (int Index = 0; Index < Parts.Length - 1; ++Index)
        {
            if (ExcludedDirectoryNames.Contains(Parts[Index]))
            {
                return true;
            }
        }
        return ExcludedExtensions.Contains(Path.GetExtension(Relative));
    }

    private void Write(string SourcePath, string RelativeDestination)
    {
        string Destination = Path.Combine(StageRoot, RelativeDestination);
        if (!Staged.Add(Destination))
        {
            return;
        }

        PathUtils.EnsureDirectoryForFile(Destination);
        System.IO.File.Copy(SourcePath, Destination, overwrite: true);

        // The .NET runtime ships read-only, and a designer should be able to delete or replace the folder.
        System.IO.File.SetAttributes(Destination, FileAttributes.Normal);
        ByteCount += new FileInfo(Destination).Length;
    }
}
