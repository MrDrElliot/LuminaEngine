#include "UI/Core/UIExpression.h"
#include "Containers/Unicode.h"

#include <charconv>
#include <cmath>

#include "Core/Math/Math.h"
#include "Core/Templates/NumericLimits.h"

namespace Lumina
{
    namespace
    {
        constexpr int32 kShownDecimals = 3;
        constexpr int32 kMostDecimals = 32;
        constexpr FStringView kExpressionBlanks = " \t\r\n";

        void AppendDecimal(FString& Out, double Value, int32 Decimals, bool bTrim)
        {
            if (std::isnan(Value))
            {
                Out += "NaN";
                return;
            }
            if (std::isinf(Value))
            {
                Out += Value > 0.0 ? "Infinity" : "-Infinity";
                return;
            }
            char Buffer[384];
            const std::to_chars_result Result = std::to_chars(Buffer, Buffer + sizeof(Buffer), Value, std::chars_format::fixed, Decimals);
            FStringView Digits(Buffer, int32(Result.ptr - Buffer));
            if (bTrim && Digits.Contains('.'))
            {
                while (Digits.EndsWith('0'))
                {
                    Digits.RemoveSuffix(1);
                }
                if (Digits.EndsWith('.'))
                {
                    Digits.RemoveSuffix(1);
                }
            }
            Out.Append(Digits == "-0" ? FStringView("0") : Digits);
        }

        // False when the text does not start with a number at all.
        bool ReadLeadingNumber(FStringView Text, double& Out)
        {
            Text = Text.TrimStart();
            if (Text.StartsWith('+'))
            {
                Text.RemovePrefix(1);
            }
            return std::from_chars(Text.GetData(), Text.GetData() + Text.Len(), Out).ec == std::errc();
        }

        double LeadingNumber(FStringView Text)
        {
            double Value = 0.0;
            ReadLeadingNumber(Text, Value);
            return Value;
        }
    }

    bool FUIData::IsNumber() const
    {
        double Ignored = 0.0;
        return IsText() ? EqualsIgnoreCase(FStringView(Text), "true") || EqualsIgnoreCase(FStringView(Text), "false") || ReadLeadingNumber(Text, Ignored)
            : Type != EUIData::None;
    }

    bool FUIData::AsBool() const
    {
        switch (Type)
        {
        case EUIData::Bool:
        case EUIData::Int:    return Int != 0;
        case EUIData::Number: return Number != 0.0;
        case EUIData::Text:   return !Text.IsEmpty() && Text != "0" && !EqualsIgnoreCase(FStringView(Text), "false");
        default:              return false;
        }
    }

    double FUIData::AsNumber() const
    {
        switch (Type)
        {
        case EUIData::Bool:
        case EUIData::Int:    return double(Int);
        case EUIData::Number: return Number;
        case EUIData::Text:   return EqualsIgnoreCase(FStringView(Text), "true") ? 1.0 : LeadingNumber(Text);
        default:              return 0.0;
        }
    }

    int64 FUIData::AsInt() const
    {
        if (Type == EUIData::Bool || Type == EUIData::Int)
        {
            return Int;
        }
        if (Type == EUIData::Text)
        {
            const FStringView Digits = FStringView(Text).TrimStart();
            int64 Whole = 0;
            const std::from_chars_result Result = std::from_chars(Digits.GetData(), Digits.GetData() + Digits.Len(), Whole);
            if (Result.ec == std::errc() && Result.ptr == Digits.GetData() + Digits.Len())
            {
                return Whole;
            }
        }
        const double Value = AsNumber();
        constexpr double kLargest = 9.2e18;
        return std::isfinite(Value) ? int64(Math::Clamp(Value, -kLargest, kLargest)) : 0;
    }

