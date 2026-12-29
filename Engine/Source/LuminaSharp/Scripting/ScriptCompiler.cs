using System;
using System.Collections.Generic;
using System.Collections.Immutable;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.PortableExecutable;
using System.Runtime.Loader;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Emit;
using Microsoft.CodeAnalysis.Text;

namespace LuminaSharp;

/// One unit's compiled output. The PDB is what gives a script stack trace its file and line, and what lets a debugger bind a breakpoint.
internal readonly struct FScriptImage
{
    public FScriptImage(byte[] Pe, byte[]? Pdb)
    {
        this.Pe = Pe;
        this.Pdb = Pdb;
    }

    public readonly byte[] Pe;
    public readonly byte[]? Pdb;
}

/// Compiles loose C# script sources into one in-memory assembly with Roslyn; scripts reference the TPA set plus this engine assembly.
internal static class ScriptCompiler
{
    private static MetadataReference[]? CachedReferences;

    private static MetadataReference[] References
    {
        get
        {
            if (CachedReferences != null)
            {
                return CachedReferences;
            }

            var Built = new List<MetadataReference>();

            // Every framework assembly the host resolved (BCL).
            string Tpa = AppContext.GetData("TRUSTED_PLATFORM_ASSEMBLIES") as string ?? string.Empty;
            foreach (string EntryPath in Tpa.Split(Path.PathSeparator))
            {
                if (EntryPath.Length == 0)
                {
                    continue;
                }
                try
                {
                    Built.Add(MetadataReference.CreateFromFile(EntryPath));
                }
                catch
                {
                    // Skip unreadable entries.
                }
            }

            // The engine API assembly (LuminaSharp) so scripts can reference its base classes + generated bindings.
            string SelfPath = typeof(Host).Assembly.Location;
            if (!string.IsNullOrEmpty(SelfPath) && File.Exists(SelfPath))
            {
                Built.Add(MetadataReference.CreateFromFile(SelfPath));
            }

            CachedReferences = Built.ToArray();
            return CachedReferences;
        }
    }

    // False for a native library that ships beside a package's assemblies, which scripts load but the compiler cannot read.
    internal static bool IsManaged(string FilePath)
    {
        using FileStream Stream = File.OpenRead(FilePath);
        using var Image = new PEReader(Stream);
        try
        {
            return Image.HasMetadata;
        }
        catch (BadImageFormatException)
        {
            // Left to the compiler when it claims to be an assembly, so the error names the damaged file.
            return FilePath.EndsWith(".dll", StringComparison.OrdinalIgnoreCase);
        }
    }

    // Optimized unless a .NET debugger is attached, since unoptimized script code runs several times slower and editor profiling would measure that. Attach, then reload scripts, to read every local.
    public static bool bOptimize => ScriptManager.bPackaging || !System.Diagnostics.Debugger.IsAttached;

    // Null for a reference built from an image (a sibling unit), which can never shadow a framework assembly.
    private static string? SimpleName(MetadataReference Reference)
    {
        if (Reference is PortableExecutableReference Pe && !string.IsNullOrEmpty(Pe.FilePath))
        {
            return Path.GetFileNameWithoutExtension(Pe.FilePath);
        }
        return null;
    }

    // The generated IDE project adds the same imports as Using items, so IntelliSense agrees with this compile.
    public const string ScriptGlobalUsings = "global using static LuminaSharp.ObjectCore;\nglobal using static LuminaSharp.ESpecifier;";

    internal static CSharpParseOptions ParseOptions { get; } = new(LanguageVersion.Latest);

    // The trees every unit compiles beside its own sources.
    internal static IEnumerable<SyntaxTree> SupportTrees(string AssemblyName, IReadOnlyList<(string Path, string Text)> Sources)
    {
        // Routed value mirrors carry bool fields, and only with runtime marshalling off is their managed layout the sequential one C++ shares.
        if (!Sources.Any(Source => Source.Text.Contains("DisableRuntimeMarshalling", StringComparison.Ordinal)))
        {
            yield return CSharpSyntaxTree.ParseText(
                SourceText.From("[assembly: System.Runtime.CompilerServices.DisableRuntimeMarshalling]", Encoding.UTF8),
                ParseOptions, path: AssemblyName + ".Marshalling.g.cs");
        }

        // LoadObject<T>(Path) and [Property(Editable)] read as they do in C++, with no qualifier, in every script.
        yield return CSharpSyntaxTree.ParseText(
            SourceText.From(ScriptGlobalUsings, Encoding.UTF8), ParseOptions, path: AssemblyName + ".GlobalUsings.g.cs");
    }

    internal static CSharpCompilationOptions CompilationOptions(bool bOptimizeOutput)
    {
        return new CSharpCompilationOptions(
                OutputKind.DynamicallyLinkedLibrary,
                optimizationLevel: bOptimizeOutput ? OptimizationLevel.Release : OptimizationLevel.Debug,
                allowUnsafe: true,
                nullableContextOptions: NullableContextOptions.Enable)
            // The NativeCall generator gives every script assembly its own copy of the attribute on purpose.
            .WithSpecificDiagnosticOptions(new Dictionary<string, ReportDiagnostic> { ["CS0436"] = ReportDiagnostic.Suppress });
    }

