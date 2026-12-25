using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;

namespace LuminaSharp;

// Interns each string literal a script uses as an FName once per load, which a per-frame query would otherwise encode, hash and look up on every call.
internal static class ScriptNameLiterals
{
    private const string HolderName = "__ScriptNameLiterals";

    public static CSharpCompilation Hoist(CSharpCompilation Probe, string AssemblyName)
    {
        if (Probe.GetTypeByMetadataName(typeof(Lumina.FName).FullName!) is not { } NameType)
        {
            return Probe;
        }

        var Indices = new Dictionary<string, int>();
        CSharpCompilation Result = Probe;
        foreach (SyntaxTree Tree in Probe.SyntaxTrees)
        {
            SyntaxNode Root = Tree.GetRoot();
            LiteralExpressionSyntax[] Candidates = Root.DescendantNodes().OfType<LiteralExpressionSyntax>().Where(MayBeName).ToArray();
            if (Candidates.Length == 0)
            {
                continue;
            }

            SemanticModel Model = Probe.GetSemanticModel(Tree);
            LiteralExpressionSyntax[] Names = Candidates.Where(Literal => IsName(Model, Literal, NameType)).ToArray();
            if (Names.Length == 0)
            {
                continue;
            }

            SyntaxNode Rewritten = Root.ReplaceNodes(Names, (Literal, _) => Reference(Indices, Literal));
            Result = Result.ReplaceSyntaxTree(Tree,
                CSharpSyntaxTree.Create((CSharpSyntaxNode)Rewritten, (CSharpParseOptions?)Tree.Options, Tree.FilePath, Encoding.UTF8));
        }
        return Indices.Count > 0 ? Result.AddSyntaxTrees(Holder(Indices, AssemblyName)) : Result;
    }

    // A syntax screen, so a literal that cannot become a name binds nothing. A member initializer already runs once, and a [Property] one is copied out by the rewriter.
    private static bool MayBeName(LiteralExpressionSyntax Literal)
    {
        if (!Literal.IsKind(SyntaxKind.StringLiteralExpression) || Literal.Token.Text.Contains('\n'))
        {
            return false;
        }

        bool bConvertible = Literal.Parent switch
        {
            BinaryExpressionSyntax Binary => Binary.IsKind(SyntaxKind.EqualsExpression) || Binary.IsKind(SyntaxKind.NotEqualsExpression),
            ArgumentSyntax or AssignmentExpressionSyntax or InitializerExpressionSyntax or ExpressionElementSyntax
                or EqualsValueClauseSyntax or ReturnStatementSyntax or ArrowExpressionClauseSyntax => true,
            _ => false,
        };
        return bConvertible && Literal.FirstAncestorOrSelf<MemberDeclarationSyntax>() switch
        {
            BaseFieldDeclarationSyntax => false,
            PropertyDeclarationSyntax { Initializer: { } Initializer } => !Initializer.Span.Contains(Literal.Span),
            _ => true,
        };
    }

    // An unresolved call reports the overload it guessed, which a hoisted name would turn into the one chosen.
    private static bool IsName(SemanticModel Model, LiteralExpressionSyntax Literal, INamedTypeSymbol NameType)
    {
        return SymbolEqualityComparer.Default.Equals(Model.GetTypeInfo(Literal).ConvertedType, NameType)
            && (Literal.Parent is not ArgumentSyntax { Parent.Parent: { } Call } || Model.GetSymbolInfo(Call).Symbol != null);
    }

    private static ExpressionSyntax Reference(Dictionary<string, int> Indices, LiteralExpressionSyntax Literal)
    {
        ref int Index = ref CollectionsMarshal.GetValueRefOrAddDefault(Indices, Literal.Token.ValueText, out bool bKnown);
        if (!bKnown)
        {
            Index = Indices.Count - 1;
        }
        return SyntaxFactory.ParseExpression($"global::{HolderName}.N{Index}").WithTriviaFrom(Literal);
    }

    private static SyntaxTree Holder(Dictionary<string, int> Indices, string AssemblyName)
    {
        var Source = new StringBuilder();
        Source.Append("internal static class ").AppendLine(HolderName).AppendLine("{");
        foreach ((string Name, int Index) in Indices)
        {
            Source.Append("    public static readonly global::Lumina.FName N").Append(Index)
                  .Append(" = new(").Append(SymbolDisplay.FormatLiteral(Name, true)).AppendLine(");");
        }
        Source.AppendLine("}");
        return CSharpSyntaxTree.ParseText(Source.ToString(), ScriptCompiler.ParseOptions, AssemblyName + ".Names.g.cs", Encoding.UTF8);
    }
}
