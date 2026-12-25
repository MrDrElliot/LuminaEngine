using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;

namespace LuminaSharp;

internal static unsafe class ScriptToolingTestHooks
{
    private const string Probe = """
        using System.Linq;
        using Microsoft.CodeAnalysis.CSharp;
        using Microsoft.CodeAnalysis.CSharp.Syntax;

        public static class ToolingProbe
        {
            public static int CountClasses(CSharpCompilation Compilation)
                => Compilation.SyntaxTrees.Sum(Tree => Tree.GetRoot().DescendantNodes().OfType<ClassDeclarationSyntax>().Count());
        }
        """;

    private static MetadataReference[] CompilerReferences() => new MetadataReference[]
    {
        MetadataReference.CreateFromFile(typeof(Compilation).Assembly.Location),
        MetadataReference.CreateFromFile(typeof(CSharpCompilation).Assembly.Location),
    };

    // Failure bits for a unit that names the compiler, which only the editor references let it do and which must be the engine's own copy.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_EditorUnitSharesTheCompiler()
    {
        (string, string)[] Sources = { ("ToolingProbe.cs", Probe) };
        if (ScriptCompiler.Compile("ToolingPlainProbe", Sources) != null)
        {
            return 1;
        }

        if (ScriptCompiler.Compile("ToolingProbe", Sources, CompilerReferences()) is not { } Image)
        {
            return 2;
        }

        var Context = new ScriptLoadContext("ToolingProbe");
        try
        {
            MethodInfo Count = Context.LoadScriptAssembly("ToolingProbe", Image).GetType("ToolingProbe")!.GetMethod("CountClasses")!;
            if (Count.GetParameters()[0].ParameterType != typeof(CSharpCompilation))
            {
                return 4;
            }
            CSharpCompilation Given = CSharpCompilation.Create("Given", new[] { CSharpSyntaxTree.ParseText("class A {} class B {}") });
            return (int)Count.Invoke(null, new object[] { Given })! == 2 ? 0 : 8;
        }
        catch (Exception Error)
        {
            Native.Log(ELogLevel.Error, "ToolingProbe threw " + Error);
            return 16;
        }
        finally
        {
            Context.Unload();
        }
    }

    // Failure bits for the compilation a tool is handed, which carries unsaved text and, for an editor unit alone, the compiler.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_ScriptWorkspaceCompilation()
    {
        const string Compiler = "Microsoft.CodeAnalysis.CSharp.CSharpCompilation";
        string Root = Path.Combine(Path.GetTempPath(), "LuminaWorkspaceProbe");
        string Runtime = Path.Combine(Root, "Thing.cs");
        string Tool = Path.Combine(Root, "Editor", "ThingTool.cs");

        var Service = new ScriptLanguageService();
        Service.SetUnits(new[]
        {
            new ScriptAssemblyUnit { Name = "WorkspaceProbe", Dependencies = Array.Empty<string>(), Sources = new[] { (Runtime, "public class Thing {}") } },
            new ScriptAssemblyUnit
            {
                Name = "WorkspaceProbe.Editor",
                Dependencies = new[] { "WorkspaceProbe" },
                Sources = new[] { (Tool, "public class ThingTool {}") },
                References = new[] { typeof(Compilation).Assembly.Location, typeof(CSharpCompilation).Assembly.Location },
            },
        });

        int Failures = Service.CompilationOf("NoSuchUnit") == null ? 0 : 1;
        if (Service.CompilationOf("WorkspaceProbe") is not { } Plain || Service.CompilationOf("WorkspaceProbe.Editor") is not { } Editor)
        {
            return Failures | 2;
        }
        Failures |= Plain.SyntaxTrees.Any(Tree => Tree.FilePath == Runtime) && Plain.GetTypeByMetadataName("Thing") != null ? 0 : 4;
        Failures |= Plain.GetTypeByMetadataName(Compiler) == null ? 0 : 8;
        Failures |= Editor.GetTypeByMetadataName(Compiler) != null ? 0 : 16;

        Service.Query(EScriptQuery.Sync, Runtime, "public class Thing {} public class Unsaved {}", 0);
        Failures |= Service.CompilationOf("WorkspaceProbe")?.GetTypeByMetadataName("Unsaved") != null ? 0 : 32;
        return Failures;
    }

