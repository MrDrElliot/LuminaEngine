using System.Collections.Generic;
using System.Collections.Immutable;
using System.Linq;
using System.Text;
using System.Threading;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Text;
using LuminaSharp.ScriptProperties;

namespace LuminaSharp.Generators;

// A typed entry point per [Function], so dispatch neither reflects nor boxes an argument per call.
[Generator]
public sealed class ScriptFunctionInvokerGenerator : IIncrementalGenerator
{
    private const string FunctionAttribute = "LuminaSharp.FunctionAttribute";

    private static readonly DiagnosticDescriptor Overloaded = new(
        id: "LUM0130",
        title: "Overloaded [Function] name",
        messageFormat: "[Function] '{0}' is declared more than once in '{1}'. A reflected function is looked up by name from native and from the dispatcher, so an overload cannot be told apart and none of them is reflected. Give each one its own name.",
        category: "LuminaSharp",
        defaultSeverity: DiagnosticSeverity.Error,
        isEnabledByDefault: true);

    public void Initialize(IncrementalGeneratorInitializationContext context)
    {
        IncrementalValuesProvider<Model?> Models = context.SyntaxProvider.ForAttributeWithMetadataName(
            FunctionAttribute,
            predicate: static (Node, _) => Node is MethodDeclarationSyntax,
            transform: static (Context, Token) => BuildModel(Context, Token));

        context.RegisterSourceOutput(Models.Collect(), static (Output, All) => Emit(Output, All));
    }

    private sealed record Model(string OwnerFullyQualified, string OwnerHint, string Function, string Body, Diagnostic? Error = null);

    // Null for anything the frame cannot hand over without its property, which keeps the reflection path.
    private static Model? BuildModel(GeneratorAttributeSyntaxContext Context, CancellationToken Token)
    {
        if (Context.TargetSymbol is not IMethodSymbol Method || Method.IsStatic)
        {
            return null;
        }
        if (ScriptPropertyClassifier.HasAttributedTwin(Method, FunctionAttribute))
        {
            Diagnostic Error = Diagnostic.Create(Overloaded, Method.Locations.FirstOrDefault(), Method.Name, Method.ContainingType.Name);
            return new Model(string.Empty, string.Empty, string.Empty, string.Empty, Error);
        }
        // IsGenericType also covers a type nested inside a generic one, whose type parameters the invoker class cannot name.
        if (Method.IsGenericMethod || Method.ContainingType.IsGenericType)
        {
            return null;
        }

        // A struct in native memory has its own, generated inside of it.
        INamedTypeSymbol Owner = Method.ContainingType;
        if (!ScriptPropertyClassifier.IsNativeObject(Owner) || !IsReachable(Method))
        {
            return null;
        }
        string OwnerName = Owner.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
        string Target = "var __target = (" + OwnerName + ")global::System.Runtime.InteropServices.GCHandle.FromIntPtr(__instance).Target!;";
        string? Body = Invoker(Method, "Invoke_" + Method.Name, Target, "ScriptFunctionDispatch.EnterFunction(__target)", "ReportFunctionException(__target");
        return Body == null ? null : new Model(OwnerName, Owner.ToDisplayString().Replace('.', '_'), Method.Name, Body);
    }

