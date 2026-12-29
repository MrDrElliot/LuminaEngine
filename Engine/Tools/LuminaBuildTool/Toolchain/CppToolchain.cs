using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Graph;

namespace LuminaBuildTool.Toolchain;

// Which actions a module needs and how they depend on each other, the same for every compiler. A toolchain supplies the command lines.
public abstract class CppToolchain : IToolchain
{
    public abstract string Name { get; }

    public abstract string Description { get; }

    public abstract string VersionKey { get; }

    public abstract string ProjectToolsetName { get; }

    protected abstract string ObjectExtension { get; }

    protected abstract BuildAction CreateSourceAction(BuildTarget Target, BuildModule Module, FileItem Source, bool bIsC, string? PchFile);

    // The file the module's precompiled header is made from, or null when it compiles without one.
    protected abstract FileItem? FindPrecompiledHeaderSource(BuildModule Module);

    protected abstract BuildAction CreatePrecompiledHeaderAction(BuildTarget Target, BuildModule Module, FileItem Source, string PchFile);

    protected virtual IEnumerable<BuildAction> CreateResourceActions(BuildModule Module) => [];

    protected abstract BuildAction CreateArchiveAction(
        BuildTarget Target, BuildModule Module, IReadOnlyList<FileItem> ObjectFiles, IReadOnlyList<BuildAction> CompileActions);

    protected abstract BuildAction CreateBinaryLinkAction(
        BuildTarget Target, BuildModule Module, IReadOnlyList<FileItem> ObjectFiles, IReadOnlyList<BuildAction> CompileActions);

    protected abstract string? GetWarningFlag(CompilerWarningInfo Warning, WarningSeverity Severity);

    public virtual IEnumerable<string> GetProfileRuntimeFiles(BuildTarget Target) => [];

    public abstract BuildAction CreateSyntaxCheckAction(BuildTarget Target, BuildModule Module, FileItem Source);

    public List<BuildAction> CreateCompileActions(BuildTarget Target, BuildModule Module)
    {
        List<BuildAction> Actions = new();

        // What a C++ compile is was settled when the graph was assembled, a source alone or a unity blob.
        List<FileItem> CppFiles = Module.CppCompileInputs;
        List<FileItem> CFiles = Module.Sources.CFiles;

        if (!Module.BinaryType.ProducesCompiledOutput() || CppFiles.Count + CFiles.Count == 0)
        {
            return Actions;
        }

        FileItem? PchSource = FindPrecompiledHeaderSource(Module);
        string? PchFile = PchSource is null ? null : Path.Combine(Module.IntermediateDirectory, Module.Name + ".pch");
        BuildAction? PchAction = null;

        if (PchSource is not null)
        {
            PchAction = CreatePrecompiledHeaderAction(Target, Module, PchSource, PchFile!);
            Actions.Add(PchAction);
        }

        foreach (FileItem Source in CppFiles.Where(Source => !Source.Equals(PchSource)))
        {
            BuildAction Action = CreateSourceAction(Target, Module, Source, bIsC: false, PchFile);

            // Declared so the first build, and any after a cache clear, still sees an edit to a member.
            if (Module.SubsumedSourceFiles.TryGetValue(Source.Location, out List<FileItem>? Members))
            {
                Action.PrerequisiteItems.AddRange(Members);
                Action.StatusText = $"{Source.Name} ({Members.Count} files)";
            }

            if (PchAction is not null)
            {
                Action.OrderDependencies.Add(PchAction);
                Action.PrerequisiteItems.AddRange(PchAction.ProducedItems);
            }

            Actions.Add(Action);
        }

        // C sources never share the C++ precompiled header.
        Actions.AddRange(CFiles.Select(Source => CreateSourceAction(Target, Module, Source, bIsC: true, PchFile: null)));
        Actions.AddRange(CreateResourceActions(Module));

        return Actions;
    }

    public BuildAction? CreateLinkAction(BuildTarget Target, BuildModule Module, IReadOnlyList<BuildAction> CompileActions)
    {
        if (!Module.BinaryType.ProducesCompiledOutput() || Module.OutputFile.Length == 0)
        {
            return null;
        }

        List<FileItem> ObjectFiles = CompileActions
            .SelectMany(Action => Action.ProducedItems, (Action, Output) => (Action, Output))
            .Where(Made => Made.Action.Type == ActionType.ResourceCompile || Made.Output.Extension.Equals(ObjectExtension, StringComparison.OrdinalIgnoreCase))
            .Select(Made => Made.Output)
            .ToList();

        if (ObjectFiles.Count == 0)
        {
            return null;
        }

        return Module.BinaryType == ModuleBinaryType.StaticLibrary
            ? CreateArchiveAction(Target, Module, ObjectFiles, CompileActions)
            : CreateBinaryLinkAction(Target, Module, ObjectFiles, CompileActions);
    }

    /// <summary>Mirrors the module's layout under Intermediates so same-named sources cannot collide.</summary>
    protected string GetObjectFilePath(BuildModule Module, FileItem Source)
    {
        // Generated sources live outside the module tree, so they get their own stable subdirectory.
        if (Module.GeneratedCodeDirectory.Length > 0 && PathUtils.IsUnder(Source.Location, Module.GeneratedCodeDirectory))
        {
            return Path.Combine(Module.IntermediateDirectory, "Generated", Path.ChangeExtension(Source.Name, ObjectExtension));
        }

        // Unity files are generated into the intermediates, so they would otherwise be keyed by a moving directory.
        if (PathUtils.IsUnder(Source.Location, Path.Combine(Module.IntermediateDirectory, UnityBuildStep.BlobDirectoryName)))
        {
            return Path.ChangeExtension(Source.Location, ObjectExtension);
        }

        string Relative = PathUtils.MakeRelativeTo(Source.Location, Module.Rules.ModuleDirectory);

        if (Relative.StartsWith("..", StringComparison.Ordinal) || Path.IsPathRooted(Relative))
        {
            // Outside the module tree; key it by its own directory so it stays unique and stable.
            Relative = Path.Combine("External", ContentHash.OfString(Source.Directory), Source.Name);
        }

        return Path.Combine(Module.IntermediateDirectory, Path.ChangeExtension(Relative, ObjectExtension));
    }

    // Emitted after the raw warning lists so it wins.
    protected void AddNamedWarningFlags(BuildTarget Target, BuildModule Module, List<string> Arguments)
    {
        WarningSettings Merged = new();
        Merged.Apply(Target.Rules.Warnings);
        Merged.Apply(Module.Rules.Warnings);

        foreach ((CompilerWarning Warning, WarningSeverity Severity) in Merged.Entries)
        {
            if (GetWarningFlag(CompilerWarnings.Get(Warning), Severity) is string Flag)
            {
                Arguments.Add(Flag);
            }
        }
    }
}