    private const string AnalyzerProbe = """
        using System.Collections.Immutable;
        using Microsoft.CodeAnalysis;
        using Microsoft.CodeAnalysis.Diagnostics;

        [Generator]
        public sealed class ProbeGenerator : IIncrementalGenerator
        {
            public void Initialize(IncrementalGeneratorInitializationContext Context)
                => Context.RegisterPostInitializationOutput(Output => Output.AddSource("Probe.g.cs",
                    "public partial class GeneratedProbe : Lumina.CEntityScript { [LuminaSharp.Property] public float FromGenerator = 3.0f; }"));
        }

        [DiagnosticAnalyzer(LanguageNames.CSharp)]
        public sealed class ProbeAnalyzer : DiagnosticAnalyzer
        {
            private static readonly DiagnosticDescriptor Rule = new("PROBE001", "Forbidden", "'{0}' is forbidden", "Probe", DiagnosticSeverity.Error, true);

            public override ImmutableArray<DiagnosticDescriptor> SupportedDiagnostics => ImmutableArray.Create(Rule);

            public override void Initialize(AnalysisContext Context)
            {
                Context.ConfigureGeneratedCodeAnalysis(GeneratedCodeAnalysisFlags.None);
                Context.RegisterSymbolAction(Found =>
                {
                    if (Found.Symbol.Name == "Forbidden")
                    {
                        Found.ReportDiagnostic(Diagnostic.Create(Rule, Found.Symbol.Locations[0], Found.Symbol.Name));
                    }
                }, SymbolKind.NamedType);
            }
        }
        """;