    // An entry point native calls directly, so it has to make the GC transition. Null for a signature the frame cannot hand over.
    internal static string? Invoker(IMethodSymbol Method, string Name, string Target, string Enter, string Report)
    {
        SymbolDisplayFormat Qualified = SymbolDisplayFormat.FullyQualifiedFormat;
        var Reads = new List<string>();
        var WriteBacks = new List<string>();
        var CallArguments = new List<string>();

        for (int Index = 0; Index < Method.Parameters.Length; ++Index)
        {
            IParameterSymbol Parameter = Method.Parameters[Index];
            // A struct view reads in place from its slot, but writing one back is a copy only the property can make.
            bool bViewable = Parameter.RefKind is RefKind.None or RefKind.In or RefKind.RefReadOnlyParameter;
            if (!TryFrameType(Parameter.Type, Qualified, bViewable, out string TypeName, out bool bIsBool))
            {
                return null;
            }

            bool bMarshalled = IsMarshalledType(Parameter.Type);

            string Local = "__a" + Index;
            string Slot = "(void*)(__frame + __offsets[" + Index + "])";
            string Address = "__frame + __offsets[" + Index + "]";

            if (Parameter.RefKind == RefKind.Out)
            {
                Reads.Add(TypeName + " " + Local + " = default" + (bMarshalled ? "!" : string.Empty) + ";");
            }
            else if (bMarshalled)
            {
                Reads.Add(TypeName + " " + Local + " = global::LuminaSharp.ElementMarshal.Read<" + TypeName + ">("
                    + Address + ");");
            }
            else if (bIsBool)
            {
                Reads.Add("bool " + Local + " = global::System.Runtime.CompilerServices.Unsafe.ReadUnaligned<byte>("
                    + Slot + ") != 0;");
            }
            else
            {
                Reads.Add(TypeName + " " + Local + " = global::System.Runtime.CompilerServices.Unsafe.ReadUnaligned<"
                    + TypeName + ">(" + Slot + ");");
            }

            if (Parameter.RefKind is RefKind.Out or RefKind.Ref)
            {
                WriteBacks.Add(bMarshalled
                    ? "global::LuminaSharp.ElementMarshal.Write<" + TypeName + ">(" + Address + ", " + Local + ");"
                    : WriteStatement(Slot, Local, TypeName, bIsBool));
            }

            CallArguments.Add(RefPrefix(Parameter.RefKind) + Local);
        }

        string Call = Method.AssociatedSymbol is IPropertySymbol Property ? "__target." + Property.Name : "__target." + Method.Name + "(" + string.Join(", ", CallArguments) + ")";
        string Invocation = Call + ";";
        string ReturnWrite = string.Empty;
        if (!Method.ReturnsVoid)
        {
            if (!TryFrameType(Method.ReturnType, Qualified, false, out string ReturnType, out bool bReturnIsBool))
            {
                return null;
            }

            string ReturnSlot = "(void*)(__frame + __offsets[" + Method.Parameters.Length + "])";
            string ReturnAddress = "__frame + __offsets[" + Method.Parameters.Length + "]";
            Invocation = ReturnType + " __result = " + Call + ";";
            ReturnWrite = IsMarshalledType(Method.ReturnType)
                ? "global::LuminaSharp.ElementMarshal.Write<" + ReturnType + ">(" + ReturnAddress + ", __result);"
                : WriteStatement(ReturnSlot, "__result", ReturnType, bReturnIsBool);
        }

        var Builder = new StringBuilder();
        Builder.Append("        [global::System.Runtime.InteropServices.UnmanagedCallersOnly]\n");
        Builder.Append("        private static void ").Append(Name)
               .Append("(nint __instance, nint __frame, int* __offsets)\n        {\n");
        Builder.Append("            ").Append(Target).Append('\n');
        Builder.Append("            using var __scope = global::LuminaSharp.").Append(Enter).Append(";\n");
        Builder.Append("            try\n            {\n");
        foreach (string Read in Reads)
        {
            Builder.Append("                ").Append(Read).Append('\n');
        }
        Builder.Append("                ").Append(Invocation).Append('\n');
        foreach (string Write in WriteBacks)
        {
            Builder.Append("                ").Append(Write).Append('\n');
        }
        if (ReturnWrite.Length > 0)
        {
            Builder.Append("                ").Append(ReturnWrite).Append('\n');
        }
        Builder.Append("            }\n            catch (global::System.Exception __e)\n            {\n");
        Builder.Append("                global::LuminaSharp.ScriptFunctionDispatch.").Append(Report).Append(", \"").Append(Method.Name).Append("\", __e);\n");
        Builder.Append("            }\n        }\n");

        return Builder.ToString();
    }

    // The invoker is a separate class, so a private or protected method or owner keeps the reflection path.
    private static bool IsReachable(ISymbol Symbol)
    {
        for (ISymbol? Current = Symbol; Current != null && Current is not INamespaceSymbol; Current = Current.ContainingSymbol)
        {
            if (Current.DeclaredAccessibility is Accessibility.Private or Accessibility.Protected or Accessibility.ProtectedAndInternal)
            {
                return false;
            }
        }
        return true;
    }

