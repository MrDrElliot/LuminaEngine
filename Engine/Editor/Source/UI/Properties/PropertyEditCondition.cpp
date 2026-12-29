#include "PropertyEditCondition.h"

#include <cctype>
#include <cstdlib>

#include "Core/Object/Class.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "PropertyTable.h"

namespace Lumina::PropertyTableInternal
{
    bool IsIntegerPropertyType(EPropertyTypeFlags Type)
    {
        switch (Type)
        {
        case EPropertyTypeFlags::Int8:
        case EPropertyTypeFlags::Int16:
        case EPropertyTypeFlags::Int32:
        case EPropertyTypeFlags::Int64:
        case EPropertyTypeFlags::UInt8:
        case EPropertyTypeFlags::UInt16:
        case EPropertyTypeFlags::UInt32:
        case EPropertyTypeFlags::UInt64:
        case EPropertyTypeFlags::Bool:
            return true;
        default:
            return false;
        }
    }

    // Any numeric, enum or bool property read as a double, so every comparison shares one path.
    bool TryReadConditionNumber(FProperty* Property, void* ContainerPtr, double& OutValue)
    {
        void* ValuePtr = Property->GetValuePtr<uint8>(ContainerPtr);
        if (ValuePtr == nullptr)
        {
            return false;
        }

        const EPropertyTypeFlags Type = Property->GetType();
        if (Type == EPropertyTypeFlags::Enum)
        {
            FNumericProperty* Inner = static_cast<FEnumProperty*>(Property)->GetInnerProperty();
            if (Inner == nullptr)
            {
                return false;
            }
            OutValue = (double)Inner->GetSignedIntPropertyValue(ValuePtr);
            return true;
        }
        if (Type == EPropertyTypeFlags::Float)
        {
            OutValue = (double)*static_cast<const float*>(ValuePtr);
            return true;
        }
        if (Type == EPropertyTypeFlags::Double)
        {
            OutValue = *static_cast<const double*>(ValuePtr);
            return true;
        }
        if (IsIntegerPropertyType(Type))
        {
            OutValue = (double)static_cast<FNumericProperty*>(Property)->GetSignedIntPropertyValue(ValuePtr);
            return true;
        }
        return false;
    }

    // The literal side of a comparison. Enum terms accept a bare or qualified enumerator.
    bool TryResolveConditionLiteral(FProperty* Property, FStringView Literal, double& OutValue)
    {
        if (Property->GetType() == EPropertyTypeFlags::Enum)
        {
            CEnum* Enum = static_cast<FEnumProperty*>(Property)->GetEnum();
            if (Enum == nullptr)
            {
                return false;
            }

            for (const TPair<FName, uint64>& Entry : Enum->Names)
            {
                const FStringView Name(*Entry.Key);
                const int32 Scope = Name.FindLast("::");
                const bool bMatches = Name == Literal
                    || (Scope != Constants::kIndexNone && Name.Mid(Scope + 2) == Literal);
                if (bMatches)
                {
                    OutValue = (double)Entry.Value;
                    return true;
                }
            }
            return false;
        }

        if (Literal == "true" || Literal == "false")
        {
            OutValue = Literal == "true" ? 1.0 : 0.0;
            return true;
        }

        const FString Text(Literal.GetData(), Literal.Len());
        char* End = nullptr;
        const double Parsed = strtod(*Text, &End);
        if (End == *Text)
        {
            return false;
        }
        OutValue = Parsed;
        return true;
    }

    // A bare property is set when it is a nonzero number, a true bool, a non-null object, a non-empty string or a name other than None.
    bool IsConditionPropertySet(FProperty* Property, void* ContainerPtr)
    {
        switch (Property->GetType())
        {
        case EPropertyTypeFlags::Object:
        {
            TStrongObjectPtr<CObject> Value;
            Property->GetValue(ContainerPtr, &Value);
            return Value != nullptr;
        }
        case EPropertyTypeFlags::String:
        {
            const FString* Value = Property->GetValuePtr<FString>(ContainerPtr);
            return Value != nullptr && !Value->IsEmpty();
        }
        case EPropertyTypeFlags::Name:
        {
            const FName* Value = Property->GetValuePtr<FName>(ContainerPtr);
            return Value != nullptr && !Value->IsNone();
        }
        default:
        {
            double Value = 0.0;
            return TryReadConditionNumber(Property, ContainerPtr, Value) && Value != 0.0;
        }
        }
    }

    bool EvaluateConditionTerm(const FPropertyEditCondition::FTerm& Term, void* ContainerPtr)
    {
        using EOperator = FPropertyEditCondition::EOperator;
        if (Term.Operator == EOperator::Truthy)
        {
            return IsConditionPropertySet(Term.Property, ContainerPtr);
        }

        double Value = 0.0;
        if (!Term.bLiteralResolved || !TryReadConditionNumber(Term.Property, ContainerPtr, Value))
        {
            return false;
        }
        switch (Term.Operator)
        {
        case EOperator::Equals:       return Value == Term.Expected;
        case EOperator::NotEquals:    return Value != Term.Expected;
        case EOperator::Less:         return Value < Term.Expected;
        case EOperator::LessEqual:    return Value <= Term.Expected;
        case EOperator::Greater:      return Value > Term.Expected;
        case EOperator::GreaterEqual: return Value >= Term.Expected;
        default:                      return false;
        }
    }

    // Recursive descent over the condition text, appending nodes and failing the whole condition on anything it cannot read.
    struct FPropertyEditCondition::FParser
    {
        FStringView     Text;
        int32           Pos = 0;
        FProperty*      Source = nullptr;
        TVector<FNode>& Nodes;
        bool            bFailed = false;