    // The framework and engine references plus ExtraReferences. With documentation, the engine reference carries LuminaSharp.xml for hovers.
    internal static MetadataReference[] ReferencesWith(IReadOnlyList<MetadataReference>? ExtraReferences, bool bWithDocumentation)
    {
        IEnumerable<MetadataReference> Base = References;
        string SelfPath = typeof(Host).Assembly.Location;
        string DocumentationPath = Path.ChangeExtension(SelfPath, ".xml");
        if (bWithDocumentation && File.Exists(SelfPath) && File.Exists(DocumentationPath))
        {
            Base = Base
                .Where(Reference => Reference is not PortableExecutableReference Pe || !string.Equals(Pe.FilePath, SelfPath, StringComparison.OrdinalIgnoreCase))
                .Append(MetadataReference.CreateFromFile(SelfPath, documentation: new FileDocumentationProvider(DocumentationPath)));
        }
        if (ExtraReferences == null || ExtraReferences.Count == 0)
        {
            return Base.ToArray();
        }

        // A package shipping its own copy of a framework assembly has to win, or Roslyn sees two of one identity.
        var Shadowed = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (MetadataReference Reference in ExtraReferences)
        {
            if (SimpleName(Reference) is { } Name)
            {
                Shadowed.Add(Name);
            }
        }
        return Base
            .Where(Reference => SimpleName(Reference) is not { } Name || !Shadowed.Contains(Name))
            .Concat(ExtraReferences)
            .ToArray();
    }

    /// Compiles all sources into a PE plus its PDB, or null on error (diagnostics logged). ExtraReferences are the dependency units' emitted images.
    public static FScriptImage? Compile(string AssemblyName, IReadOnlyList<(string Path, string Text)> Sources,
        IReadOnlyList<MetadataReference>? ExtraReferences = null, ScriptAnalyzers? Analyzers = null)
    {
        // Roslyn refuses to emit debug info for source text with no encoding, because it cannot checksum it (CS8055).
        SyntaxTree[] Trees = Sources
            .Select(Source => CSharpSyntaxTree.ParseText(SourceText.From(Source.Text, Encoding.UTF8), ParseOptions, path: Source.Path))
            .Concat(SupportTrees(AssemblyName, Sources))
            .ToArray();

        MetadataReference[] AllReferences = ReferencesWith(ExtraReferences, false);
        bool bHadError = Analyzers != null && RunUnitAnalyzers(AssemblyName, Analyzers, AllReferences, ref Trees);

        // Each stored field becomes its native-backed property here, the only compilation ever loaded, the probe compilation just giving the rewriter a semantic model.
        var RewriteErrors = new List<string>();
        var Probe = CSharpCompilation.Create(AssemblyName, Trees, AllReferences,
            new CSharpCompilationOptions(OutputKind.DynamicallyLinkedLibrary, allowUnsafe: true));
        Probe = ScriptNameLiterals.Hoist(Probe, AssemblyName);
        Trees = Probe.SyntaxTrees.Select(Tree => ScriptPropertyRewriter.Rewrite(Probe, Tree, RewriteErrors)).ToArray();

        if (RewriteErrors.Count > 0)
        {
            foreach (string Error in RewriteErrors)
            {
                Native.Log(ELogLevel.Error, "C# script property: " + Error);
            }
            return null;
        }

        var Compilation = CSharpCompilation.Create(AssemblyName, Trees, AllReferences, CompilationOptions(bOptimize));

        CSharpGeneratorDriver.Create(SourceGenerators)
            .RunGeneratorsAndUpdateCompilation(Compilation, out Compilation Compiled, out ImmutableArray<Diagnostic> GeneratorDiagnostics);
        bHadError |= Report("generator", GeneratorDiagnostics);

        using var PeStream = new MemoryStream();
        using var PdbStream = new MemoryStream();
        EmitResult Result = Compiled.Emit(PeStream, PdbStream,
            options: new EmitOptions(debugInformationFormat: DebugInformationFormat.PortablePdb));
        bHadError |= Report("compile", Result.Diagnostics);

        if (Result.Success && !bHadError)
        {
            return new FScriptImage(PeStream.ToArray(), PdbStream.ToArray());
        }
        return null;
    }

