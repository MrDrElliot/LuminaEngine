using System.Collections.Generic;
using System.Collections.Immutable;
using System.Linq;
using System.Text;
using LuminaSharp.ScriptProperties;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Text;

namespace LuminaSharp.Generators;

// A [Reflect] root or native struct extension is a handle over memory native mints from its fields, and a component is that memory itself.
[Generator]
public sealed class ScriptStructGenerator : IIncrementalGenerator
{
    private static readonly DiagnosticDescriptor NotPartial = new(
        id: "LUM0110",
        title: "Script struct must be partial",
        messageFormat: "Script struct '{0}' lives in native memory, so it must be partial for the engine to add the handle it views that memory through",
        category: "LuminaSharp",
        defaultSeverity: DiagnosticSeverity.Error,
        isEnabledByDefault: true);

    private static readonly DiagnosticDescriptor Nested = new(
        id: "LUM0111",
        title: "Script struct must be top level",
        messageFormat: "Script struct '{0}' is nested inside another type. Declare it at namespace scope, where its name is the identity an asset stores.",
        category: "LuminaSharp",
        defaultSeverity: DiagnosticSeverity.Error,
        isEnabledByDefault: true);

    private static readonly DiagnosticDescriptor NotCallable = new(
        id: "LUM0113",
        title: "Script struct function cannot be called from outside",
        messageFormat: "'{0}' takes or returns something that cannot be passed to it when a page or native code calls it. Numbers, bool, enums, strings, objects and plain structs can be.",
        category: "LuminaSharp",
        defaultSeverity: DiagnosticSeverity.Error,
        isEnabledByDefault: true);

    private sealed record Model(string Name, SourceSpot Where, DiagnosticDescriptor? Error, string Hint = "", string Source = "", string? ReadAccess = null);

    public void Initialize(IncrementalGeneratorInitializationContext Context)
    {
        IncrementalValueProvider<ImmutableArray<Model?>> Structs = Context.SyntaxProvider
            .CreateSyntaxProvider(
                static (Node, _) => Node is StructDeclarationSyntax { BaseList: not null, AttributeLists.Count: > 0 },
                static (Syntax, _) => Syntax.SemanticModel.GetDeclaredSymbol((StructDeclarationSyntax)Syntax.Node) is INamedTypeSymbol Symbol && IsNativeBackedStruct(Symbol) ? Describe(Symbol) : null)
            .Where(static Struct => Struct != null)
            .Collect();

        Context.RegisterSourceOutput(Structs, static (Output, Models) =>
        {
            foreach (Model Struct in Models.Distinct().Cast<Model>().Where(Struct => Struct.Error == null))
            {
                Output.AddSource(Struct.Hint + ".ScriptStruct.g.cs", SourceText.From(Struct.Source, Encoding.UTF8));
                if (Struct.ReadAccess != null)
                {
                    Output.AddSource(Struct.Hint + ".ReadAccess.g.cs", SourceText.From(Struct.ReadAccess, Encoding.UTF8));
                }
            }
        });

        Context.RegisterSourceOutput(Structs.Combine(Context.CompilationProvider), static (Output, Input) =>
        {
            foreach (Model Struct in Input.Left.Distinct().Cast<Model>().Where(Struct => Struct.Error != null))
            {
                Output.ReportDiagnostic(Diagnostic.Create(Struct.Error!, Struct.Where.ToLocation(Input.Right), Struct.Name));
            }
        });
    }

    private static bool IsNativeBackedStruct(INamedTypeSymbol Symbol)
    {
        return ScriptPropertyClassifier.FindAttribute(Symbol, ScriptPropertyTypeNames.ReflectAttribute) != null
            && Symbol.AllInterfaces.Any(Interface => Interface.OriginalDefinition.ToDisplayString() is ScriptPropertyTypeNames.Extends or ScriptPropertyTypeNames.Component
                || (Interface.OriginalDefinition.ToDisplayString() == ScriptPropertyTypeNames.NativeStructRoot && SymbolEqualityComparer.Default.Equals(Interface.TypeArguments[0], Symbol)));
    }

