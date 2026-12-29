namespace LuminaBuildTool.Core;

// Folders that builds, IDEs and version control fill, where nothing found is a source.
public static class GeneratedDirectories
{
    private static readonly HashSet<string> Names = new(StringComparer.OrdinalIgnoreCase)
    {
        "Intermediates", "Binaries", "Saved", "obj", "bin", ".git", ".vs", ".idea",
    };

    public static bool Contains(string DirectoryName) => Names.Contains(DirectoryName);

    // Judged below the root alone, so a tree that itself sits in such a folder still counts.
    public static bool HoldsFile(string FilePath, string Root, params string[] AlsoIgnored)
    {
        return PathUtils.MakeRelativeTo(FilePath, Root)
            .Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)
            .SkipLast(1)
            .Any(Segment => Contains(Segment) || AlsoIgnored.Contains(Segment, StringComparer.OrdinalIgnoreCase));
    }
}