    // Runs a unit's own generators and analyzers over its scripts as written, since the rewrite after this turns their fields into properties.
    private static bool RunUnitAnalyzers(string AssemblyName, ScriptAnalyzers Analyzers, MetadataReference[] AllReferences, ref SyntaxTree[] Trees)
    {
        var Written = CSharpCompilation.Create(AssemblyName, Trees, AllReferences, CompilationOptions(bOptimize));
        CSharpGeneratorDriver.Create(Analyzers.Generators, parseOptions: ParseOptions)
            .RunGeneratorsAndUpdateCompilation(Written, out Compilation Generated, out ImmutableArray<Diagnostic> GeneratorDiagnostics);
        bool bHadError = Report("generator", GeneratorDiagnostics);

        // What a generator wrote joins the scripts, so it can declare a [Property] like any of them.
        Trees = Generated.SyntaxTrees.ToArray();

        if (Analyzers.bHasAnalyzers)
        {
            CSharpGeneratorDriver.Create(SourceGenerators).RunGeneratorsAndUpdateCompilation(Generated, out Compilation Whole, out _);
            bHadError |= Report("analyzer", Analyzers.Diagnose(Whole));
        }
        return bHadError;
    }

    // Logs a stage's errors and warnings, true when any is an error.
    private static bool Report(string Stage, IEnumerable<Diagnostic> Diagnostics)
    {
        bool bHadError = false;
        foreach (Diagnostic Diagnostic in Diagnostics)
        {
            if (Diagnostic.Severity == DiagnosticSeverity.Error)
            {
                bHadError = true;
                Native.Log(ELogLevel.Error, $"C# {Stage}: {Diagnostic}");
                ExplainShadowedGameNamespace(Diagnostic);
            }
            else if (Diagnostic.Severity == DiagnosticSeverity.Warning && !IsAssignedByEngine(Diagnostic))
            {
                Native.Log(ELogLevel.Warn, $"C# {Stage}: {Diagnostic}");
            }
        }
        return bHadError;
    }

    // An [Element] field is filled when its UI document loads, so a never-assigned warning is wrong about it.
    internal static bool IsAssignedByEngine(Diagnostic Diagnostic)
    {
        if (Diagnostic.Id != "CS0649" || Diagnostic.Location.SourceTree is not { } Tree)
        {
            return false;
        }
        SyntaxNode Node = Tree.GetRoot().FindNode(Diagnostic.Location.SourceSpan);
        FieldDeclarationSyntax? Field = Node.FirstAncestorOrSelf<FieldDeclarationSyntax>();
        return Field != null && Field.AttributeLists.SelectMany(List => List.Attributes)
            .Any(Attribute => Attribute.Name.ToString() is "Element" or "ElementAttribute" or "LuminaSharp.Element");
    }

    // CS0234 names the missing member, never the shadowing namespace that actually caused it.
    private static void ExplainShadowedGameNamespace(Diagnostic Diagnostic)
    {
        string Message = Diagnostic.GetMessage();
        string? Shadowed = Message.Contains("namespace 'Engine'") ? "Engine" : Message.Contains("namespace 'Game'") ? "Game" : null;
        if (Diagnostic.Id != "CS0234" || Shadowed == null)
        {
            return;
        }

        Native.Log(ELogLevel.Error,
            $"C# compile: '{Shadowed}' here is your own namespace, which hides LuminaSharp.{Shadowed}. Rename the "
            + $"namespace (the template uses GameScripts), or write global::LuminaSharp.{Shadowed}.");
    }

    private static ImmutableArray<ISourceGenerator>? CachedGenerators;

    internal static ImmutableArray<ISourceGenerator> SourceGenerators => CachedGenerators ??= LoadGenerators();

    internal static string GeneratorPath =>
        Path.Combine(Path.GetDirectoryName(typeof(Host).Assembly.Location) ?? string.Empty, "LuminaSharp.Generators.dll");

    // Declared beside the generators, which this assembly loads rather than references.
    private const string EngineOnlyAttributeName = "EngineOnlyAttribute";

    private static ImmutableArray<ISourceGenerator> LoadGenerators()
    {
        try
        {
            string GeneratorPath = ScriptCompiler.GeneratorPath;
            if (!File.Exists(GeneratorPath))
            {
                Native.Log(ELogLevel.Warn,
                    $"Source generator not found at '{GeneratorPath}'; routed [NativeCall] bindings won't compile in scripts.");
                return ImmutableArray<ISourceGenerator>.Empty;
            }

            // Load into LuminaSharp's OWN ALC (not Default) so the generator's Microsoft.CodeAnalysis binds to the same instance, else IIncrementalGenerator has a different type identity.
            AssemblyLoadContext Context = AssemblyLoadContext.GetLoadContext(typeof(Host).Assembly) ?? AssemblyLoadContext.Default;
            Type[] Types = Context.LoadFromAssemblyPath(GeneratorPath).GetTypes();
            Type? EngineOnly = Array.Find(Types, Type => Type.Name == EngineOnlyAttributeName);
            return ScriptAnalyzers.GeneratorsIn(Types.Where(Type => EngineOnly == null || !Type.IsDefined(EngineOnly, false)));
        }
        catch (Exception Exception)
        {
            string Reason = (Exception as ReflectionTypeLoadException)?.LoaderExceptions.FirstOrDefault()?.Message ?? Exception.Message;
            Native.Log(ELogLevel.Error, $"Failed to load script source generators, so scripts using the features they implement will not compile: {Reason}");
            return ImmutableArray<ISourceGenerator>.Empty;
        }
    }
}