    private static string RefPrefix(RefKind Kind)
    {
        return Kind switch
        {
            RefKind.Out => "out ",
            RefKind.Ref => "ref ",
            RefKind.In or RefKind.RefReadOnlyParameter => "in ",
            _ => string.Empty,
        };
    }

    private static string WriteStatement(string Slot, string Value, string TypeName, bool bIsBool)
    {
        return bIsBool
            ? "global::System.Runtime.CompilerServices.Unsafe.WriteUnaligned<byte>(" + Slot + ", " + Value
                + " ? (byte)1 : (byte)0);"
            : "global::System.Runtime.CompilerServices.Unsafe.WriteUnaligned<" + TypeName + ">(" + Slot + ", "
                + Value + ");";
    }

    // The shared classifier decides the kind, and this narrows it to the slots a frame binds without a token.
    private static bool TryFrameType(ITypeSymbol Type, SymbolDisplayFormat Qualified, bool bViewable, out string Name, out bool bIsBool)
    {
        Name = string.Empty;
        bIsBool = Type.SpecialType == SpecialType.System_Boolean;

        if (Type is IPointerTypeSymbol || IsStringHandle(Type))
        {
            return false;
        }

        EScriptAccess Access = ScriptPropertyClassifier.Classify(Type).Access;
        if (Access == EScriptAccess.NativeStruct && !bViewable)
        {
            return false;
        }

        switch (Access)
        {
            case EScriptAccess.NativeStruct:
            case EScriptAccess.Blittable:
            case EScriptAccess.Enum:
            case EScriptAccess.String:
            case EScriptAccess.Object:
                Name = bIsBool ? "bool"
                    : Type.SpecialType == SpecialType.System_String ? "string"
                    : Type.ToDisplayString(Qualified);
                return true;

            default:
                return false;
        }
    }

    // A blittable slot folds back to the same unaligned read, so every kind can go through one call.
    private static bool IsMarshalledType(ITypeSymbol Type)
    {
        if (IsStringHandle(Type))
        {
            return false;
        }

        EScriptAccess Access = ScriptPropertyClassifier.Classify(Type).Access;
        return Access is EScriptAccess.String or EScriptAccess.Object or EScriptAccess.NativeStruct;
    }

    // A frame binds a managed string but not the FString handle, which the property classifier calls one kind.
    private static bool IsStringHandle(ITypeSymbol Type)
    {
        return Type.ToDisplayString() == ScriptPropertyTypeNames.FString;
    }

    private static void Emit(SourceProductionContext Output, ImmutableArray<Model?> All)
    {
        IEnumerable<Model> Models = All.Where(M => M is not null).Select(M => M!);
        foreach (Model Refused in Models.Where(M => M.Error is not null))
        {
            Output.ReportDiagnostic(Refused.Error!);
        }

        foreach (IGrouping<string, Model> Group in Models.Where(M => M.Error is null).GroupBy(M => M.OwnerFullyQualified))
        {
            List<Model> Entries = Group.ToList();
            Model First = Entries[0];
            var Builder = new StringBuilder();
            Builder.Append("// <auto-generated/>\n#nullable enable\n");
            Builder.Append("namespace LuminaSharp.Generated\n{\n");
            Builder.Append("    internal static unsafe class ScriptInvokers_").Append(First.OwnerHint).Append('\n');
            Builder.Append("    {\n");

            foreach (Model Entry in Entries)
            {
                Builder.Append(Entry.Body);
            }

            Builder.Append("        [global::System.Runtime.CompilerServices.ModuleInitializer]\n");
            Builder.Append("        internal static void Register()\n        {\n");
            foreach (Model Entry in Entries)
            {
                Builder.Append("            global::LuminaSharp.ScriptInvokerRegistry.Register(typeof(")
                       .Append(Entry.OwnerFullyQualified).Append("), \"").Append(Entry.Function)
                       .Append("\", (nint)(delegate* unmanaged<nint, nint, int*, void>)&Invoke_")
                       .Append(Entry.Function).Append(");\n");
            }
            Builder.Append("        }\n    }\n}\n");

            Output.AddSource("ScriptInvokers_" + First.OwnerHint + ".g.cs",
                SourceText.From(Builder.ToString(), Encoding.UTF8));
        }
    }
}
