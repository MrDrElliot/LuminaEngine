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

        MetadataReference[] Tooling =
        {
            MetadataReference.CreateFromFile(typeof(Compilation).Assembly.Location),
            MetadataReference.CreateFromFile(typeof(CSharpCompilation).Assembly.Location),
        };
        if (ScriptCompiler.Compile("ToolingProbe", Sources, Tooling) is not { } Image)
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
}
