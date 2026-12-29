using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;

namespace LuminaSharp;

// Compiles one source file as a script unit of its own, for the hooks that check what a script turns into.
internal static class ScriptProbe
{
    public static FScriptImage? Compile(string Name, string Source, MetadataReference[]? References = null)
        => ScriptCompiler.Compile(Name, new[] { (Name + ".cs", Source) }, References);

    // Returns what Check says about the compiled types before they are unloaded, or a negative number when Source did not compile or Check threw.
    public static int Run(string Name, string Source, Func<Type[], int> Check, MetadataReference[]? References = null, string? Library = null)
    {
        if (Compile(Name, Source, References) is not { } Image)
        {
            return -1;
        }

        var Context = new ScriptLoadContext(Name);
        if (Library != null)
        {
            Context.RegisterReference(Library);
        }
        try
        {
            return Check(Context.LoadScriptAssembly(Name, Image).GetTypes());
        }
        catch (Exception Error)
        {
            Native.Log(ELogLevel.Error, $"{Name} threw {Error}");
            return -2;
        }
        finally
        {
            Context.Unload();
        }
    }
}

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

    private const string NameLiterals = """
        using System.Collections.Generic;
        using Lumina;

        public static class NameLiteralUses
        {
            private static readonly FName Field = "Field";
            private static string Which(FName Name) => "name";
            private static string Which(string Text) => "text";
            private static string Text(FName Name) => Name.ToString();
            private static FName Returned() => "Returned";

            public static int Run()
            {
                int Failures = 0;
                Failures |= Text("Argument") == "Argument" && Text("Argument") == "Argument" ? 0 : 1;
                Failures |= Returned().ToString() == "Returned" && Field.ToString() == "Field" ? 0 : 2;
                Failures |= Which("Plain") == "text" ? 0 : 4;

                FName Assigned = "First";
                Assigned = "Second";
                Failures |= Assigned == "Second" && Assigned != "First" ? 0 : 8;

                FName[] Listed = { "A", "B" };
                List<FName> Collected = ["A", "B"];
                Failures |= Listed[1] == Collected[1] && Listed[0] != Collected[1] ? 0 : 16;

                var Keyed = new Dictionary<FName, int> { ["Key"] = 3 };
                Failures |= Keyed["Key"] == 3 ? 0 : 32;
                Failures |= Text(@"Quote ""and"" \slash") == "Quote \"and\" \\slash" ? 0 : 64;
                return Failures;
            }
        }
        """;

    // Failure bits for the ways a script passes text as an FName, each of which has to mean what it did before the compiler shared them.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_ScriptNameLiterals() => ScriptProbe.Run("NameLiteralUses", NameLiterals, Types =>
    {
        string[] Shared = Types.Where(Type => Type.Name == "__ScriptNameLiterals")
            .SelectMany(Type => Type.GetFields()).Select(Field => Field.GetValue(null)!.ToString()!).ToArray();
        int Failures = Shared.Count(Name => Name == "Argument") == 1 ? 0 : 1 << 8;
        Failures |= Shared.Contains("Plain") || Shared.Contains("Field") ? 1 << 9 : 0;
        return Failures | (int)Types.First(Type => Type.Name == "NameLiteralUses").GetMethod("Run")!.Invoke(null, null)!;
    });

    // Failure bits for a unit that names the compiler, which only the editor references let it do and which must be the engine's own copy.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_EditorUnitSharesTheCompiler()
    {
        if (ScriptProbe.Compile("ToolingPlainProbe", Probe) != null)
        {
            return 1;
        }

        return ScriptProbe.Run("ToolingProbe", Probe, Types =>
        {
            MethodInfo Count = Types.First(Type => Type.Name == "ToolingProbe").GetMethod("CountClasses")!;
            if (Count.GetParameters()[0].ParameterType != typeof(CSharpCompilation))
            {
                return 2;
            }
            CSharpCompilation Given = CSharpCompilation.Create("Given", new[] { CSharpSyntaxTree.ParseText("class A {} class B {}") });
            return (int)Count.Invoke(null, new object[] { Given })! == 2 ? 0 : 4;
        }, CompilerReferences());
    }

    private const string NativeLibraryUse = """
        using System.Runtime.InteropServices;

        public static unsafe class NativeLibraryUse
        {
            [DllImport("LuminaNativeProbe", EntryPoint = "GetFileVersionInfoSizeW")]
            private static extern uint Bare(char* FileName, uint* Handle);

            [DllImport("LuminaNativeProbe.dll", EntryPoint = "GetFileVersionInfoSizeW")]
            private static extern uint WithExtension(char* FileName, uint* Handle);

            public static bool Run(string FileName)
            {
                uint Handle;
                fixed (char* Name = FileName)
                {
                    return Bare(Name, &Handle) > 0 && WithExtension(Name, &Handle) > 0;
                }
            }
        }
        """;

    // Failure bits for a native library that came with a script package, found by its name wherever it was restored to.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_ScriptNativeLibrary()
    {
        if (!OperatingSystem.IsWindows())
        {
            return 0;
        }

        string Folder = Directory.CreateTempSubdirectory("LuminaNativeProbe").FullName;
        string Library = Path.Combine(Folder, "LuminaNativeProbe.dll");
        string System32 = Path.Combine(Environment.SystemDirectory, "version.dll");
        File.Copy(System32, Library);

        int Failures = ScriptCompiler.IsManaged(Library) || !ScriptCompiler.IsManaged(typeof(Host).Assembly.Location) ? 1 : 0;
        Failures |= ScriptProbe.Run("NativeLibraryUse", NativeLibraryUse, Types =>
            (bool)Types.First(Type => Type.Name == "NativeLibraryUse").GetMethod("Run")!.Invoke(null, new object[] { System32 })! ? 0 : 2, null, Library);

        // Windows keeps the file open until every load of it is released, and refuses one release too many.
        IntPtr Loaded = NativeLibrary.Load(Library);
        try
        {
            while (true)
            {
                NativeLibrary.Free(Loaded);
            }
        }
        catch (InvalidOperationException)
        {
        }
        Directory.Delete(Folder, true);
        return Failures;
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
            if (ScriptProbe.Compile("AnalyzerProbe", AnalyzerProbe, CompilerReferences()) is not { } Built)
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

        int Failures = ScriptProbe.Run("ValidatedProbe", Usable, Types =>
        {
            TypeDescription Described = new TypeLibrary(Types).Describe(Types.First(Type => Type.Name == "ValidatedProbe"));
            ScriptProperty Speed = Described.Properties.First(Property => Property.Name == "Speed");
            bool bNamed = Speed.ExtraMeta?.Any(Meta => Meta.Key == "EditValidate" && Meta.Value == "CheckSpeed") == true;
            return (bNamed ? 0 : 1) | (Described.Functions.Any(Function => Function.Name == "CheckSpeed") ? 0 : 2);
        });
        Failures |= ScriptProbe.Compile("MistypedProbe", WrongArgument) == null ? 0 : 4;
        Failures |= ScriptProbe.Compile("UnnamedProbe", NoSuchMethod) == null ? 0 : 8;
        return Failures;
    }

    // Failure bits for what an RPC may take, since one native cannot send would otherwise only ever run where it is called.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_CompileRpcParameters()
    {
        static bool Compiles(string Name, string Parameter) => ScriptProbe.Compile(Name, $$"""
            using LuminaSharp;
            using Lumina;
            using System.Collections.Generic;
            public partial class {{Name}} : CEntityScript
            {
                [Rpc.Host] public void Ask({{Parameter}}) { }
            }
            """) != null;

        int Failures = Compiles("RpcPlainProbe", "int Count, string Text, FName Name, FEntity Target, FVector3 At, float? Maybe") ? 0 : 1;
        Failures |= Compiles("RpcArrayProbe", "int[] Counts") ? 2 : 0;
        Failures |= Compiles("RpcListProbe", "List<int> Counts") ? 4 : 0;
        Failures |= Compiles("RpcObjectProbe", "object Anything") ? 8 : 0;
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
            public partial class ProbeStep : CPackageStep
            {
                [Property] public CTexture? Asset;
                public override void OnBeforeCook()
                {
                    AddAsset("/Game/Content/Extra/");
                    AddAsset("/Game/Content/Winter/", "Winter");
                    AddFile(Package.OutputDirectory + "/Notes.txt", "/Extras/Notes.txt");
                }
                public override void OnCookAsset() => AddInfo("Cooked.");
                public override void OnPackaged() => AddWarning(Package.Executable);
            }
            public partial class ProbeStorage : CSaveStorage
            {
                public override void OnWrite(SSaveRequest Request) => Send(Request.Id, Request.SlotName, Request.Bytes.AsSpan().ToArray());
                public override void OnRead(SSaveRequest Request) => base.OnRead(Request);
                private async void Send(uint Id, string Slot, byte[] Bytes)
                {
                    await System.Threading.Tasks.Task.Delay(1);
                    FinishRead(Id, Bytes);
                    AddSlotName(Id, Slot);
                    Finish(Id, true);
                }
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

        int Failures = ScriptProbe.Run("ExtensionProbe", Usable, Types =>
        {
            var Library = new TypeLibrary(Types);
            Type Find(string Name) => Types.First(Type => Type.Name == Name);
            ScriptProperty? PropertyOf(string Name, string Property) => Library.Describe(Find(Name)).Properties.FirstOrDefault(Candidate => Candidate.Name == Property);
            bool bNamed = PropertyOf("CustomizedProbe", "Speed")!.ExtraMeta?.Any(Meta => Meta.Key == "Customization" && Meta.Value == NativeTypeName.Of(Find("ProbeCustomization"))) == true;
            return (bNamed ? 0 : 1) | (PropertyOf("ProbeCustomization", "Value") != null ? 0 : 2) | (PropertyOf("ProbeValidator", "Asset") != null ? 0 : 4);
        });
        Failures |= ScriptProbe.Compile("MistypedProbe", WrongValue) == null ? 0 : 8;
        Failures |= ScriptProbe.Compile("UnrelatedProbe", NotACustomization) == null ? 0 : 16;
        return Failures;
    }
}