    private static Model Describe(INamedTypeSymbol Symbol)
    {
        SourceSpot Where = SourceSpot.Of(Symbol);
        bool bPartial = Symbol.DeclaringSyntaxReferences.All(Reference =>
            Reference.GetSyntax() is StructDeclarationSyntax Declaration && Declaration.Modifiers.Any(SyntaxKind.PartialKeyword));
        if (!bPartial)
        {
            return new Model(Symbol.Name, Where, NotPartial);
        }
        if (Symbol.ContainingType != null)
        {
            return new Model(Symbol.Name, Where, Nested);
        }

        string Name = Symbol.Name;
        string Namespace = Symbol.ContainingNamespace.IsGlobalNamespace ? string.Empty : Symbol.ContainingNamespace.ToDisplayString();
        string Hint = (Namespace.Length > 0 ? Namespace + "." : string.Empty) + Name;
        var Source = new StringBuilder();
        Source.AppendLine("// <auto-generated/>");
        Source.AppendLine("#nullable enable");
        if (Namespace.Length > 0)
        {
            Source.Append("namespace ").Append(Namespace).AppendLine(";");
        }
        List<(string Name, string Body)> Invokers = new();
        foreach (IMethodSymbol Method in Symbol.GetMembers().OfType<IMethodSymbol>().Where(Method => !Method.IsStatic && IsCalledFromOutside(Symbol, Method)))
        {
            string Shown = Symbol.Name + "." + (Method.AssociatedSymbol?.Name ?? Method.Name);
            if (Invokers.Any(Known => Known.Name == Method.Name))
            {
                continue;
            }
            string? Body = Method.IsGenericMethod ? null : ScriptFunctionInvokerGenerator.Invoker(Method, "__Invoke_" + Method.Name, TargetOf(Symbol), "ScriptFunctionDispatch.EnterStructFunction()", "ReportStructException(typeof(" + Symbol.Name + ")");
            if (Body == null)
            {
                return new Model(Shown, SourceSpot.Of(Method), NotCallable);
            }
            Invokers.Add((Method.Name, Body));
        }
        if (ScriptPropertyClassifier.IsComponent(Symbol))
        {
            EmitComponent(Source, Symbol, Invokers);
            return new Model(Name, Where, null, Hint, Source.ToString(), ReadAccess(Symbol));
        }
        Source.Append(Invokers.Count > 0 ? "unsafe partial struct " : "partial struct ").Append(Name).Append(" : global::LuminaSharp.INativeStruct<").Append(Name).AppendLine(">");
        Source.AppendLine("{");
        Source.AppendLine("    private readonly global::LuminaSharp.NativeRef __Ref;");
        Source.Append("    public ").Append(Name).AppendLine("(global::LuminaSharp.NativeRef Ref) { __Ref = Ref; }");
        Source.Append("    public ").Append(Name).AppendLine("(nint Address) : this(new global::LuminaSharp.NativeRef(Address)) { }");
        Source.AppendLine(IsFree(Symbol, "Ref")
            ? "    public readonly global::LuminaSharp.NativeRef Ref => __Ref;"
            : "    readonly global::LuminaSharp.NativeRef global::LuminaSharp.INativeStruct.Ref => __Ref;");
        EmitNativeName(Source, Symbol, "INativeStruct");
        if (IsFree(Symbol, "IsValid"))
        {
            Source.AppendLine("    public readonly bool IsValid => __Ref.IsValid;");
        }
        Source.AppendLine("    private readonly nint __Self => __Ref.Address;");
        Source.AppendLine("    private readonly bool __HasNativeStorage => !__Ref.IsNull;");
        EmitCopyFrom(Source, Symbol, string.Empty);
        EmitInvokers(Source, Symbol, Invokers);
        Source.AppendLine("}");
        return new Model(Name, Where, null, Hint, Source.ToString());
    }

    // A component is the memory it is called on, while any other struct is a handle to it.
    private static string TargetOf(INamedTypeSymbol Symbol)
    {
        return ScriptPropertyClassifier.IsComponent(Symbol)
            ? "ref " + Symbol.Name + " __target = ref global::System.Runtime.CompilerServices.Unsafe.AsRef<" + Symbol.Name + ">((void*)__instance);"
            : "var __target = new " + Symbol.Name + "(__instance);";
    }