        void SkipSpace()
        {
            while (Pos < Text.Len() && (Text[Pos] == ' ' || Text[Pos] == '\t'))
            {
                ++Pos;
            }
        }

        bool Match(FStringView Token)
        {
            SkipSpace();
            if (Text.Mid(Pos).StartsWith(Token))
            {
                Pos += Token.Len();
                return true;
            }
            return false;
        }

        int32 Add(ENodeKind Kind, int32 Left, int32 Right)
        {
            FNode& Node = Nodes.EmplaceGetRef();
            Node.Kind  = Kind;
            Node.Left  = Left;
            Node.Right = Right;
            return Nodes.Num() - 1;
        }

        int32 ParseOr()
        {
            int32 Left = ParseAnd();
            while (!bFailed && Match("||"))
            {
                Left = Add(ENodeKind::Or, Left, ParseAnd());
            }
            return Left;
        }

        int32 ParseAnd()
        {
            int32 Left = ParseUnary();
            while (!bFailed && Match("&&"))
            {
                Left = Add(ENodeKind::And, Left, ParseUnary());
            }
            return Left;
        }

        int32 ParseUnary()
        {
            SkipSpace();
            if (Pos < Text.Len() && Text[Pos] == '!' && (Pos + 1 >= Text.Len() || Text[Pos + 1] != '='))
            {
                ++Pos;
                return Add(ENodeKind::Not, ParseUnary(), -1);
            }
            if (Match("("))
            {
                const int32 Inner = ParseOr();
                bFailed |= !Match(")");
                return Inner;
            }
            return ParseTerm();
        }

        int32 ParseTerm()
        {
            SkipSpace();
            const int32 NameStart = Pos;
            while (Pos < Text.Len() && (std::isalnum((unsigned char)Text[Pos]) || Text[Pos] == '_'))
            {
                ++Pos;
            }
            const FStringView Name = Text.Mid(NameStart, Pos - NameStart);
            CStruct* Owner = Source->GetOwnerStruct();
            FProperty* Property = !Name.IsEmpty() && Owner != nullptr ? Owner->GetProperty(FName(Name)) : nullptr;
            if (Property == nullptr || Property == Source)
            {
                bFailed = true;
                return -1;
            }

            FTerm Term;
            Term.Property = Property;
            struct FOperatorToken { const char* Token; EOperator Operator; };
            constexpr FOperatorToken Operators[] = {
                { "==", EOperator::Equals }, { "!=", EOperator::NotEquals }, { "<=", EOperator::LessEqual },
                { ">=", EOperator::GreaterEqual }, { "<", EOperator::Less }, { ">", EOperator::Greater },
            };
            for (const FOperatorToken& Candidate : Operators)
            {
                if (Match(Candidate.Token))
                {
                    Term.Operator = Candidate.Operator;
                    break;
                }
            }
            if (Term.Operator != EOperator::Truthy)
            {
                SkipSpace();
                const int32 LiteralStart = Pos;
                while (Pos < Text.Len() && Text[Pos] != ' ' && Text[Pos] != ')' && Text[Pos] != '&' && Text[Pos] != '|')
                {
                    ++Pos;
                }
                FStringView Literal = Text.Mid(LiteralStart, Pos - LiteralStart);
                if (Literal.Len() >= 2 && Literal[0] == '"' && Literal.Last() == '"')
                {
                    Literal = Literal.Mid(1, Literal.Len() - 2);
                }
                Term.bLiteralResolved = TryResolveConditionLiteral(Property, Literal, Term.Expected);
            }

            const int32 Index = Add(ENodeKind::Term, -1, -1);
            Nodes[Index].Term = Term;
            return Index;
        }
    };

    void FPropertyEditCondition::Parse(FProperty* Source)
    {
        Nodes.Reset();
        Root = -1;
        bHides = false;

        const FCStringView Expression = Source->GetMetadata("EditCondition");
        if (Expression.IsEmpty())
        {
            return;
        }

        const FStringView ExpressionView = Expression;
        FParser Parser{ ExpressionView, 0, Source, Nodes };
        const int32 Parsed = Parser.ParseOr();
        Parser.SkipSpace();
        if (Parser.bFailed || Parsed < 0 || Parser.Pos != Parser.Text.Len())
        {
            Nodes.Reset();
            return;
        }
        Root   = Parsed;
        bHides = Source->HasEditorFlag(EPropertyEditorFlags::EditConditionHides);
    }

    bool FPropertyEditCondition::EvaluateNode(int32 Index, void* ContainerPtr) const
    {
        const FNode& Node = Nodes[Index];
        switch (Node.Kind)
        {
        case ENodeKind::Not: return !EvaluateNode(Node.Left, ContainerPtr);
        case ENodeKind::And: return EvaluateNode(Node.Left, ContainerPtr) && EvaluateNode(Node.Right, ContainerPtr);
        case ENodeKind::Or:  return EvaluateNode(Node.Left, ContainerPtr) || EvaluateNode(Node.Right, ContainerPtr);
        default:             return EvaluateConditionTerm(Node.Term, ContainerPtr);
        }
    }

    bool FPropertyEditCondition::Evaluate(void* ContainerPtr) const
    {
        return Root < 0 || ContainerPtr == nullptr || EvaluateNode(Root, ContainerPtr);
    }
}

namespace Lumina
{
    bool IsPropertyEditConditionMet(FProperty* Property, void* Container)
    {
        PropertyTableInternal::FPropertyEditCondition Condition;
        Condition.Parse(Property);
        return Condition.Evaluate(Container);
    }
}
