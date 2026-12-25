using System;
using System.Collections.Generic;
using System.Collections.Immutable;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Threading;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Diagnostics;

namespace LuminaSharp;

// The generators and analyzers one script unit brings, which unload with this and never lock the files they came from.
internal sealed class ScriptAnalyzers : IDisposable
{
    private const string CompilerFolderPrefix = "roslyn";

    public ImmutableArray<ISourceGenerator> Generators { get; }

    private readonly ImmutableArray<DiagnosticAnalyzer> Analyzers;
    private readonly ScriptLoadContext Context;

    private ScriptAnalyzers(ScriptLoadContext Context, ImmutableArray<ISourceGenerator> Generators, ImmutableArray<DiagnosticAnalyzer> Analyzers)
    {
        this.Context = Context;
        this.Generators = Generators;
        this.Analyzers = Analyzers;
    }

    public bool bHasAnalyzers => !Analyzers.IsEmpty;

    // Null for a unit that declares none.
    public static ScriptAnalyzers? Load(ScriptAssemblyUnit? Unit)
    {
        if (Unit == null || Unit.Analyzers.Count == 0)
        {
            return null;
        }

        var Context = new ScriptLoadContext(Unit.Name + ".Analyzers", bReferencesFromMemory: true);
        List<string> Files = ForThisCompiler(Unit.Analyzers);

        // The declared files first, so a helper lying beside one never stands in for another that was named.
        foreach (string File in Files.Concat(Files.Select(Path.GetDirectoryName).Distinct().SelectMany(SiblingsIn)))
        {
            Context.RegisterReference(File);
        }

        var Types = new List<Type>();
        foreach (string File in Files)
        {
            try
            {
                Assembly Loaded = Context.LoadFromAssemblyName(new AssemblyName(Path.GetFileNameWithoutExtension(File)));
                Types.AddRange(ScriptManager.SafeGetTypes(Loaded, File));
            }
            catch (Exception Exception)
            {
                Native.Log(ELogLevel.Error, $"C#: analyzer '{File}' of '{Unit.Name}' could not be loaded: {Exception.Message}");
            }
        }
        return new ScriptAnalyzers(Context, GeneratorsIn(Types), AnalyzersIn(Types));
    }

    public static ImmutableArray<ISourceGenerator> GeneratorsIn(IEnumerable<Type> Types)
    {
        return Types
            .Where(Type => Type.GetCustomAttribute<GeneratorAttribute>() is { } Declared && Declared.Languages.Contains(LanguageNames.CSharp))
            .Select(Create)
            .Select(Instance => Instance is IIncrementalGenerator Incremental ? Incremental.AsSourceGenerator() : Instance as ISourceGenerator)
            .OfType<ISourceGenerator>()
            .ToImmutableArray();
    }

    private static ImmutableArray<DiagnosticAnalyzer> AnalyzersIn(IEnumerable<Type> Types)
    {
        return Types
            .Where(Type => Type.GetCustomAttribute<DiagnosticAnalyzerAttribute>() is { } Declared && Declared.Languages.Contains(LanguageNames.CSharp))
            .Select(Create)
            .OfType<DiagnosticAnalyzer>()
            .ToImmutableArray();
    }

    // What the analyzers report across Compilation, or in one script alone when its model is given.
    public ImmutableArray<Diagnostic> Diagnose(Compilation Compilation, SemanticModel? Script = null)
    {
        if (!bHasAnalyzers)
        {
            return ImmutableArray<Diagnostic>.Empty;
        }

        CompilationWithAnalyzers Run = Compilation.WithAnalyzers(Analyzers);
        if (Script == null)
        {
            return Run.GetAnalyzerDiagnosticsAsync().GetAwaiter().GetResult();
        }
        return Run.GetAnalyzerSyntaxDiagnosticsAsync(Script.SyntaxTree, CancellationToken.None).GetAwaiter().GetResult()
            .AddRange(Run.GetAnalyzerSemanticDiagnosticsAsync(Script, null, CancellationToken.None).GetAwaiter().GetResult());
    }

    public void Dispose()
    {
        Context.Unload();
    }

    private static object? Create(Type Type)
    {
        try
        {
            return Type.IsAbstract ? null : Activator.CreateInstance(Type);
        }
        catch (Exception Exception)
        {
            Native.Log(ELogLevel.Error, $"C#: '{Type.FullName}' could not be created: {(Exception.InnerException ?? Exception).Message}");
            return null;
        }
    }

    private static IEnumerable<string> SiblingsIn(string? Directory)
    {
        return Directory is { Length: > 0 } ? System.IO.Directory.EnumerateFiles(Directory, "*.dll") : Array.Empty<string>();
    }

    // A package can carry a build per compiler version, of which only the newest one this compiler can run belongs here.
    private static List<string> ForThisCompiler(IReadOnlyList<string> Files)
    {
        Version Compiler = typeof(Compilation).Assembly.GetName().Version!;
        var Newest = new Dictionary<string, Version>(StringComparer.OrdinalIgnoreCase);
        foreach (string File in Files)
        {
            if (TargetCompiler(File) is var (Package, Target) && Target <= Compiler && (!Newest.TryGetValue(Package, out Version? Best) || Target > Best))
            {
                Newest[Package] = Target;
            }
        }
        return Files
            .Where(File => TargetCompiler(File) is not var (Package, Target) || (Newest.TryGetValue(Package, out Version? Best) && Target == Best))
            .ToList();
    }

    // The compiler version a file's roslynX.Y folder names and the path above that folder, or null outside one.
    private static (string Package, Version Target)? TargetCompiler(string File)
    {
        string[] Segments = File.Replace('\\', '/').Split('/');
        for (int Index = Segments.Length - 2; Index >= 0; --Index)
        {
            if (Segments[Index].StartsWith(CompilerFolderPrefix, StringComparison.OrdinalIgnoreCase)
                && Version.TryParse(Segments[Index].AsSpan(CompilerFolderPrefix.Length), out Version? Target))
            {
                return (string.Join('/', Segments.Take(Index)), Target);
            }
        }
        return null;
    }
}