    // The same methods TypeLibrary describes to native, which are [Function] ones, those a [Property] names and bound values that are worked out.
    private static bool IsCalledFromOutside(INamedTypeSymbol Symbol, IMethodSymbol Method)
    {
        if (Method.AssociatedSymbol is IPropertySymbol Computed)
        {
            return Method.MethodKind == MethodKind.PropertyGet && IsWorkedOut(Computed)
                && ScriptPropertyClassifier.SpecifiersOf(Computed, ScriptPropertyTypeNames.PropertyAttribute)?.Contains("Bind") == true
                && !ScriptPropertyTypeNames.IsViewAccess(ScriptPropertyClassifier.Classify(Computed.Type).Access);
        }
        return Method.MethodKind == MethodKind.Ordinary
            && (ScriptPropertyClassifier.FindAttribute(Method, ScriptPropertyTypeNames.FunctionAttribute) != null || IsNamedByProperty(Symbol, Method.Name));
    }

    // A stored value is a field, or has a setter or a ref to it once the script compiler has rewritten it.
    private static bool IsWorkedOut(ISymbol Member) => Member is IPropertySymbol { SetMethod: null, RefKind: RefKind.None };

    private static bool IsNamedByProperty(INamedTypeSymbol Symbol, string Method)
    {
        return Symbol.GetMembers().Any(Member => ScriptPropertyClassifier.FindAttribute(Member, ScriptPropertyTypeNames.PropertyAttribute) is { } Property
            && new[] { "Change", "Validate", "EditValidate" }.Any(Key => ScriptPropertyClassifier.NamedArgument(Property, Key) as string == Method));
    }

    private static void EmitInvokers(StringBuilder Source, INamedTypeSymbol Symbol, List<(string Name, string Body)> Invokers)
    {
        if (Invokers.Count == 0)
        {
            return;
        }
        foreach ((string _, string Body) in Invokers)
        {
            Source.Append(Body);
        }
        Source.AppendLine("    [global::System.Runtime.CompilerServices.ModuleInitializer]");
        Source.AppendLine("    internal static void __RegisterInvokers()");
        Source.AppendLine("    {");
        foreach ((string Name, string _) in Invokers)
        {
            Source.Append("        global::LuminaSharp.ScriptInvokerRegistry.Register(typeof(").Append(Symbol.Name).Append("), \"").Append(Name)
                .Append("\", (nint)(delegate* unmanaged<nint, nint, int*, void>)&__Invoke_").Append(Name).AppendLine(");");
        }
        Source.AppendLine("    }");
    }

    // A member the author declared keeps its name, so the helper called the same steps aside.
    private static bool IsFree(INamedTypeSymbol Symbol, string Helper) => Symbol.GetMembers(Helper).IsEmpty;

    private static void EmitNativeName(StringBuilder Source, INamedTypeSymbol Symbol, string Interface)
    {
        string Member = IsFree(Symbol, "NativeName") ? "public static string NativeName" : $"static string global::LuminaSharp.{Interface}<{Symbol.Name}>.NativeName";
        Source.Append("    ").Append(Member).Append(" => \"").Append(Symbol.Name).AppendLine("\";");
    }

    private static void EmitCopyFrom(StringBuilder Source, INamedTypeSymbol Symbol, string Modifier)
    {
        if (IsFree(Symbol, "CopyFrom"))
        {
            Source.Append("    public readonly void CopyFrom(").Append(Modifier).Append(Symbol.Name)
                .Append(" Source) => global::LuminaSharp.Native.StructAssign(__Self, Source.__Self, \"").Append(Symbol.Name).AppendLine("\");");
        }
    }

    // A component is only ever reached in place, so its own address is the storage, and the private constructor only satisfies field initializers.
    private static void EmitComponent(StringBuilder Source, INamedTypeSymbol Symbol, List<(string Name, string Body)> Invokers)
    {
        string Name = Symbol.Name;
        Source.Append("unsafe partial struct ").AppendLine(Name);
        Source.AppendLine("{");
        Source.Append("    private ").Append(Name).AppendLine("(global::LuminaSharp.NativeRef __Unused) { }");
        EmitNativeName(Source, Symbol, "IComponent");
        Source.AppendLine("    private readonly nint __Self => (nint)global::System.Runtime.CompilerServices.Unsafe.AsPointer(ref global::System.Runtime.CompilerServices.Unsafe.AsRef(in this));");
        EmitCopyFrom(Source, Symbol, "in ");
        EmitReadOnlyView(Source, Symbol);
        EmitInvokers(Source, Symbol, Invokers);
        Source.AppendLine("}");
    }