    void FUIData::AppendTo(FString& Out) const
    {
        switch (Type)
        {
        case EUIData::Bool:
        case EUIData::Int:
        {
            char Buffer[24];
            Out.Append(FStringView(Buffer, int32(std::to_chars(Buffer, Buffer + sizeof(Buffer), Int).ptr - Buffer)));
            break;
        }
        case EUIData::Number: AppendDecimal(Out, Number, kShownDecimals, true); break;
        case EUIData::Text:   Out.Append(FStringView(Text)); break;
        default:              break;
        }
    }

    FString FUIData::AsText() const
    {
        if (IsText())
        {
            return Text;
        }
        FString Out;
        AppendTo(Out);
        return Out;
    }

    bool FUIData::Matches(const FUIData& Other) const
    {
        if (IsText() && Other.IsText())
        {
            return Text == Other.Text;
        }
        if (IsText() || Other.IsText())
        {
            return AsText() == Other.AsText();
        }
        return AsNumber() == Other.AsNumber();
    }

    bool FUIData::operator==(const FUIData& Other) const
    {
        if (Type != Other.Type)
        {
            return false;
        }
        switch (Type)
        {
        case EUIData::Bool:
        case EUIData::Int:    return Int == Other.Int;
        // A value that is not a number would otherwise count as changed every frame.
        case EUIData::Number: return Number == Other.Number || (std::isnan(Number) && std::isnan(Other.Number));
        case EUIData::Text:   return Text == Other.Text;
        default:              return true;
        }
    }

    class FUIExpressionParser
    {
    public:

        using EOp = FUIExpression::EOp;

        FUIExpressionParser(FStringView InText, FUIExpression& InOut) : Text(InText), Out(InOut) {}

        bool ParseValue()
        {
            Expression();
            return Finish();
        }

        bool ParseCommands()
        {
            while (!bFailed)
            {
                SkipBlanks();
                if (Look() == ';')
                {
                    ++At;
                    continue;
                }
                if (At >= Text.Len())
                {
                    break;
                }
                Command();
                SkipBlanks();
                if (!bFailed && At < Text.Len() && Look() != ';')
                {
                    Expected("';'");
                }
            }
            return Finish();
        }

        FString Problem;

    private:

        NODISCARD char Look(int32 Ahead = 0) const { return At + Ahead < Text.Len() ? Text[At + Ahead] : '\0'; }

        void SkipBlanks()
        {
            while (At < Text.Len() && kExpressionBlanks.Contains(Text[At]))
            {
                ++At;
            }
        }

        void Fail(FString Reason)
        {
            if (!bFailed)
            {
                bFailed = true;
                Problem = Format("{} at character {} of '{}'.", Reason, At + 1, Text);
            }
            At = Text.Len();
        }

        void Expected(FStringView What)
        {
            Fail(At < Text.Len() ? Format("Expected {} but found '{}'", What, Look()) : Format("Expected {} but it ends", What));
        }

        bool Take(char Wanted)
        {
            SkipBlanks();
            if (Look() != Wanted)
            {
                return false;
            }
            ++At;
            return true;
        }

        bool TakeBoth(char First, char Second)
        {
            SkipBlanks();
            if (Look() != First || Look(1) != Second)
            {
                return false;
            }
            At += 2;
            return true;
        }

        void Need(char Wanted)
        {
            if (!Take(Wanted))
            {
                Expected(Format("'{}'", Wanted));
            }
        }

        bool Finish()
        {
            SkipBlanks();
            if (!bFailed && At < Text.Len())
            {
                Fail(Format("Did not expect '{}'", Look()));
            }
            return !bFailed;
        }

        int32 Emit(EOp Op, int32 Operand = 0, int32 Count = 0)
        {
            Out.Program.Add({ Op, uint8(Count), Operand });
            return Out.Program.Num() - 1;
        }

        void EmitLiteral(FUIData Value)
        {
            Out.Literals.Add(Move(Value));
            Emit(EOp::Literal, Out.Literals.Num() - 1);
        }

        void LandHere(int32 Jump)
        {
            Out.Program[Jump].Operand = Out.Program.Num();
        }

