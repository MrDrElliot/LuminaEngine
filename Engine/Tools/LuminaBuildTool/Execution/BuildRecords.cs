using LuminaBuildTool.Configuration;
using LuminaBuildTool.Graph;

namespace LuminaBuildTool.Execution;

public sealed class BuildRecords
{
    private const string HistoryFileName = "ActionHistory.json";

    private const string DependenciesFileName = "Dependencies.json";

    private readonly BuildDirectories Directories;

    public BuildRecords(BuildDirectories Directories, BuildPlatform Platform, BuildConfiguration Configuration, TargetType Type)
    {
        this.Directories = Directories;
        LocalDirectory = Directories.BuildRecordDirectory(Platform, Configuration, Type);
        EngineDirectory = Directories.ToEngineOnly().BuildRecordDirectory(Platform, Configuration, Type);
    }

    public string LocalDirectory { get; }

    public string EngineDirectory { get; }

    // Engine-owned outputs keep their record in the engine's cache so projects share it.
    public string ResolveFile(string RecordKey, string FileName)
    {
        bool bEngineOwned = Directories.IsEngineOwned(BuildAction.OutputOf(RecordKey));
        return Path.Combine(bEngineOwned ? EngineDirectory : LocalDirectory, FileName);
    }

    public ActionHistory LoadHistory()
    {
        return ActionHistory.Load(FilesNamed(HistoryFileName), Key => ResolveFile(Key, HistoryFileName));
    }

    public DependencyCache LoadDependencies()
    {
        return DependencyCache.Load(FilesNamed(DependenciesFileName), Key => ResolveFile(Key, DependenciesFileName));
    }

    private string[] FilesNamed(string FileName)
    {
        return new[] { Path.Combine(LocalDirectory, FileName), Path.Combine(EngineDirectory, FileName) };
    }
}