    // A component's storage seen through ref readonly values, which Read<T> hands out per row, so it holds the bare address rather than a tracked handle.
    private static void EmitReadOnlyView(StringBuilder Source, INamedTypeSymbol Symbol)
    {
        string Name = Symbol.Name;
        Source.AppendLine("    public readonly struct ReadOnly");
        Source.AppendLine("    {");
        Source.AppendLine("        private readonly nint __Address;");
        Source.AppendLine("        public ReadOnly(global::LuminaSharp.NativeRef Ref) { __Address = Ref.Address; }");
        Source.AppendLine("        public ReadOnly(nint Address) { __Address = Address; }");
        Source.Append("        private ref ").Append(Name).Append(" __Owner => ref global::System.Runtime.CompilerServices.Unsafe.AsRef<").Append(Name).AppendLine(">((void*)__Address);");
        Source.Append("        public static implicit operator ReadOnly(in ").Append(Name).AppendLine(" Value) => new(Value.__Self);");
        // A stored member is a field in the authored source and a property once the script compiler has rewritten it.
        foreach (ISymbol Stored in Symbol.GetMembers())
        {
            ITypeSymbol? FieldType = Stored switch
            {
                IFieldSymbol { IsStatic: false, IsConst: false, IsImplicitlyDeclared: false } Field => Field.Type,
                IPropertySymbol { IsStatic: false } Property when ScriptPropertyClassifier.FindAttribute(Property, ScriptPropertyTypeNames.PropertyAttribute) != null => Property.Type,
                _ => null,
            };
            if (FieldType == null)
            {
                continue;
            }
            string Member = SyntaxFacts.GetKeywordKind(Stored.Name) != SyntaxKind.None ? "@" + Stored.Name : Stored.Name;
            string Type = FieldType.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
            if (IsWorkedOut(Stored))
            {
                Source.Append("        public ").Append(Type).Append(' ').Append(Member).Append(" => __Owner.").Append(Member).AppendLine(";");
                continue;
            }
            switch (ScriptPropertyClassifier.ClassifyMember(Stored, FieldType).Access)
            {
                case EScriptAccess.Blittable or EScriptAccess.Enum:
                    Source.Append("        public ref readonly ").Append(Type).Append(' ').Append(Member).Append(" => ref __Owner.").Append(Member).AppendLine(";");
                    break;
                case EScriptAccess.MarshalledStruct or EScriptAccess.String or EScriptAccess.AssetPath or EScriptAccess.Object or EScriptAccess.ObjectPtr:
                    Source.Append("        public ").Append(Type).Append(' ').Append(Member).Append(" => __Owner.").Append(Member).AppendLine(";");
                    break;
                case EScriptAccess.NativeStruct when !FieldType.GetTypeMembers("ReadOnly").IsEmpty:
                    Source.Append("        public ").Append(Type).Append(".ReadOnly ").Append(Member).Append(" => __Owner.").Append(Member).AppendLine(";");
                    break;
            }
        }
        Source.AppendLine("    }");
    }

    // Beside the generic extensions in LuminaSharp, so it is found in the same scope wherever Read<T> is.
    private static string ReadAccess(INamedTypeSymbol Symbol)
    {
        string Type = Symbol.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
        string Access = Symbol.DeclaredAccessibility == Accessibility.Public ? "public" : "internal";
        var Source = new StringBuilder();
        Source.AppendLine("// <auto-generated/>");
        Source.AppendLine("namespace LuminaSharp");
        Source.AppendLine("{");
        Source.AppendLine("    [global::System.ComponentModel.EditorBrowsable(global::System.ComponentModel.EditorBrowsableState.Never)]");
        Source.Append("    ").Append(Access).Append(" static class ").Append(Type.Replace("global::", string.Empty).Replace('.', '_')).AppendLine("ParamAccess");
        Source.AppendLine("    {");
        Source.Append("        extension(Read<").Append(Type).Append("> Term) { public ").Append(Type).AppendLine(".ReadOnly Value => new(Term.Address); }");
        Source.AppendLine("    }");
        Source.AppendLine("}");
        return Source.ToString();
    }
}