        NODISCARD static bool StartsName(char C) { return C == '_' || (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z'); }

        FStringView Name()
        {
            SkipBlanks();
            const int32 Start = At;
            while (StartsName(Look()) || (At > Start && Look() >= '0' && Look() <= '9'))
            {
                ++At;
            }
            if (At == Start)
            {
                Expected("a name");
            }
            return Text.Mid(Start, At - Start);
        }

        void Expression()
        {
            Or();
            for (;;)
            {
                SkipBlanks();
                if (Look() == '|' && Look(1) != '|')
                {
                    ++At;
                    Function(Name(), 1);
                }
                else if (Take('?'))
                {
                    const int32 ToFalse = Emit(EOp::SkipIfFalse);
                    Expression();
                    const int32 ToEnd = Emit(EOp::Skip);
                    Need(':');
                    LandHere(ToFalse);
                    Expression();
                    LandHere(ToEnd);
                }
                else
                {
                    return;
                }
            }
        }

        void Or()
        {
            And();
            while (TakeBoth('|', '|'))
            {
                Emit(EOp::ToBool);
                const int32 ToEnd = Emit(EOp::JumpIfTrue);
                And();
                Emit(EOp::ToBool);
                LandHere(ToEnd);
            }
        }

        void And()
        {
            Comparison();
            while (TakeBoth('&', '&'))
            {
                Emit(EOp::ToBool);
                const int32 ToEnd = Emit(EOp::JumpIfFalse);
                Comparison();
                Emit(EOp::ToBool);
                LandHere(ToEnd);
            }
        }

        void Comparison()
        {
            Sum();
            for (;;)
            {
                EOp Op;
                if (TakeBoth('=', '='))      { Op = EOp::Equal; }
                else if (TakeBoth('!', '=')) { Op = EOp::NotEqual; }
                else if (TakeBoth('<', '=')) { Op = EOp::LessEqual; }
                else if (TakeBoth('>', '=')) { Op = EOp::GreaterEqual; }
                else if (Take('<'))          { Op = EOp::Less; }
                else if (Take('>'))          { Op = EOp::Greater; }
                else                         { return; }
                Sum();
                Emit(Op);
            }
        }

        void Sum()
        {
            Product();
            for (;;)
            {
                if (Take('+'))      { Product(); Emit(EOp::Add); }
                else if (Take('-')) { Product(); Emit(EOp::Subtract); }
                else                { return; }
            }
        }

        void Product()
        {
            Factor();
            for (;;)
            {
                if (Take('*'))      { Factor(); Emit(EOp::Multiply); }
                else if (Take('/')) { Factor(); Emit(EOp::Divide); }
                else if (Take('%')) { Factor(); Emit(EOp::Modulo); }
                else                { return; }
            }
        }

        void Factor()
        {
            SkipBlanks();
            const char First = Look();
            if (Take('('))
            {
                Expression();
                Need(')');
            }
            else if (Take('!'))
            {
                Factor();
                Emit(EOp::Not);
            }
            else if (Take('-'))
            {
                Factor();
                Emit(EOp::Negate);
            }
            else if (Take('\''))
            {
                Quoted();
            }
            else if (First == '.' || (First >= '0' && First <= '9'))
            {
                Number();
            }
            else if (StartsName(First))
            {
                Variable();
            }
            else
            {
                Expected("a value");
            }
        }

        void Number()
        {
            const char* Start = Text.GetData() + At;
            const char* End = Text.GetData() + Text.Len();
            double Value = 0.0;
            const std::from_chars_result Result = std::from_chars(Start, End, Value, std::chars_format::fixed);
            if (Result.ec != std::errc())
            {
                Expected("a number");
                return;
            }
            const FStringView Digits(Start, int32(Result.ptr - Start));
            At += Digits.Len();
            constexpr int32 kSafeDigits = 15;
            EmitLiteral(Digits.Contains('.') || Digits.Len() > kSafeDigits ? FUIData(Value) : FUIData(int64(Value)));
        }

        void Quoted()
        {
            FString Value;
            while (At < Text.Len() && Look() != '\'')
            {
                if (Look() == '\\' && (Look(1) == '\\' || Look(1) == '\''))
                {
                    ++At;
                }
                Value.AppendChar(Look());
                ++At;
            }
            if (Look() != '\'')
            {
                Expected("a closing quote");
                return;
            }
            ++At;
            EmitLiteral(FUIData(Move(Value)));
        }

        // Any computed index is left on the stack for whoever reads or writes the reference.
        int32 Path(FStringView Root, int32& OutComputed)
        {
            FUIExpression::FReference Reference;
            Reference.Root = FName(Root);
            for (;;)
            {
                if (Look() == '.')
                {
                    ++At;
                    Reference.Steps.Add({ FName(Name()), -1 });
                }
                else if (Take('['))
                {
                    const int32 Before = Out.Program.Num();
                    Expression();
                    Need(']');
                    const bool bConstant = !bFailed && Out.Program.Num() == Before + 1 && Out.Program[Before].Op == EOp::Literal;
                    if (bConstant)
                    {
                        Reference.Steps.Add({ FName(), int32(Out.Literals[Out.Program[Before].Operand].AsInt()) });
                        Out.Program.Pop();
                    }
                    else
                    {
                        Reference.Steps.Add({ FName(), FUIPathStep::kComputed });
                        ++OutComputed;
                    }
                }
                else
                {
                    break;
                }
            }
            Out.References.Add(Move(Reference));
            return Out.References.Num() - 1;
        }

        void Variable()
        {
            const FStringView Root = Name();
            if (Root == "true" || Root == "false")
            {
                EmitLiteral(FUIData(Root == "true"));
                return;
            }
            SkipBlanks();
            if (Look() == '(')
            {
                Function(Root, 0);
                return;
            }
            int32 Computed = 0;
            const int32 Reference = Path(Root, Computed);
            Emit(EOp::Read, Reference, Computed);
        }

        int32 Arguments(int32 Count)
        {
            if (Take('(') && !Take(')'))
            {
                do
                {
                    Expression();
                    ++Count;
                }
                while (Take(','));
                Need(')');
            }
            return Count;
        }

        void Function(FStringView Called, int32 Count)
        {
            if (bFailed)
            {
                return;
            }
            Count = Arguments(Count);
            struct FKnown
            {
                FStringView Name;
                EOp         Op;
                int32       Fewest;
                int32       Most;
            };
            constexpr FKnown kKnown[] =
            {
                { "to_lower", EOp::Lower, 1, 1 }, { "to_upper", EOp::Upper, 1, 1 }, { "format", EOp::Format, 2, 3 }, { "round", EOp::Round, 1, 1 },
            };
            for (const FKnown& Known : kKnown)
            {
                if (Known.Name == Called)
                {
                    if (Count < Known.Fewest || Count > Known.Most)
                    {
                        Fail(Format("'{}' does not take {} values", Called, Count));
                        return;
                    }
                    Emit(Known.Op, 0, Count);
                    return;
                }
            }
            Out.Functions.Add(FName(Called));
            Emit(EOp::Call, Out.Functions.Num() - 1, Count);
        }

        void Command()
        {
            const FStringView Root = Name();
            if (bFailed)
            {
                return;
            }
            SkipBlanks();
            if (Look() == '(' || Look() == ';' || At >= Text.Len())
            {
                const int32 Count = Arguments(0);
                Out.Commands.Add(FName(Root));
                Emit(EOp::Run, Out.Commands.Num() - 1, Count);
                return;
            }
            const int32 Start = At;
            int32 Computed = 0;
            const int32 Reference = Path(Root, Computed);
            struct FAssignment { char Sign; EOp Op; };
            constexpr FAssignment kAssignments[] = { { '+', EOp::Add }, { '-', EOp::Subtract }, { '*', EOp::Multiply }, { '/', EOp::Divide } };
            const FAssignment* Change = Algo::FindIf(kAssignments, [&](const FAssignment& Assignment) { return TakeBoth(Assignment.Sign, '='); });
            if (Change == std::end(kAssignments))
            {
                Need('=');
                Expression();
            }
            else
            {
                // Goes over the path once more to read what is there now.
                const int32 Resume = At;
                At = Start;
                int32 ComputedAgain = 0;
                const int32 Now = Path(Root, ComputedAgain);
                Emit(EOp::Read, Now, ComputedAgain);
                At = Resume;
                Expression();
                Emit(Change->Op);
            }
            Emit(EOp::Write, Reference, Computed);
        }

        FStringView    Text;
        FUIExpression& Out;
        int32          At = 0;
        bool           bFailed = false;
    };

    TSharedPtr<const FUIExpression> FUIExpression::Parse(FStringView Text, EForm Form, FString& OutProblem)
    {
        TSharedPtr<FUIExpression> Expression = MakeShared<FUIExpression>();
        if (Form != EForm::Text)
        {
            FUIExpressionParser Parser(Text, *Expression);
            const bool bParsed = Form == EForm::Value ? Parser.ParseValue() : Parser.ParseCommands();
            OutProblem = Move(Parser.Problem);
            return bParsed ? Expression : nullptr;
        }

        Expression->Literals.Add(FUIData(FString()));
        Expression->Program.Add({ EOp::Literal });
        const auto AppendPlain = [&](FStringView Plain)
        {
            if (!Plain.IsEmpty())
            {
                Expression->Literals.Add(FUIData(Plain));
                Expression->Program.Add({ EOp::Literal, 0, Expression->Literals.Num() - 1 });
                Expression->Program.Add({ EOp::Append });
            }
        };
        while (!Text.IsEmpty())
        {
            const int32 Open = Text.Find("{{");
            AppendPlain(Text.Left(Open < 0 ? Text.Len() : Open));
            if (Open < 0)
            {
                break;
            }
            Text.RemovePrefix(Open + 2);
            int32 Close = 0;
            bool bQuoted = false;
            while (Close < Text.Len() && (bQuoted || !Text.Mid(Close).StartsWith("}}")))
            {
                bQuoted ^= Text[Close] == '\'' && (Close == 0 || Text[Close - 1] != '\\');
                ++Close;
            }
            if (Close >= Text.Len())
            {
                OutProblem = Format("'{{{{{}' is never closed.", Text);
                return nullptr;
            }
            FUIExpressionParser Parser(Text.Left(Close), *Expression);
            if (!Parser.ParseValue())
            {
                OutProblem = Move(Parser.Problem);
                return nullptr;
            }
            Expression->Program.Add({ EOp::Append });
            Text.RemovePrefix(Close + 2);
        }
        return Expression;
    }

    void FUIExpression::Evaluate(IScope& Scope, FUIData& Out) const
    {
        TVector<FUIData, 8> Stack;
        const auto TakeComputed = [&Stack](int32 Count, TVector<int64, 4>& Computed)
        {
            for (int32 Index = Stack.Num() - Count; Index < Stack.Num(); ++Index)
            {
                Computed.Add(Stack[Index].AsInt());
            }
            Stack.SetNum(Stack.Num() - Count);
        };
        for (int32 At = 0; At < Program.Num(); ++At)
        {
            const FStep& Step = Program[At];
            switch (Step.Op)
            {
            case EOp::Literal:
                Stack.Add(Literals[Step.Operand]);
                continue;
            case EOp::Read:
            {
                TVector<int64, 4> Computed;
                TakeComputed(Step.Count, Computed);
                Scope.Read(Step.Operand, Computed, Stack.AddDefaultedGetRef());
                continue;
            }
            case EOp::Write:
            {
                const FUIData Value = Move(Stack.Last());
                Stack.Pop();
                TVector<int64, 4> Computed;
                TakeComputed(Step.Count, Computed);
                Scope.Write(Step.Operand, Computed, Value);
                continue;
            }
            case EOp::Run:
                Scope.Run(Commands[Step.Operand], TSpan<const FUIData>(Stack.GetData() + Stack.Num() - Step.Count, Step.Count));
                Stack.SetNum(Stack.Num() - Step.Count);
                continue;
            case EOp::Call:
            {
                FUIData Answer;
                Scope.Call(Functions[Step.Operand], TSpan<const FUIData>(Stack.GetData() + Stack.Num() - Step.Count, Step.Count), Answer);
                Stack.SetNum(Stack.Num() - Step.Count);
                Stack.Add(Move(Answer));
                continue;
            }
            case EOp::Skip:
                At = Step.Operand - 1;
                continue;
            case EOp::SkipIfFalse:
                At = Stack.Last().AsBool() ? At : Step.Operand - 1;
                Stack.Pop();
                continue;
            case EOp::JumpIfFalse:
            case EOp::JumpIfTrue:
                if (Stack.Last().AsBool() == (Step.Op == EOp::JumpIfTrue))
                {
                    At = Step.Operand - 1;
                }
                else
                {
                    Stack.Pop();
                }
                continue;
            case EOp::ToBool: Stack.Last() = FUIData(Stack.Last().AsBool()); continue;
            case EOp::Not:    Stack.Last() = FUIData(!Stack.Last().AsBool()); continue;
            case EOp::Negate: Stack.Last() = FUIData(-Stack.Last().AsNumber()); continue;
            case EOp::Round:  Stack.Last() = FUIData(std::round(Stack.Last().AsNumber())); continue;
            case EOp::Lower:
            case EOp::Upper:
            {
                const FString Text = Stack.Last().AsText();
                Stack.Last() = FUIData(Step.Op == EOp::Lower ? Unicode::ToLower(Text) : Unicode::ToUpper(Text));
                continue;
            }
            case EOp::Format:
            {
                const FUIData* Arguments = Stack.GetData() + Stack.Num() - Step.Count;
                FString Shown;
                AppendDecimal(Shown, Arguments[0].AsNumber(), Math::Clamp(int32(Arguments[1].AsInt()), 0, kMostDecimals), Step.Count > 2 && Arguments[2].AsBool());
                Stack.SetNum(Stack.Num() - Step.Count);
                Stack.Add(FUIData(Move(Shown)));
                continue;
            }
            default:
                break;
            }

            const FUIData Right = Move(Stack.Last());
            Stack.Pop();
            FUIData& Left = Stack.Last();
            switch (Step.Op)
            {
            case EOp::Append: Right.AppendTo(Left.Text); break;
            case EOp::Add:
                if (Left.IsText() || Right.IsText())
                {
                    FString Joined = Left.AsText();
                    Right.AppendTo(Joined);
                    Left = FUIData(Move(Joined));
                }
                else
                {
                    Left = FUIData(Left.AsNumber() + Right.AsNumber());
                }
                break;
            case EOp::Subtract:     Left = FUIData(Left.AsNumber() - Right.AsNumber()); break;
            case EOp::Multiply:     Left = FUIData(Left.AsNumber() * Right.AsNumber()); break;
            case EOp::Divide:       Left = FUIData(Left.AsNumber() / Right.AsNumber()); break;
            case EOp::Modulo:       Left = FUIData(std::fmod(Left.AsNumber(), Right.AsNumber())); break;
            case EOp::Less:         Left = FUIData(Left.AsNumber() < Right.AsNumber()); break;
            case EOp::LessEqual:    Left = FUIData(Left.AsNumber() <= Right.AsNumber()); break;
            case EOp::Greater:      Left = FUIData(Left.AsNumber() > Right.AsNumber()); break;
            case EOp::GreaterEqual: Left = FUIData(Left.AsNumber() >= Right.AsNumber()); break;
            case EOp::Equal:        Left = FUIData(Left.Matches(Right)); break;
            case EOp::NotEqual:     Left = FUIData(!Left.Matches(Right)); break;
            default:                break;
            }
        }
        Out = Stack.IsEmpty() ? FUIData() : Move(Stack.Last());
    }
}