    // Failure bits for a unit bringing its own generator and analyzer, laid out as a package that carries a build per compiler version.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_UnitAnalyzers()
    {
        const string Allowed = "public partial class GeneratedProbe { public float Twice() => FromGenerator * 2.0f; }";
        const string Refused = Allowed + " public class Forbidden {}";

        string Root = Path.Combine(Path.GetTempPath(), "LuminaAnalyzerProbe_" + Guid.NewGuid().ToString("N"));
        string Usable = Path.Combine(Root, "roslyn4.0", "cs", "AnalyzerProbe.dll");
        string TooNew = Path.Combine(Root, "roslyn99.0", "cs", "AnalyzerProbe.dll");
        string Script = Path.Combine(Root, "GeneratedProbe.cs");
        try
        {
            if (ScriptCompiler.Compile("AnalyzerProbe", new[] { ("AnalyzerProbe.cs", AnalyzerProbe) }, CompilerReferences()) is not { } Built)
            {
                return 1;
            }
            Directory.CreateDirectory(Path.GetDirectoryName(Usable)!);
            Directory.CreateDirectory(Path.GetDirectoryName(TooNew)!);
            File.WriteAllBytes(Usable, Built.Pe);
            File.WriteAllText(TooNew, "a build this compiler must never open");

            var Unit = new ScriptAssemblyUnit { Name = "AnalyzedProbe", Dependencies = Array.Empty<string>(), Sources = new[] { (Script, Allowed) }, Analyzers = new[] { TooNew, Usable } };
            using ScriptAnalyzers? Analyzers = ScriptAnalyzers.Load(Unit);
            if (Analyzers == null || Analyzers.Generators.Length != 1 || !Analyzers.bHasAnalyzers)
            {
                return 2;
            }

            int Failures = 0;
            var Context = new ScriptLoadContext("AnalyzedProbe");
            try
            {
                // Stored natively, so the rewrite turned the generated field into a property like any authored one.
                bool bRewritten = ScriptCompiler.Compile("AnalyzedProbe", Unit.Sources, null, Analyzers) is { } Image
                    && Context.LoadScriptAssembly("AnalyzedProbe", Image).GetType("GeneratedProbe")?.GetProperty("FromGenerator") != null;
                Failures |= bRewritten ? 0 : 4;
            }
            finally
            {
                Context.Unload();
            }
            Failures |= ScriptCompiler.Compile("AnalyzedProbeRefused", new[] { (Script, Refused) }, null, Analyzers) == null ? 0 : 8;

            var Service = new ScriptLanguageService();
            Service.SetUnits(new[] { Unit });
            Service.CompilationOf(Unit.Name);
            string Clean = Service.Query(EScriptQuery.Diagnostics, Script, Allowed, 0) ?? "not ready";
            string Flagged = Service.Query(EScriptQuery.Diagnostics, Script, Refused, 0) ?? "not ready";
            Failures |= Clean.Length == 0 ? 0 : 16;
            Failures |= Flagged.Contains("PROBE001") || Flagged.Contains("is forbidden") ? 0 : 32;

            // A generator project in the same solution rebuilds this file while the editor runs.
            using (new FileStream(Usable, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
            {
            }
            Service.SetUnits(Array.Empty<ScriptAssemblyUnit>());
            return Failures;
        }
        catch (Exception Error)
        {
            Native.Log(ELogLevel.Error, "AnalyzerProbe threw " + Error);
            return 64;
        }
        finally
        {
            Directory.Delete(Root, true);
        }
    }

    // Failure bits for EditValidate on a script property, which native reads as metadata and calls as a reflected function.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_CompileEditValidate()
    {
        const string Usable = """
            using LuminaSharp;
            public partial class ValidatedProbe : Lumina.CEntityScript
            {
                [Property(EditValidate = nameof(CheckSpeed))] public float Speed;
                private string CheckSpeed(float Proposed) => Proposed < 0.0f ? "Speed cannot be negative." : "";
            }
            """;
        const string WrongArgument = """
            using LuminaSharp;
            public partial class MistypedProbe : Lumina.CEntityScript
            {
                [Property(EditValidate = nameof(CheckSpeed))] public float Speed;
                private string CheckSpeed(int Proposed) => "";
            }
            """;
        const string NoSuchMethod = """
            using LuminaSharp;
            public partial class UnnamedProbe : Lumina.CEntityScript
            {
                [Property(EditValidate = "Missing")] public float Speed;
            }
            """;

        if (ScriptCompiler.Compile("ValidatedProbe", new[] { ("ValidatedProbe.cs", Usable) }) is not { } Image)
        {
            return 1;
        }

        int Failures = 0;
        var Context = new ScriptLoadContext("ValidatedProbe");
        try
        {
            Type[] Types = Context.LoadScriptAssembly("ValidatedProbe", Image).GetTypes();
            TypeDescription Described = new TypeLibrary(Types).Describe(Types.First(Type => Type.Name == "ValidatedProbe"));
            ScriptProperty Speed = Described.Properties.First(Property => Property.Name == "Speed");
            Failures |= Speed.ExtraMeta?.Any(Meta => Meta.Key == "EditValidate" && Meta.Value == "CheckSpeed") == true ? 0 : 2;
            Failures |= Described.Functions.Any(Function => Function.Name == "CheckSpeed") ? 0 : 4;
        }
        finally
        {
            Context.Unload();
        }
        Failures |= ScriptCompiler.Compile("MistypedProbe", new[] { ("MistypedProbe.cs", WrongArgument) }) == null ? 0 : 8;
        Failures |= ScriptCompiler.Compile("UnnamedProbe", new[] { ("UnnamedProbe.cs", NoSuchMethod) }) == null ? 0 : 16;
        return Failures;
    }

    // Failure bits for a C# validator and a C# customization, from the compile to what native reads about each.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_CompileEditorExtensions()
    {
        const string Usable = """
            using LuminaSharp;
            using Lumina;
            public partial class ProbeCustomization : CPropertyCustomization
            {
                [Property] public float Value;
                public override void Draw()
                {
                    float Edited = Value;
                    if (ImGui.DragFloat("##Value", ref Edited))
                    {
                        Value = Edited;
                    }
                }
            }
            public partial class ProbeValidator : CAssetValidator
            {
                [Property] public CTexture? Asset;
                public override void Validate() => AddError("Checked.");
            }
            public partial class CustomizedProbe : CEntityScript
            {
                [Property(Customization = typeof(ProbeCustomization))] public float Speed;
            }
            """;
        const string WrongValue = """
            using LuminaSharp;
            public partial class ProbeCustomization : Lumina.CPropertyCustomization
            {
                [Property] public float Value;
            }
            public partial class MistypedProbe : Lumina.CEntityScript
            {
                [Property(Customization = typeof(ProbeCustomization))] public int Speed;
            }
            """;
        const string NotACustomization = """
            using LuminaSharp;
            public partial class UnrelatedProbe : Lumina.CEntityScript
            {
                [Property] public float Value;
                [Property(Customization = typeof(UnrelatedProbe))] public float Speed;
            }
            """;

        if (ScriptCompiler.Compile("ExtensionProbe", new[] { ("ExtensionProbe.cs", Usable) }) is not { } Image)
        {
            return 1;
        }

        int Failures = 0;
        var Context = new ScriptLoadContext("ExtensionProbe");
        try
        {
            Type[] Types = Context.LoadScriptAssembly("ExtensionProbe", Image).GetTypes();
            var Library = new TypeLibrary(Types);
            Type Find(string Name) => Types.First(Type => Type.Name == Name);
            ScriptProperty Speed = Library.Describe(Find("CustomizedProbe")).Properties.First(Property => Property.Name == "Speed");
            Failures |= Speed.ExtraMeta?.Any(Meta => Meta.Key == "Customization" && Meta.Value == NativeTypeName.Of(Find("ProbeCustomization"))) == true ? 0 : 2;
            Failures |= Library.Describe(Find("ProbeCustomization")).Properties.Any(Property => Property.Name == "Value") ? 0 : 4;
            Failures |= Library.Describe(Find("ProbeValidator")).Properties.Any(Property => Property.Name == "Asset") ? 0 : 8;
        }
        finally
        {
            Context.Unload();
        }
        Failures |= ScriptCompiler.Compile("MistypedProbe", new[] { ("MistypedProbe.cs", WrongValue) }) == null ? 0 : 16;
        Failures |= ScriptCompiler.Compile("UnrelatedProbe", new[] { ("UnrelatedProbe.cs", NotACustomization) }) == null ? 0 : 32;
        return Failures;
    }
}
