#include "UIStyle.h"

#include "Core/Math/Matrix/MatrixMath.h"
#include "Containers/Algorithm.h"
#include "UI/Core/UIMarkup.h"
#include <array>

namespace Lumina
{
    namespace
    {
        enum class ESyntax : uint8
        {
            Keyword, Number, Length, LengthPercent, NumberLengthPercent, Color, String,
            Transform, Transition, Animation, Decorator, FontEffect, Filter, BoxShadow, Ratio, Tracks, Areas, GridLine,
        };

        enum EPropertyFlag : uint8
        {
            None            = 0,
            Inherited       = 1,
            Layout          = 2,
            InheritedLayout = Inherited | Layout,
        };

        struct FPropertyInfo
        {
            FStringView Name;
            ESyntax     Syntax;
            FStringView Keywords;
            FStringView Default;
            uint8       Flags;
        };

        constexpr FPropertyInfo kProperties[] =
        {
#define LUMINA_UI_PROPERTY_INFO(Enum, CssName, Syntax, Keywords, Default, Flags) { CssName, ESyntax::Syntax, Keywords, Default, Flags },
            LUMINA_UI_PROPERTIES(LUMINA_UI_PROPERTY_INFO)
#undef LUMINA_UI_PROPERTY_INFO
        };

        static_assert(std::size(kProperties) == kUIPropCount);

        constexpr std::array<uint8, kUIPropCount> kPropertiesByName = []
        {
            std::array<uint8, kUIPropCount> Order{};
            for (uint32 Index = 0; Index < kUIPropCount; ++Index)
            {
                uint32 At = Index;
                for (; At > 0 && kProperties[Order[At - 1]].Name.Compare(kProperties[Index].Name) > 0; --At)
                {
                    Order[At] = Order[At - 1];
                }
                Order[At] = uint8(Index);
            }
            return Order;
        }();

        enum class EShorthand : uint8 { Box, FallThrough, Replicate, Repeat, Flex, Slashed };

        struct FShorthandInfo
        {
            FStringView Name;
            EShorthand  Kind;
            EUIProp     Props[12];
            uint8       Num;
        };

        using P = EUIProp;

        constexpr FShorthandInfo kShorthands[] =
        {
            { "margin",             EShorthand::Box,         { P::MarginTop, P::MarginRight, P::MarginBottom, P::MarginLeft }, 4 },
            { "padding",            EShorthand::Box,         { P::PaddingTop, P::PaddingRight, P::PaddingBottom, P::PaddingLeft }, 4 },
            { "border-width",       EShorthand::Box,         { P::BorderTopWidth, P::BorderRightWidth, P::BorderBottomWidth, P::BorderLeftWidth }, 4 },
            { "border-color",       EShorthand::Box,         { P::BorderTopColor, P::BorderRightColor, P::BorderBottomColor, P::BorderLeftColor }, 4 },
            { "border-radius",      EShorthand::Box,         { P::BorderTopLeftRadius, P::BorderTopRightRadius, P::BorderBottomRightRadius, P::BorderBottomLeftRadius }, 4 },
            { "inset",              EShorthand::Box,         { P::Top, P::Right, P::Bottom, P::Left }, 4 },
            { "nav",                EShorthand::Box,         { P::NavUp, P::NavRight, P::NavDown, P::NavLeft }, 4 },
            { "border-top",         EShorthand::FallThrough, { P::BorderTopWidth, P::BorderTopColor }, 2 },
            { "border-right",       EShorthand::FallThrough, { P::BorderRightWidth, P::BorderRightColor }, 2 },
            { "border-bottom",      EShorthand::FallThrough, { P::BorderBottomWidth, P::BorderBottomColor }, 2 },
            { "border-left",        EShorthand::FallThrough, { P::BorderLeftWidth, P::BorderLeftColor }, 2 },
            { "border",             EShorthand::Repeat,      { P::BorderTopWidth, P::BorderTopColor, P::BorderRightWidth, P::BorderRightColor, P::BorderBottomWidth, P::BorderBottomColor, P::BorderLeftWidth, P::BorderLeftColor }, 8 },
            { "overflow",           EShorthand::Replicate,   { P::OverflowX, P::OverflowY }, 2 },
            { "gap",                EShorthand::Replicate,   { P::RowGap, P::ColumnGap }, 2 },
            { "background",         EShorthand::FallThrough, { P::BackgroundColor }, 1 },
            { "font",               EShorthand::FallThrough, { P::FontStyle, P::FontWeight, P::FontSize, P::FontFamily }, 4 },
            { "perspective-origin", EShorthand::FallThrough, { P::PerspectiveOriginX, P::PerspectiveOriginY }, 2 },
            { "transform-origin",   EShorthand::FallThrough, { P::TransformOriginX, P::TransformOriginY, P::TransformOriginZ }, 3 },
            { "flex",               EShorthand::Flex,        { P::FlexGrow, P::FlexShrink, P::FlexBasis }, 3 },
            { "flex-flow",          EShorthand::FallThrough, { P::FlexDirection, P::FlexWrap }, 2 },
            { "outline",            EShorthand::FallThrough, { P::OutlineWidth, P::OutlineColor }, 2 },
            { "place-items",        EShorthand::Replicate,   { P::AlignItems, P::JustifyItems }, 2 },
            { "place-self",         EShorthand::Replicate,   { P::AlignSelf, P::JustifySelf }, 2 },
            { "place-content",      EShorthand::Replicate,   { P::AlignContent, P::JustifyContent }, 2 },
            { "grid-row",           EShorthand::Slashed,     { P::GridRowStart, P::GridRowEnd }, 2 },
            { "grid-column",        EShorthand::Slashed,     { P::GridColumnStart, P::GridColumnEnd }, 2 },
            { "grid-area",          EShorthand::Slashed,     { P::GridRowStart, P::GridColumnStart, P::GridRowEnd, P::GridColumnEnd }, 4 },
            { "grid-template",      EShorthand::Slashed,     { P::GridTemplateRows, P::GridTemplateColumns }, 2 },
        };

        const FShorthandInfo* FindShorthand(FStringView Name)
        {
            for (const FShorthandInfo& Info : kShorthands)
            {
                if (EqualsIgnoreCase(Info.Name, Name))
                {
                    return &Info;
                }
            }
            return nullptr;
        }

        struct FNamedColor
        {
            FStringView Name;
            uint32      Rgb;
        };

        constexpr FNamedColor kNamedColors[] =
        {
            { "aliceblue", 0xF0F8FF }, { "antiquewhite", 0xFAEBD7 }, { "aqua", 0x00FFFF }, { "aquamarine", 0x7FFFD4 }, { "azure", 0xF0FFFF },
            { "beige", 0xF5F5DC }, { "bisque", 0xFFE4C4 }, { "black", 0x000000 }, { "blanchedalmond", 0xFFEBCD }, { "blue", 0x0000FF },
            { "blueviolet", 0x8A2BE2 }, { "brown", 0xA52A2A }, { "burlywood", 0xDEB887 }, { "cadetblue", 0x5F9EA0 }, { "chartreuse", 0x7FFF00 },
            { "chocolate", 0xD2691E }, { "coral", 0xFF7F50 }, { "cornflowerblue", 0x6495ED }, { "cornsilk", 0xFFF8DC }, { "crimson", 0xDC143C },
            { "cyan", 0x00FFFF }, { "darkblue", 0x00008B }, { "darkcyan", 0x008B8B }, { "darkgoldenrod", 0xB8860B }, { "darkgray", 0xA9A9A9 },
            { "darkgreen", 0x006400 }, { "darkgrey", 0xA9A9A9 }, { "darkkhaki", 0xBDB76B }, { "darkmagenta", 0x8B008B }, { "darkolivegreen", 0x556B2F },
            { "darkorange", 0xFF8C00 }, { "darkorchid", 0x9932CC }, { "darkred", 0x8B0000 }, { "darksalmon", 0xE9967A }, { "darkseagreen", 0x8FBC8F },
            { "darkslateblue", 0x483D8B }, { "darkslategray", 0x2F4F4F }, { "darkslategrey", 0x2F4F4F }, { "darkturquoise", 0x00CED1 }, { "darkviolet", 0x9400D3 },
            { "deeppink", 0xFF1493 }, { "deepskyblue", 0x00BFFF }, { "dimgray", 0x696969 }, { "dimgrey", 0x696969 }, { "dodgerblue", 0x1E90FF },
            { "firebrick", 0xB22222 }, { "floralwhite", 0xFFFAF0 }, { "forestgreen", 0x228B22 }, { "fuchsia", 0xFF00FF }, { "gainsboro", 0xDCDCDC },
            { "ghostwhite", 0xF8F8FF }, { "gold", 0xFFD700 }, { "goldenrod", 0xDAA520 }, { "gray", 0x808080 }, { "green", 0x008000 },
            { "greenyellow", 0xADFF2F }, { "grey", 0x808080 }, { "honeydew", 0xF0FFF0 }, { "hotpink", 0xFF69B4 }, { "indianred", 0xCD5C5C },
            { "indigo", 0x4B0082 }, { "ivory", 0xFFFFF0 }, { "khaki", 0xF0E68C }, { "lavender", 0xE6E6FA }, { "lavenderblush", 0xFFF0F5 },
            { "lawngreen", 0x7CFC00 }, { "lemonchiffon", 0xFFFACD }, { "lightblue", 0xADD8E6 }, { "lightcoral", 0xF08080 }, { "lightcyan", 0xE0FFFF },
            { "lightgoldenrodyellow", 0xFAFAD2 }, { "lightgray", 0xD3D3D3 }, { "lightgreen", 0x90EE90 }, { "lightgrey", 0xD3D3D3 }, { "lightpink", 0xFFB6C1 },
            { "lightsalmon", 0xFFA07A }, { "lightseagreen", 0x20B2AA }, { "lightskyblue", 0x87CEFA }, { "lightslategray", 0x778899 }, { "lightslategrey", 0x778899 },
            { "lightsteelblue", 0xB0C4DE }, { "lightyellow", 0xFFFFE0 }, { "lime", 0x00FF00 }, { "limegreen", 0x32CD32 }, { "linen", 0xFAF0E6 },
            { "magenta", 0xFF00FF }, { "maroon", 0x800000 }, { "mediumaquamarine", 0x66CDAA }, { "mediumblue", 0x0000CD }, { "mediumorchid", 0xBA55D3 },
            { "mediumpurple", 0x9370DB }, { "mediumseagreen", 0x3CB371 }, { "mediumslateblue", 0x7B68EE }, { "mediumspringgreen", 0x00FA9A }, { "mediumturquoise", 0x48D1CC },
            { "mediumvioletred", 0xC71585 }, { "midnightblue", 0x191970 }, { "mintcream", 0xF5FFFA }, { "mistyrose", 0xFFE4E1 }, { "moccasin", 0xFFE4B5 },
            { "navajowhite", 0xFFDEAD }, { "navy", 0x000080 }, { "oldlace", 0xFDF5E6 }, { "olive", 0x808000 }, { "olivedrab", 0x6B8E23 },
            { "orange", 0xFFA500 }, { "orangered", 0xFF4500 }, { "orchid", 0xDA70D6 }, { "palegoldenrod", 0xEEE8AA }, { "palegreen", 0x98FB98 },
            { "paleturquoise", 0xAFEEEE }, { "palevioletred", 0xDB7093 }, { "papayawhip", 0xFFEFD5 }, { "peachpuff", 0xFFDAB9 }, { "peru", 0xCD853F },
            { "pink", 0xFFC0CB }, { "plum", 0xDDA0DD }, { "powderblue", 0xB0E0E6 }, { "purple", 0x800080 }, { "rebeccapurple", 0x663399 },
            { "red", 0xFF0000 }, { "rosybrown", 0xBC8F8F }, { "royalblue", 0x4169E1 }, { "saddlebrown", 0x8B4513 }, { "salmon", 0xFA8072 },
            { "sandybrown", 0xF4A460 }, { "seagreen", 0x2E8B57 }, { "seashell", 0xFFF5EE }, { "sienna", 0xA0522D }, { "silver", 0xC0C0C0 },
            { "skyblue", 0x87CEEB }, { "slateblue", 0x6A5ACD }, { "slategray", 0x708090 }, { "slategrey", 0x708090 }, { "snow", 0xFFFAFA },
            { "springgreen", 0x00FF7F }, { "steelblue", 0x4682B4 }, { "tan", 0xD2B48C }, { "teal", 0x008080 }, { "thistle", 0xD8BFD8 },
            { "tomato", 0xFF6347 }, { "turquoise", 0x40E0D0 }, { "violet", 0xEE82EE }, { "wheat", 0xF5DEB3 }, { "white", 0xFFFFFF },
            { "whitesmoke", 0xF5F5F5 }, { "yellow", 0xFFFF00 }, { "yellowgreen", 0x9ACD32 },
        };

        constexpr FStringView kVariableCall = "var(";

        constexpr bool IsBlank(char C) { return C == ' ' || C == '\t' || C == '\n' || C == '\r'; }
        constexpr bool IsDigit(char C) { return C >= '0' && C <= '9'; }

        int32 FindKeyword(FStringView List, FStringView Word)
        {
            int32 Index = 0;
            int32 Found = -1;
            if (!List.IsEmpty())
            {
                StringUtils::ForEachPart(List, ',', [&](FStringView Part)
                {
                    if (EqualsIgnoreCase(Part, Word))
                    {
                        Found = Index;
                        return false;
                    }
                    ++Index;
                    return true;
                });
            }
            return Found;
        }

        // Splits on blanks outside of brackets, and a quoted run is one word without its quotes.
        void SplitWords(FStringView Text, TVector<FStringView>& Out)
        {
            int32 Start = -1;
            int32 Depth = 0;
            const auto Flush = [&](int32 End)
            {
                if (Start >= 0 && End > Start)
                {
                    Out.Add(Text.Mid(Start, End - Start));
                }
                Start = -1;
            };
            for (int32 Index = 0; Index < Text.Len(); ++Index)
            {
                const char C = Text[Index];
                if (C == '"' || C == '\'')
                {
                    int32 Close = Text.Find(C, Index + 1);
                    Close = Close < 0 ? Text.Len() : Close;
                    if (Depth == 0)
                    {
                        Flush(Index);
                        Out.Add(Text.Mid(Index + 1, Close - Index - 1));
                    }
                    Index = Close;
                    continue;
                }
                if (Depth == 0 && IsBlank(C))
                {
                    Flush(Index);
                    continue;
                }
                Start = Start < 0 ? Index : Start;
                Depth += C == '(' ? 1 : C == ')' ? -1 : 0;
            }
            Flush(Text.Len());
        }

        // The bracket that belongs to the one at Open, below zero without one.
        int32 FindClose(FStringView Text, int32 Open)
        {
            int32 Depth = 0;
            for (int32 Index = Math::Max(Open, 0); Index < Text.Len(); ++Index)
            {
                Depth += Text[Index] == '(' ? 1 : Text[Index] == ')' ? -1 : 0;
                if (Depth == 0)
                {
                    return Index;
                }
            }
            return -1;
        }

        // "name(arguments) rest" in its three parts, false when there are no brackets.
        bool SplitCall(FStringView Text, FStringView& Name, FStringView& Arguments, FStringView& Rest)
        {
            const int32 Open = Text.Find('(');
            const int32 Close = Text.FindLast(')');
            if (Open < 0 || Close <= Open)
            {
                return false;
            }
            Name = Text.Left(Open).TrimStartAndEnd();
            Arguments = Text.Mid(Open + 1, Close - Open - 1).TrimStartAndEnd();
            Rest = Text.RightChop(Close + 1).TrimStartAndEnd();
            return true;
        }

        FStringView Unquote(FStringView Text)
        {
            Text = Text.TrimStartAndEnd();
            if (Text.Len() >= 2 && (Text[0] == '"' || Text[0] == '\'') && Text.Last() == Text[0])
            {
                return Text.Mid(1, Text.Len() - 2);
            }
            return Text;
        }

        bool IsNameCharacter(char C) { return IsDigit(C) || (Containers::FoldAscii(C) >= 'a' && Containers::FoldAscii(C) <= 'z') || C == '-' || C == '_'; }

        class FCalcParser
        {
        public:

            FCalcParser(FStringView InText, FUICalc& InOut) : Text(InText), Out(InOut) {}

            bool Read()
            {
                const int16 Root = Sum();
                Skip();
                return Root >= 0 && At == Text.Len() && Root == Out.Nodes.Num() - 1;
            }

            static bool Starts(FStringView Text)
            {
                return Text.StartsWith("calc(") || Text.StartsWith("min(") || Text.StartsWith("max(") || Text.StartsWith("clamp(");
            }

        private:

            void Skip()
            {
                while (At < Text.Len() && IsBlank(Text[At]))
                {
                    ++At;
                }
            }

            bool Take(char C)
            {
                Skip();
                const bool bFound = At < Text.Len() && Text[At] == C;
                At += bFound ? 1 : 0;
                return bFound;
            }

            int16 Add(EUICalc Kind, int16 A, int16 B)
            {
                if (A < 0 || B < 0)
                {
                    return -1;
                }
                Out.Nodes.Add({ Kind, A, B, {} });
                return int16(Out.Nodes.Num() - 1);
            }

            int16 Sum()
            {
                int16 Left = Product();
                for (Skip(); Left >= 0 && At < Text.Len() && (Text[At] == '+' || Text[At] == '-'); Skip())
                {
                    const EUICalc Kind = Text[At++] == '+' ? EUICalc::Add : EUICalc::Subtract;
                    Left = Add(Kind, Left, Product());
                }
                return Left;
            }

            int16 Product()
            {
                int16 Left = Operand();
                for (Skip(); Left >= 0 && At < Text.Len() && (Text[At] == '*' || Text[At] == '/'); Skip())
                {
                    const EUICalc Kind = Text[At++] == '*' ? EUICalc::Multiply : EUICalc::Divide;
                    Left = Add(Kind, Left, Operand());
                }
                return Left;
            }

            int16 Operand()
            {
                Skip();
                if (Take('('))
                {
                    const int16 Inside = Sum();
                    return Take(')') ? Inside : int16(-1);
                }
                const int32 Start = At;
                FUINumeric Value;
                if (const int32 Used = UIStyle::ParseFloat(Text.RightChop(At), Value.Number); Used > 0)
                {
                    int32 End = At + Used;
                    while (End < Text.Len() && (Text[End] == '%' || (IsNameCharacter(Text[End]) && Text[End] != '-')))
                    {
                        ++End;
                    }
                    At = End;
                    if (!UIStyle::ParseNumeric(Text.Mid(Start, End - Start), Value))
                    {
                        return -1;
                    }
                    Out.Nodes.Add({ EUICalc::Value, -1, -1, Value });
                    return int16(Out.Nodes.Num() - 1);
                }
                while (At < Text.Len() && IsNameCharacter(Text[At]))
                {
                    ++At;
                }
                const FStringView Name = Text.Mid(Start, At - Start);
                if (!Take('('))
                {
                    return -1;
                }
                TVector<int16, 4> Arguments;
                do
                {
                    Arguments.Add(Sum());
                } while (Arguments.Last() >= 0 && Take(','));
                if (Arguments.Last() < 0 || !Take(')'))
                {
                    return -1;
                }
                if (EqualsIgnoreCase(Name, "clamp"))
                {
                    return Arguments.Num() == 3 ? Add(EUICalc::Max, Arguments[0], Add(EUICalc::Min, Arguments[1], Arguments[2])) : int16(-1);
                }
                const bool bMin = EqualsIgnoreCase(Name, "min");
                if (!bMin && !EqualsIgnoreCase(Name, "max"))
                {
                    return EqualsIgnoreCase(Name, "calc") && Arguments.Num() == 1 ? Arguments[0] : int16(-1);
                }
                int16 Result = Arguments[0];
                for (int32 Index = 1; Index < Arguments.Num(); ++Index)
                {
                    Result = Add(bMin ? EUICalc::Min : EUICalc::Max, Result, Arguments[Index]);
                }
                return Result;
            }

            FStringView Text;
            FUICalc&    Out;
            int32       At = 0;
        };

        // The result when it has one unit throughout, without knowing any element.
        bool FoldCalc(const FUICalc& Calc, int32 Index, FUINumeric& Out)
        {
            const FUICalc::FNode& Node = Calc.Nodes[Index];
            if (Node.Kind == EUICalc::Value)
            {
                Out = Node.Value;
                return true;
            }
            FUINumeric A, B;
            if (!FoldCalc(Calc, Node.A, A) || !FoldCalc(Calc, Node.B, B))
            {
                return false;
            }
            if (Node.Kind == EUICalc::Multiply)
            {
                Out = { A.Number * B.Number, A.Unit == EUIUnit::Number ? B.Unit : A.Unit };
                return A.Unit == EUIUnit::Number || B.Unit == EUIUnit::Number;
            }
            if (Node.Kind == EUICalc::Divide)
            {
                Out = { B.Number != 0.0f ? A.Number / B.Number : 0.0f, A.Unit };
                return B.Unit == EUIUnit::Number && B.Number != 0.0f;
            }
            Out.Unit = A.Unit;
            Out.Number = Node.Kind == EUICalc::Add ? A.Number + B.Number : Node.Kind == EUICalc::Subtract ? A.Number - B.Number
                : Node.Kind == EUICalc::Min ? Math::Min(A.Number, B.Number) : Math::Max(A.Number, B.Number);
            return A.Unit == B.Unit;
        }

        // Pixels plus percent between two limits, or a bare number.
        struct FCalcTerm
        {
            float Pixels = 0.0f;
            float Percent = 0.0f;
            float Least = -FLT_MAX;
            float Most = FLT_MAX;
            bool  bNumber = false;

            bool HasLimits() const { return Least > -FLT_MAX || Most < FLT_MAX; }
            bool IsPixels() const { return !bNumber && Percent == 0.0f && !HasLimits(); }
        };

        FCalcTerm ScaleTerm(FCalcTerm Term, float By)
        {
            const float Least = Term.Least > -FLT_MAX ? Term.Least * By : By < 0.0f ? FLT_MAX : -FLT_MAX;
            const float Most = Term.Most < FLT_MAX ? Term.Most * By : By < 0.0f ? -FLT_MAX : FLT_MAX;
            Term.Pixels *= By;
            Term.Percent *= By;
            Term.Least = By < 0.0f ? Most : Least;
            Term.Most = By < 0.0f ? Least : Most;
            return Term;
        }

        bool EvaluateCalc(const FUICalc& Calc, int32 Index, const FUIUnits& Units, FCalcTerm& Out)
        {
            const FUICalc::FNode& Node = Calc.Nodes[Index];
            if (Node.Kind == EUICalc::Value)
            {
                Out.bNumber = Node.Value.Unit == EUIUnit::Number;
                (Node.Value.Unit == EUIUnit::Percent ? Out.Percent : Out.Pixels) = Node.Value.Unit == EUIUnit::Percent ? Node.Value.Number : Units.Length(Node.Value);
                return Out.bNumber || Node.Value.Unit == EUIUnit::Percent || IsUILengthUnit(Node.Value.Unit);
            }
            FCalcTerm A, B;
            if (!EvaluateCalc(Calc, Node.A, Units, A) || !EvaluateCalc(Calc, Node.B, Units, B))
            {
                return false;
            }
            switch (Node.Kind)
            {
            case EUICalc::Multiply:
                if (A.bNumber)
                {
                    std::swap(A, B);
                }
                Out = ScaleTerm(A, B.Pixels);
                return B.bNumber;
            case EUICalc::Divide:
                Out = B.Pixels != 0.0f ? ScaleTerm(A, 1.0f / B.Pixels) : A;
                return B.bNumber && B.Pixels != 0.0f;
            case EUICalc::Add:
            case EUICalc::Subtract:
                if (Node.Kind == EUICalc::Subtract)
                {
                    B = ScaleTerm(B, -1.0f);
                }
                if (B.HasLimits())
                {
                    std::swap(A, B);
                }
                Out = A;
                Out.Pixels += B.Pixels;
                Out.Percent += B.Percent;
                Out.Least += A.Least > -FLT_MAX ? B.Pixels : 0.0f;
                Out.Most += A.Most < FLT_MAX ? B.Pixels : 0.0f;
                return A.bNumber == B.bNumber && !B.HasLimits() && (!A.HasLimits() || B.Percent == 0.0f);
            default:
                break;
            }
            const bool bMin = Node.Kind == EUICalc::Min;
            const auto Pick = [&](float X, float Y) { return bMin ? Math::Min(X, Y) : Math::Max(X, Y); };
            if (A.bNumber != B.bNumber)
            {
                return false;
            }
            const bool bPercents = A.Pixels == 0.0f && B.Pixels == 0.0f && !A.HasLimits() && !B.HasLimits();
            if (A.bNumber || bPercents || (A.IsPixels() && B.IsPixels()))
            {
                Out = A;
                Out.Pixels = Pick(A.Pixels, B.Pixels);
                Out.Percent = Pick(A.Percent, B.Percent);
                return true;
            }
            if (A.IsPixels())
            {
                std::swap(A, B);
            }
            Out = A;
            Out.Least = bMin ? Math::Min(A.Least, B.Pixels) : Math::Max(A.Least, B.Pixels);
            Out.Most = bMin ? Math::Min(A.Most, B.Pixels) : Math::Max(A.Most, B.Pixels);
            return B.IsPixels();
        }

        bool ParseLength(FStringView Text, FUINumeric& Out, bool bPercent)
        {
            if (!UIStyle::ParseNumeric(Text, Out))
            {
                return false;
            }
            if (Out.Unit == EUIUnit::Number && Out.Number == 0.0f)
            {
                Out.Unit = EUIUnit::Px;
            }
            return IsUILengthUnit(Out.Unit) || (bPercent && Out.Unit == EUIUnit::Percent);
        }

        bool ParseAngle(FStringView Text, float& OutRadians, bool bBareIsRadians)
        {
            FUINumeric Value;
            if (!UIStyle::ParseNumeric(Text, Value))
            {
                return false;
            }
            if (Value.Unit == EUIUnit::Deg)
            {
                OutRadians = Math::Radians(Value.Number);
                return true;
            }
            OutRadians = Value.Number;
            return Value.Unit == EUIUnit::Rad || (Value.Unit == EUIUnit::Number && (bBareIsRadians || Value.Number == 0.0f));
        }

        // left, center and right, or top, center and bottom, or a plain length.
        bool ParseAlign(FStringView Text, FStringView Keywords, FUINumeric& Out)
        {
            if (const int32 Side = FindKeyword(Keywords, Text); Side >= 0)
            {
                Out = { float(Side) * 50.0f, EUIUnit::Percent };
                return true;
            }
            return ParseLength(Text, Out, true);
        }

        uint8 ToByte(float Value) { return uint8(Math::Clamp(int32(Value * 255.0f + 0.5f), 0, 255)); }

        float HslChannel(float Hue, float Saturation, float Lightness, float N)
        {
            const float K = std::fmod(N + Hue * (1.0f / 30.0f), 12.0f);
            const float A = Saturation * Math::Min(Lightness, 1.0f - Lightness);
            return Lightness - A * Math::Max(-1.0f, Math::Min(Math::Min(K - 3.0f, 9.0f - K), 1.0f));
        }

        float LinearToSrgb(float C)
        {
            return Math::Clamp(C > 0.0031308f ? 1.055f * std::pow(C, 1.0f / 2.4f) - 0.055f : 12.92f * C, 0.0f, 1.0f);
        }

        FUIColor LabToColor(float L, float A, float B, float Alpha)
        {
            constexpr float kKappa = 24389.0f / 27.0f;
            const float FY = (L + 16.0f) / 116.0f;
            const auto Cube = [](float F) { const float Cubed = F * F * F; return Cubed > 216.0f / 24389.0f ? Cubed : (116.0f * F - 16.0f) / kKappa; };
            const float X = 0.9642956f * Cube(A / 500.0f + FY);
            const float Y = L > 8.0f ? FY * FY * FY : L / kKappa;
            const float Z = 0.8251046f * Cube(FY - B / 200.0f);
            // From the white of print to the white of screens, and then into the colors a screen mixes.
            return FUIColor{
                ToByte(LinearToSrgb(+3.1341359f * X - 1.6173863f * Y - 0.4906619f * Z)),
                ToByte(LinearToSrgb(-0.9787955f * X + 1.9162544f * Y + 0.0334428f * Z)),
                ToByte(LinearToSrgb(+0.0719554f * X - 0.2289768f * Y + 1.4053860f * Z)),
                ToByte(Alpha) };
        }

        FVector3 ColorToOklab(FUIColor Color)
        {
            const auto Linear = [](uint8 Channel) { const float C = float(Channel) / 255.0f; return C > 0.04045f ? std::pow((C + 0.055f) / 1.055f, 2.4f) : C / 12.92f; };
            const float R = Linear(Color.R);
            const float G = Linear(Color.G);
            const float B = Linear(Color.B);
            const float L = std::cbrt(0.4122214708f * R + 0.5363325363f * G + 0.0514459929f * B);
            const float M = std::cbrt(0.2119034982f * R + 0.6806995451f * G + 0.1073969566f * B);
            const float S = std::cbrt(0.0883024619f * R + 0.2817188376f * G + 0.6299787005f * B);
            return FVector3(0.2104542553f * L + 0.7936177850f * M - 0.0040720468f * S,
                1.9779984951f * L - 2.4285922050f * M + 0.4505937099f * S,
                0.0259040371f * L + 0.4072426305f * M - 0.4328657690f * S);
        }

        FUIColor OklabToColor(float L, float A, float B, float Alpha)
        {
            const float LRoot = L + 0.3963377774f * A + 0.2158037573f * B;
            const float MRoot = L - 0.1055613458f * A - 0.0638541728f * B;
            const float SRoot = L - 0.0894841775f * A - 1.2914855480f * B;
            const float X = LRoot * LRoot * LRoot;
            const float Y = MRoot * MRoot * MRoot;
            const float Z = SRoot * SRoot * SRoot;
            return FUIColor{
                ToByte(LinearToSrgb(+4.0767416621f * X - 3.3077115913f * Y + 0.2309699292f * Z)),
                ToByte(LinearToSrgb(-1.2684380046f * X + 2.6097574011f * Y - 0.3413193965f * Z)),
                ToByte(LinearToSrgb(-0.0041960863f * X - 0.7034186147f * Y + 1.7076147010f * Z)),
                ToByte(Alpha) };
        }

        // "in oklab, red 40%, blue", where shares that are left out make up the rest.
        bool ParseColorMix(FStringView Arguments, FUIColor& Out)
        {
            TVector<FStringView> Parts;
            UIStyle::SplitTopLevel(Arguments, ',', Parts);
            const bool bPlain = Parts.Num() == 3 && EqualsIgnoreCase(Parts[0], "in srgb");
            if (Parts.Num() != 3 || !(bPlain || EqualsIgnoreCase(Parts[0], "in oklab")))
            {
                return false;
            }
            FUIColor Colors[2];
            float Shares[2] = { -1.0f, -1.0f };
            for (int32 Side = 0; Side < 2; ++Side)
            {
                TVector<FStringView> Words;
                SplitWords(Parts[Side + 1], Words);
                for (FStringView Word : Words)
                {
                    FUINumeric Share;
                    if (Word[0] != '#' && UIStyle::ParseNumeric(Word, Share) && Share.Unit == EUIUnit::Percent)
                    {
                        Shares[Side] = Share.Number * 0.01f;
                    }
                    else if (!UIStyle::ParseColor(Word, Colors[Side]))
                    {
                        return false;
                    }
                }
            }
            Shares[0] = Shares[0] >= 0.0f ? Shares[0] : Shares[1] >= 0.0f ? 1.0f - Shares[1] : 0.5f;
            Shares[1] = Shares[1] >= 0.0f ? Shares[1] : 1.0f - Shares[0];
            const float Sum = Shares[0] + Shares[1];
            if (Sum <= 0.0f)
            {
                return false;
            }
            const float T = Shares[1] / Sum;
            const float Alpha = Math::Lerp(float(Colors[0].A), float(Colors[1].A), T);
            // What is see-through adds less of its color.
            const float ColorT = Alpha > 0.0f ? float(Colors[1].A) * T / Alpha : T;
            if (bPlain)
            {
                const auto Mix = [&](uint8 A, uint8 B) { return uint8(Math::Lerp(float(A), float(B), ColorT) + 0.5f); };
                Out = FUIColor{ Mix(Colors[0].R, Colors[1].R), Mix(Colors[0].G, Colors[1].G), Mix(Colors[0].B, Colors[1].B), 0 };
            }
            else
            {
                const FVector3 Mixed = Math::Lerp(ColorToOklab(Colors[0]), ColorToOklab(Colors[1]), ColorT);
                Out = OklabToColor(Mixed.x, Mixed.y, Mixed.z, 0.0f);
            }
            Out.A = uint8(Alpha * Math::Min(Sum, 1.0f) + 0.5f);
            return true;
        }

        bool ParseColorCall(FStringView Name, FStringView Arguments, FUIColor& Out)
        {
            if (EqualsIgnoreCase(Name, "color-mix"))
            {
                return ParseColorMix(Arguments, Out);
            }
            TVector<FStringView> Parts;
            for (int32 Index = 0, Start = -1; Index <= Arguments.Len(); ++Index)
            {
                const bool bBreak = Index == Arguments.Len() || IsBlank(Arguments[Index]) || Arguments[Index] == ',' || Arguments[Index] == '/';
                if (!bBreak && Start < 0)
                {
                    Start = Index;
                }
                else if (bBreak && Start >= 0)
                {
                    Parts.Add(Arguments.Mid(Start, Index - Start));
                    Start = -1;
                }
            }
            if (Parts.Num() < 3 || Parts.Num() > 4)
            {
                return false;
            }

            float Values[4] = { 0, 0, 0, 1 };
            bool  bPercent[4] = {};
            for (int32 Index = 0; Index < Parts.Num(); ++Index)
            {
                FUINumeric Value;
                if (Parts[Index] != "none" && !UIStyle::ParseNumeric(Parts[Index], Value))
                {
                    return false;
                }
                bPercent[Index] = Value.Unit == EUIUnit::Percent;
                Values[Index] = Value.Unit == EUIUnit::Rad ? Math::Degrees(Value.Number) : Value.Number;
            }

            const bool bWithAlpha = Parts.Num() == 4;
            if (Name == "rgb" || Name == "rgba")
            {
                uint8* Channels = &Out.R;
                for (int32 Index = 0; Index < 4; ++Index)
                {
                    // An alpha written with a decimal point is a fraction, any other alpha counts to 255 like the color channels.
                    const bool bFraction = Index == 3 && (!bWithAlpha || Parts[3].Contains('.'));
                    const float Scale = bFraction ? 255.0f : bPercent[Index] ? 2.55f : 1.0f;
                    Channels[Index] = uint8(Math::Clamp(int32(Values[Index] * Scale), 0, 255));
                }
                return true;
            }

            const float Alpha = bPercent[3] ? Values[3] * 0.01f : Values[3];
            if (Name == "hsl" || Name == "hsla")
            {
                if (!bPercent[1] || !bPercent[2])
                {
                    return false;
                }
                const float Hue = Values[0] - 360.0f * std::floor(Values[0] / 360.0f);
                const float Saturation = Values[1] * 0.01f;
                const float Lightness = Values[2] * 0.01f;
                Out = FUIColor{ ToByte(HslChannel(Hue, Saturation, Lightness, 0.0f)), ToByte(HslChannel(Hue, Saturation, Lightness, 8.0f)),
                    ToByte(HslChannel(Hue, Saturation, Lightness, 4.0f)), ToByte(Alpha) };
                return true;
            }
            if (Name == "oklab" || Name == "oklch" || Name == "lab" || Name == "lch")
            {
                const bool bOk = Name.StartsWith("ok");
                const bool bPolar = Name.EndsWith("lch");
                // What a hundred percent of each stands for.
                const float Range = bOk ? 0.4f : bPolar ? 150.0f : 125.0f;
                const float Lightness = bPercent[0] && bOk ? Values[0] * 0.01f : Values[0];
                float A = bPercent[1] ? Values[1] * 0.01f * Range : Values[1];
                float B = bPercent[2] ? Values[2] * 0.01f * Range : Values[2];
                if (bPolar)
                {
                    const float Chroma = A;
                    const float Hue = Math::Radians(Values[2]);
                    A = Chroma * std::cos(Hue);
                    B = Chroma * std::sin(Hue);
                }
                Out = bOk ? OklabToColor(Lightness, A, B, Alpha) : LabToColor(Lightness, A, B, Alpha);
                return true;
            }
            return false;
        }

        int32 HexDigit(char C)
        {
            if (IsDigit(C))
            {
                return C - '0';
            }
            const char Lower = Containers::FoldAscii(C);
            return Lower >= 'a' && Lower <= 'f' ? Lower - 'a' + 10 : -1;
        }

        bool ParseHexColor(FStringView Digits, FUIColor& Out)
        {
            const int32 Num = Digits.Len();
            const bool bShort = Num == 3 || Num == 4;
            if (!bShort && Num != 6 && Num != 8)
            {
                return false;
            }
            Out = UIColors::White;
            uint8* Channels = &Out.R;
            for (int32 Index = 0; Index < (bShort ? Num : Num / 2); ++Index)
            {
                const int32 High = HexDigit(Digits[bShort ? Index : Index * 2]);
                const int32 Low = HexDigit(Digits[bShort ? Index : Index * 2 + 1]);
                if (High < 0 || Low < 0)
                {
                    return false;
                }
                Channels[Index] = uint8(High * 16 + Low);
            }
            return true;
        }

        constexpr FStringView kTweenShapes = "none,back,bounce,circular,cubic,elastic,exponential,linear,quadratic,quartic,quintic,sine";

        // "0.25s" sets the first free time slot and a bare number is reported through OutCount.
        enum class ETimeWord : uint8 { Not, Seconds, Count };

        ETimeWord ParseTimeWord(FStringView Text, float& Out)
        {
            const int32 Used = UIStyle::ParseFloat(Text, Out);
            if (Used == 0)
            {
                return ETimeWord::Not;
            }
            const FStringView Unit = Text.RightChop(Used);
            if (EqualsIgnoreCase(Unit, "ms"))
            {
                Out *= 0.001f;
                return ETimeWord::Seconds;
            }
            return EqualsIgnoreCase(Unit, "s") ? ETimeWord::Seconds : Unit.IsEmpty() ? ETimeWord::Count : ETimeWord::Not;
        }

        TSharedPtr<FUIValueData> ParseAnimation(FStringView Text)
        {
            auto List = MakeShared<FUIAnimationList>();
            TVector<FStringView> Entries;
            UIStyle::SplitTopLevel(Text, ',', Entries);
            for (FStringView Entry : Entries)
            {
                FUIAnimationDesc Animation;
                bool bDuration = false;
                TVector<FStringView> Words;
                SplitWords(Entry, Words);
                for (FStringView Word : Words)
                {
                    float Number = 0.0f;
                    if (EqualsIgnoreCase(Word, "alternate"))
                    {
                        Animation.bAlternate = true;
                    }
                    else if (EqualsIgnoreCase(Word, "infinite"))
                    {
                        Animation.Iterations = -1;
                    }
                    else if (EqualsIgnoreCase(Word, "paused"))
                    {
                        Animation.bPaused = true;
                    }
                    else if (UIStyle::ParseTween(Word, Animation.Tween))
                    {
                    }
                    else if (const ETimeWord Time = ParseTimeWord(Word, Number); Time == ETimeWord::Seconds)
                    {
                        (bDuration ? Animation.Delay : Animation.Duration) = Number;
                        bDuration = true;
                    }
                    else if (Time == ETimeWord::Count)
                    {
                        Animation.Iterations = Math::RoundToInt(Number);
                    }
                    else
                    {
                        Animation.Name = FName(Word);
                    }
                }
                if (Animation.Name.IsNone() || Animation.Duration <= 0.0f || Animation.Iterations < -1 || Animation.Iterations == 0)
                {
                    return nullptr;
                }
                List->Animations.Add(Animation);
            }
            return List;
        }

        TSharedPtr<FUIValueData> ParseTransition(FStringView Text)
        {
            auto List = MakeShared<FUITransitionList>();
            TVector<FStringView> Entries;
            UIStyle::SplitTopLevel(Text, ',', Entries);
            for (FStringView Entry : Entries)
            {
                FUITransition Transition;
                TVector<EUIProp> Targets;
                bool bAll = false;
                bool bDuration = false;
                TVector<FStringView> Words;
                SplitWords(Entry, Words);
                for (FStringView Word : Words)
                {
                    float Number = 0.0f;
                    if (EqualsIgnoreCase(Word, "all"))
                    {
                        bAll = true;
                    }
                    else if (UIStyle::ParseTween(Word, Transition.Tween))
                    {
                    }
                    else if (const ETimeWord Time = ParseTimeWord(Word, Number); Time == ETimeWord::Seconds)
                    {
                        (bDuration ? Transition.Delay : Transition.Duration) = Number;
                        bDuration = true;
                    }
                    else if (Time == ETimeWord::Count)
                    {
                        Transition.ReverseAdjustment = Math::Clamp(Number, 0.0f, 1.0f);
                    }
                    else if (!UIStyle::ExpandProperty(Word, Targets))
                    {
                        return nullptr;
                    }
                }
                if (Transition.Duration <= 0.0f || bAll != Targets.IsEmpty())
                {
                    return nullptr;
                }
                if (bAll)
                {
                    List->Transitions.Add(Transition);
                }
                for (EUIProp Target : Targets)
                {
                    Transition.Prop = Target;
                    List->Transitions.Add(Transition);
                }
            }
            return List;
        }

        TSharedPtr<FUIValueData> ParseBoxShadow(FStringView Text)
        {
            auto List = MakeShared<FUIBoxShadowList>();
            TVector<FStringView> Entries;
            UIStyle::SplitTopLevel(Text, ',', Entries);
            for (FStringView Entry : Entries)
            {
                FUIBoxShadow Shadow;
                FUINumeric* const Lengths[] = { &Shadow.OffsetX, &Shadow.OffsetY, &Shadow.Blur, &Shadow.Spread };
                uint32 NumLengths = 0;
                TVector<FStringView> Words;
                SplitWords(Entry, Words);
                for (FStringView Word : Words)
                {
                    FUINumeric Length;
                    if (ParseLength(Word, Length, false))
                    {
                        if (NumLengths == 4)
                        {
                            return nullptr;
                        }
                        *Lengths[NumLengths++] = Length;
                    }
                    else if (EqualsIgnoreCase(Word, "inset"))
                    {
                        Shadow.bInset = true;
                    }
                    else if (!UIStyle::ParseColor(Word, Shadow.Color))
                    {
                        return nullptr;
                    }
                }
                if (NumLengths < 2)
                {
                    return nullptr;
                }
                List->Shadows.Add(Shadow);
            }
            return List;
        }

        TSharedPtr<FUIValueData> ParseFontEffect(FStringView Text)
        {
            auto List = MakeShared<FUIFontEffectList>();
            TVector<FStringView> Entries;
            UIStyle::SplitTopLevel(Text, ',', Entries);
            for (FStringView Entry : Entries)
            {
                FStringView Name, Arguments, Rest;
                if (!SplitCall(Entry, Name, Arguments, Rest))
                {
                    return nullptr;
                }
                const int32 Kind = FindKeyword("shadow,outline,glow,blur", Name);
                if (Kind < 0)
                {
                    return nullptr;
                }

                FUIFontEffect Effect;
                Effect.Kind = EUIFontEffect(Kind);
                FUINumeric* Lengths[4] = {};
                uint32 NumLengths = 0;
                switch (Effect.Kind)
                {
                case EUIFontEffect::Shadow:
                    Effect.OffsetX = Effect.OffsetY = { 1.0f, EUIUnit::Px };
                    Lengths[NumLengths++] = &Effect.OffsetX;
                    Lengths[NumLengths++] = &Effect.OffsetY;
                    break;
                case EUIFontEffect::Outline:
                case EUIFontEffect::Blur:
                    Effect.Width = { 1.0f, EUIUnit::Px };
                    Lengths[NumLengths++] = &Effect.Width;
                    break;
                case EUIFontEffect::Glow:
                    Effect.Width = { 1.0f, EUIUnit::Px };
                    Effect.Blur = { -1.0f, EUIUnit::Px };
                    Lengths[NumLengths++] = &Effect.Width;
                    Lengths[NumLengths++] = &Effect.Blur;
                    Lengths[NumLengths++] = &Effect.OffsetX;
                    Lengths[NumLengths++] = &Effect.OffsetY;
                    break;
                }

                uint32 NextLength = 0;
                TVector<FStringView> Words;
                SplitWords(Arguments, Words);
                for (FStringView Word : Words)
                {
                    FUINumeric Length;
                    if (NextLength < NumLengths && ParseLength(Word, Length, false))
                    {
                        *Lengths[NextLength++] = Length;
                    }
                    else if (!UIStyle::ParseColor(Word, Effect.Color))
                    {
                        return nullptr;
                    }
                }
                // A glow without a blur width blurs as far as it reaches.
                if (Effect.Kind == EUIFontEffect::Glow && Effect.Blur.Number < 0.0f)
                {
                    Effect.Blur = Effect.Width;
                }
                List->Effects.Add(Effect);
            }
            return List;
        }

        TSharedPtr<FUIValueData> ParseFilter(FStringView Text)
        {
            auto List = MakeShared<FUIFilterList>();
            TVector<FStringView> Entries;
            SplitWords(Text, Entries);
            for (FStringView Entry : Entries)
            {
                FStringView Name, Arguments, Rest;
                if (!SplitCall(Entry, Name, Arguments, Rest))
                {
                    return nullptr;
                }
                const int32 Kind = FindKeyword("brightness,contrast,invert,grayscale,sepia,saturate,hue-rotate,opacity,blur,drop-shadow", Name);
                if (Kind < 0)
                {
                    return nullptr;
                }

                FUIFilter Filter;
                Filter.Kind = EUIFilter(Kind);
                switch (Filter.Kind)
                {
                case EUIFilter::Blur:
                    if (!Arguments.IsEmpty() && !ParseLength(Arguments, Filter.Sigma, false))
                    {
                        return nullptr;
                    }
                    break;
                case EUIFilter::HueRotate:
                    Filter.Value = 0.0f;
                    if (!Arguments.IsEmpty() && !ParseAngle(Arguments, Filter.Value, true))
                    {
                        return nullptr;
                    }
                    break;
                case EUIFilter::DropShadow:
                {
                    FUINumeric* const Lengths[] = { &Filter.OffsetX, &Filter.OffsetY, &Filter.Sigma };
                    uint32 NumLengths = 0;
                    TVector<FStringView> Words;
                    SplitWords(Arguments, Words);
                    for (FStringView Word : Words)
                    {
                        FUINumeric Length;
                        if (NumLengths < 3 && ParseLength(Word, Length, false))
                        {
                            *Lengths[NumLengths++] = Length;
                        }
                        else if (!UIStyle::ParseColor(Word, Filter.Color))
                        {
                            return nullptr;
                        }
                    }
                    break;
                }
                default:
                {
                    FUINumeric Value{ 1.0f, EUIUnit::Number };
                    if (!Arguments.IsEmpty() && !UIStyle::ParseNumeric(Arguments, Value))
                    {
                        return nullptr;
                    }
                    Filter.Value = Value.Unit == EUIUnit::Percent ? Value.Number * 0.01f : Value.Number;
                    break;
                }
                }
                List->Filters.Add(Filter);
            }
            return List;
        }

        bool ParseColorStops(TSpan<const FStringView> Parts, bool bAngles, TVector<FUIColorStop>& Out)
        {
            for (FStringView Part : Parts)
            {
                TVector<FStringView> Words;
                SplitWords(Part, Words);
                FUIColorStop Stop;
                if (Words.IsEmpty() || Words.Num() > 3 || !UIStyle::ParseColor(Words[0], Stop.Color))
                {
                    return false;
                }
                if (Words.Num() == 1)
                {
                    Out.Add(Stop);
                }
                for (int32 Index = 1; Index < Words.Num(); ++Index)
                {
                    if (bAngles)
                    {
                        float Radians = 0.0f;
                        if (UIStyle::ParseNumeric(Words[Index], Stop.At) && Stop.At.Unit != EUIUnit::Percent)
                        {
                            if (!ParseAngle(Words[Index], Radians, false))
                            {
                                return false;
                            }
                            Stop.At = { Radians / Math::TwoPi<float>() * 100.0f, EUIUnit::Percent };
                        }
                    }
                    else if (!ParseLength(Words[Index], Stop.At, true))
                    {
                        return false;
                    }
                    Out.Add(Stop);
                }
            }
            return !Out.IsEmpty();
        }

        // Reads "at X Y" from Words starting at Index, in either order for keywords.
        bool ParseCenter(TSpan<const FStringView> Words, int32 Index, FUIDecorator& Out)
        {
            for (int32 Axis = 0; Index < Words.Num(); ++Index)
            {
                if (FindKeyword("top,bottom", Words[Index]) >= 0)
                {
                    Out.Center[1] = { EqualsIgnoreCase(Words[Index], "bottom") ? 100.0f : 0.0f, EUIUnit::Percent };
                }
                else if (Axis > 1 || !ParseAlign(Words[Index], "left,center,right", Out.Center[Axis++]))
                {
                    return false;
                }
            }
            return true;
        }

        bool ParseGradient(FStringView Name, FStringView Arguments, FUIDecorator& Out)
        {
            if (Name.EndsWith("horizontal-gradient") || Name.EndsWith("vertical-gradient"))
            {
                Out.Kind = EUIDecorator::StraightGradient;
                Out.bVertical = Name.StartsWith("vertical");
                TVector<FStringView> Words;
                SplitWords(Arguments, Words);
                FUIColorStop Stops[2] = { { UIColors::White }, { UIColors::White } };
                for (int32 Index = 0; Index < Words.Num(); ++Index)
                {
                    if (Index > 1 || !UIStyle::ParseColor(Words[Index], Stops[Index].Color))
                    {
                        return false;
                    }
                }
                Out.Stops.Append(Stops, 2);
                return true;
            }

            Out.bRepeating = Name.StartsWith("repeating-");
            TVector<FStringView> Parts;
            UIStyle::SplitTopLevel(Arguments, ',', Parts);
            if (Parts.IsEmpty())
            {
                return false;
            }
            TVector<FStringView> Words;
            SplitWords(Parts[0], Words);
            FUIColor FirstColor;
            const bool bShape = !Words.IsEmpty() && !UIStyle::ParseColor(Words[0], FirstColor);

            if (Name.EndsWith("linear-gradient"))
            {
                Out.Kind = EUIDecorator::LinearGradient;
                Out.Angle = Math::Pi<float>();
                if (bShape && EqualsIgnoreCase(Words[0], "to"))
                {
                    for (int32 Index = 1; Index < Words.Num(); ++Index)
                    {
                        const int32 Side = FindKeyword("top,right,bottom,left", Words[Index]);
                        if (Side < 0)
                        {
                            return false;
                        }
                        Out.ToSides |= uint8(1 << Side);
                    }
                }
                else if (bShape && !ParseAngle(Words[0], Out.Angle, true))
                {
                    return false;
                }
            }
            else if (Name.EndsWith("radial-gradient"))
            {
                Out.Kind = EUIDecorator::RadialGradient;
                bool bShapeNamed = false;
                uint32 NumSizes = 0;
                for (int32 Index = 0; bShape && Index < Words.Num(); ++Index)
                {
                    if (EqualsIgnoreCase(Words[Index], "at"))
                    {
                        if (!ParseCenter(Words, Index + 1, Out))
                        {
                            return false;
                        }
                        break;
                    }
                    if (const int32 Shape = FindKeyword("ellipse,circle", Words[Index]); Shape >= 0)
                    {
                        Out.bCircle = Shape == 1;
                        bShapeNamed = true;
                    }
                    else if (const int32 Size = FindKeyword("closest-side,farthest-side,closest-corner,farthest-corner", Words[Index]); Size >= 0)
                    {
                        Out.RadialSize = EUIRadialSize(Size);
                    }
                    else if (NumSizes < 2 && ParseLength(Words[Index], Out.Size[NumSizes], true))
                    {
                        Out.RadialSize = EUIRadialSize::Explicit;
                        ++NumSizes;
                    }
                    else
                    {
                        return false;
                    }
                }
                if (NumSizes == 1)
                {
                    Out.Size[1] = Out.Size[0];
                    Out.bCircle = bShapeNamed ? Out.bCircle : true;
                }
            }
            else
            {
                Out.Kind = EUIDecorator::ConicGradient;
                for (int32 Index = 0; bShape && Index < Words.Num(); ++Index)
                {
                    if (EqualsIgnoreCase(Words[Index], "from"))
                    {
                        continue;
                    }
                    if (EqualsIgnoreCase(Words[Index], "at"))
                    {
                        if (!ParseCenter(Words, Index + 1, Out))
                        {
                            return false;
                        }
                        break;
                    }
                    if (!ParseAngle(Words[Index], Out.Angle, true))
                    {
                        return false;
                    }
                }
            }
            const TSpan<const FStringView> StopParts(Parts.GetData() + (bShape ? 1 : 0), Parts.Num() - (bShape ? 1 : 0));
            return ParseColorStops(StopParts, Out.Kind == EUIDecorator::ConicGradient, Out.Stops);
        }

        bool ParseTile(FStringView Text, bool bFitModes, FUIImageTile& Out)
        {
            TVector<FStringView> Words;
            SplitWords(Text, Words);
            if (Words.IsEmpty())
            {
                return false;
            }
            Out.Source = EqualsIgnoreCase(Words[0], "auto") ? FName() : FName(Words[0]);

            // Each word is offered to the next slot that takes it, so any of them may be left out.
            int32 Slot = 0;
            for (int32 Index = 1; Index < Words.Num(); ++Index)
            {
                bool bTaken = false;
                for (; Slot < (bFitModes ? 4 : 1) && !bTaken; ++Slot)
                {
                    int32 Keyword = -1;
                    switch (Slot)
                    {
                    case 0:
                        Keyword = FindKeyword("none,flip-horizontal,flip-vertical,rotate-180", Words[Index]);
                        Out.Flip = Keyword >= 0 ? EUIImageFlip(Keyword) : Out.Flip;
                        bTaken = Keyword >= 0;
                        break;
                    case 1:
                        Keyword = FindKeyword("fill,contain,cover,scale-none,scale-down,repeat,repeat-x,repeat-y", Words[Index]);
                        Out.Fit = Keyword >= 0 ? EUIImageFit(Keyword) : Out.Fit;
                        bTaken = Keyword >= 0;
                        break;
                    case 2: bTaken = ParseAlign(Words[Index], "left,center,right", Out.Align[0]); break;
                    case 3: bTaken = ParseAlign(Words[Index], "top,center,bottom", Out.Align[1]); break;
                    }
                }
                if (!bTaken)
                {
                    return false;
                }
            }
            return true;
        }

        bool ParseDecoratorCall(FStringView Name, FStringView Arguments, FUIDecorator& Out)
        {
            if (Name.EndsWith("gradient"))
            {
                return ParseGradient(Name, Arguments, Out);
            }
            if (Name == "image")
            {
                Out.Kind = EUIDecorator::Image;
                return ParseTile(Arguments, true, Out.Tiles.AddDefaultedGetRef());
            }

            if (Name == "svg")
            {
                TVector<FStringView> Words;
                SplitWords(Arguments, Words);
                const bool bCrop = Words.Num() == 2 && Words[1] == "crop-to-content";
                Out.Kind = EUIDecorator::Image;
                Out.Tiles.AddDefaultedGetRef().Source = Words.IsEmpty() ? FName() : FName(Format("{}{}", Unquote(Words[0]), bCrop ? "#crop" : ""));
                return Words.Num() == 1 || bCrop;
            }

            if (Name == "shader")
            {
                Out.Kind = EUIDecorator::Image;
                Out.Tiles.AddDefaultedGetRef().Source = FName(Unquote(Arguments));
                return !Arguments.IsEmpty();
            }

            TVector<FStringView> Parts;
            UIStyle::SplitTopLevel(Arguments, ',', Parts);
            if (Name == "ninepatch")
            {
                Out.Kind = EUIDecorator::NinePatch;
                if (Parts.Num() < 2 || Parts.Num() > 3)
                {
                    return false;
                }
                Out.Tiles.AddDefaultedGetRef().Source = FName(Unquote(Parts[0]));
                Out.Inner = FName(Unquote(Parts[1]));
                if (Parts.Num() == 3)
                {
                    TVector<FStringView> Words;
                    SplitWords(Parts[2], Words);
                    if (Words.IsEmpty() || Words.Num() > 4)
                    {
                        return false;
                    }
                    for (int32 Side = 0; Side < 4; ++Side)
                    {
                        const int32 Word = Side < Words.Num() ? Side : Side == 3 && Words.Num() > 1 ? 1 : 0;
                        if (!UIStyle::ParseNumeric(Words[Word], Out.Edges[Side]))
                        {
                            return false;
                        }
                    }
                }
                return true;
            }
            if (Name == "text")
            {
                Out.Kind = EUIDecorator::Text;
                TVector<FStringView> Words;
                SplitWords(Arguments, Words);
                if (Words.IsEmpty())
                {
                    return false;
                }
                Out.Text = FString(Words[0]);
                int32 Axis = 0;
                for (int32 Index = 1; Index < Words.Num(); ++Index)
                {
                    if (UIStyle::ParseColor(Words[Index], Out.Color))
                    {
                        Out.bInheritColor = false;
                    }
                    else if (!EqualsIgnoreCase(Words[Index], "inherit-color")
                        && (Axis > 1 || !ParseAlign(Words[Index], Axis == 0 ? "left,center,right" : "top,center,bottom", Out.Center[Axis++])))
                    {
                        return false;
                    }
                }
                return true;
            }

            const bool bHorizontal = Name == "tiled-horizontal";
            const bool bVertical = Name == "tiled-vertical";
            const bool bBox = Name == "tiled-box";
            if (!bHorizontal && !bVertical && !bBox)
            {
                return false;
            }
            Out.Kind = bHorizontal ? EUIDecorator::TiledHorizontal : bVertical ? EUIDecorator::TiledVertical : EUIDecorator::TiledBox;
            for (FStringView Part : Parts)
            {
                if (!ParseTile(Part, false, Out.Tiles.AddDefaultedGetRef()))
                {
                    return false;
                }
            }
            return Out.Tiles.Num() == (bBox ? 9 : 3);
        }

        TSharedPtr<FUIValueData> ParseDecorator(FStringView Text, FName File)
        {
            auto List = MakeShared<FUIDecoratorList>();
            TVector<FStringView> Entries;
            UIStyle::SplitTopLevel(Text, ',', Entries);
            for (FStringView Entry : Entries)
            {
                FUIDecorator& Decorator = List->Decorators.AddDefaultedGetRef();
                Decorator.File = File;
                FStringView Name, Arguments, Rest;
                if (SplitCall(Entry, Name, Arguments, Rest))
                {
                    if (!ParseDecoratorCall(Name, Arguments, Decorator))
                    {
                        return nullptr;
                    }
                }
                else
                {
                    const int32 Blank = Entry.FindFirstOf(" \t\r\n");
                    Name = Blank < 0 ? Entry : Entry.Left(Blank);
                    Rest = Blank < 0 ? FStringView() : Entry.RightChop(Blank).TrimStartAndEnd();
                    Decorator.Kind = EUIDecorator::Named;
                }
                Decorator.Name = FName(Name);
                if (!Rest.IsEmpty())
                {
                    const int32 Area = FindKeyword("border-box,padding-box,content-box", Rest);
                    if (Area < 0)
                    {
                        return nullptr;
                    }
                    Decorator.Area = EUIBoxArea(int32(EUIBoxArea::Border) + Area);
                }
            }
            return List;
        }

        bool ParseGridSize(FStringView Text, FUINumeric& Out, FUIGridTrack::EFit& OutFit)
        {
            using EFit = FUIGridTrack::EFit;
            if (const int32 Keyword = FindKeyword("auto,min-content,max-content", Text); Keyword >= 0)
            {
                OutFit = EFit(int32(EFit::Auto) + Keyword);
                return true;
            }
            if (Text.EndsWith("fr"))
            {
                OutFit = EFit::Share;
                Out.Unit = EUIUnit::X;
                return UIStyle::ParseFloat(Text, Out.Number) == Text.Len() - 2 && Out.Number >= 0.0f;
            }
            OutFit = EFit::Size;
            return ParseLength(Text, Out, true) && Out.Number >= 0.0f;
        }

        bool ParseGridTracks(FStringView Text, FUIGridTrackList& Out)
        {
            TVector<FStringView> Words;
            SplitWords(Text, Words);
            for (FStringView Word : Words)
            {
                FStringView Name, Arguments, Rest;
                TVector<FStringView> Parts;
                if (SplitCall(Word, Name, Arguments, Rest) && !FCalcParser::Starts(Word))
                {
                    UIStyle::SplitTopLevel(Arguments, ',', Parts);
                }
                if (Parts.IsEmpty())
                {
                    FUIGridTrack& Track = Out.Tracks.AddDefaultedGetRef();
                    if (!ParseGridSize(Word, Track.Most, Track.MostFit))
                    {
                        return false;
                    }
                    Track.LeastFit = Track.MostFit == FUIGridTrack::EFit::Share ? FUIGridTrack::EFit::Auto : Track.MostFit;
                    Track.Least = Track.Most;
                    continue;
                }
                if (Parts.Num() == 1 && EqualsIgnoreCase(Name, "fit-content"))
                {
                    FUIGridTrack& Track = Out.Tracks.AddDefaultedGetRef();
                    if (!ParseGridSize(Parts[0], Track.Most, Track.MostFit) || Track.MostFit != FUIGridTrack::EFit::Size)
                    {
                        return false;
                    }
                    Track.MostFit = FUIGridTrack::EFit::FitContent;
                    continue;
                }
                if (Parts.Num() != 2)
                {
                    return false;
                }
                if (EqualsIgnoreCase(Name, "minmax"))
                {
                    FUIGridTrack& Track = Out.Tracks.AddDefaultedGetRef();
                    if (!ParseGridSize(Parts[0], Track.Least, Track.LeastFit) || !ParseGridSize(Parts[1], Track.Most, Track.MostFit) || Track.LeastFit == FUIGridTrack::EFit::Share)
                    {
                        return false;
                    }
                    continue;
                }
                FUIGridTrackList Inside;
                if (!EqualsIgnoreCase(Name, "repeat") || !ParseGridTracks(Parts[1], Inside) || Inside.RepeatNum > 0)
                {
                    return false;
                }
                float Times = 1.0f;
                if (const int32 Keyword = FindKeyword("auto-fill,auto-fit", Parts[0]); Keyword >= 0)
                {
                    if (Out.RepeatNum > 0)
                    {
                        return false;
                    }
                    Out.RepeatFirst = Out.Tracks.Num();
                    Out.RepeatNum = Inside.Tracks.Num();
                    Out.bRepeatFits = Keyword == 1;
                }
                else if (UIStyle::ParseFloat(Parts[0], Times) == 0 || Times < 1.0f || Times > 1000.0f)
                {
                    return false;
                }
                for (int32 Turn = 0; Turn < int32(Times); ++Turn)
                {
                    Out.Tracks.Append(Inside.Tracks.GetData(), Inside.Tracks.Num());
                }
            }
            return !Out.Tracks.IsEmpty();
        }

        TSharedPtr<FUIValueData> ParseTracks(FStringView Text)
        {
            auto List = MakeShared<FUIGridTrackList>();
            return ParseGridTracks(Text, *List) ? List : nullptr;
        }

        // One quoted row after the other, all with as many names.
        TSharedPtr<FUIValueData> ParseGridAreas(FStringView Text)
        {
            auto Areas = MakeShared<FUIGridAreas>();
            TVector<FStringView> Rows;
            SplitWords(Text, Rows);
            for (FStringView Row : Rows)
            {
                TVector<FStringView> Names;
                SplitWords(Row, Names);
                if (Names.IsEmpty() || (Areas->NumColumns != 0 && Names.Num() != Areas->NumColumns))
                {
                    return nullptr;
                }
                Areas->NumColumns = Names.Num();
                for (FStringView Name : Names)
                {
                    Areas->Cells.Add(Name[0] == '.' ? FName() : FName(Name));
                }
            }
            return Areas;
        }

        void SetMatrixIdentity(float* M)
        {
            for (int32 Index = 0; Index < 16; ++Index)
            {
                M[Index] = Index % 5 == 0 ? 1.0f : 0.0f;
            }
        }

        bool ParseTransformCall(FStringView Name, FStringView Arguments, FUITransformOp& Out)
        {
            TVector<FStringView> Parts;
            UIStyle::SplitTopLevel(Arguments, ',', Parts);
            const int32 Num = Parts.Num();
            const auto Number = [&](int32 Index, float& Value) { return UIStyle::ParseFloat(Parts[Index], Value) == Parts[Index].Len(); };
            const auto Length = [&](int32 Index, int32 Slot, bool bPercent)
            {
                FUINumeric Value;
                if (!ParseLength(Parts[Index], Value, bPercent))
                {
                    return false;
                }
                Out.Values[Slot] = Value.Number;
                Out.Units[Slot] = Value.Unit;
                return true;
            };

            if (Name == "translate" || Name == "translate3d" || Name == "translateX" || Name == "translateY" || Name == "translateZ")
            {
                Out.Kind = EUITransformKind::Translate;
                Out.Units[0] = Out.Units[1] = Out.Units[2] = EUIUnit::Px;
                if (Name == "translateX" || Name == "translateY" || Name == "translateZ")
                {
                    const int32 Slot = Name.Last() - 'X';
                    return Num == 1 && Length(0, Slot, Slot < 2);
                }
                const bool bDeep = Name == "translate3d";
                return Num == (bDeep ? 3 : 2) && Length(0, 0, true) && Length(1, 1, true) && (!bDeep || Length(2, 2, false));
            }
            if (Name == "scale" || Name == "scale3d" || Name == "scaleX" || Name == "scaleY" || Name == "scaleZ")
            {
                Out.Kind = EUITransformKind::Scale;
                Out.Values[0] = Out.Values[1] = Out.Values[2] = 1.0f;
                if (Name == "scaleX" || Name == "scaleY" || Name == "scaleZ")
                {
                    return Num == 1 && Number(0, Out.Values[Name.Last() - 'X']);
                }
                if (Name == "scale3d")
                {
                    return Num == 3 && Number(0, Out.Values[0]) && Number(1, Out.Values[1]) && Number(2, Out.Values[2]);
                }
                return (Num == 1 || Num == 2) && Number(0, Out.Values[0]) && Number(Num - 1, Out.Values[1]);
            }
            if (Name == "rotate" || Name == "rotate3d" || Name == "rotateX" || Name == "rotateY" || Name == "rotateZ")
            {
                Out.Kind = EUITransformKind::Rotate;
                if (Name == "rotate3d")
                {
                    return Num == 4 && Number(0, Out.Values[0]) && Number(1, Out.Values[1]) && Number(2, Out.Values[2]) && ParseAngle(Parts[3], Out.Values[3], true);
                }
                Out.Values[Name == "rotate" ? 2 : Name.Last() - 'X'] = 1.0f;
                return Num == 1 && ParseAngle(Parts[0], Out.Values[3], true);
            }
            if (Name == "skew" || Name == "skewX" || Name == "skewY")
            {
                Out.Kind = EUITransformKind::Skew;
                if (Name == "skew")
                {
                    return Num == 2 && ParseAngle(Parts[0], Out.Values[0], true) && ParseAngle(Parts[1], Out.Values[1], true);
                }
                return Num == 1 && ParseAngle(Parts[0], Out.Values[Name.Last() - 'X'], true);
            }
            if (Name == "perspective")
            {
                Out.Kind = EUITransformKind::Perspective;
                return Num == 1 && Length(0, 0, false);
            }
            if (Name == "matrix3d" && Num == 16)
            {
                for (int32 Index = 0; Index < 16; ++Index)
                {
                    if (!Number(Index, Out.Values[Index]))
                    {
                        return false;
                    }
                }
                return true;
            }
            if (Name == "matrix" && Num == 6)
            {
                SetMatrixIdentity(Out.Values);
                constexpr uint8 kSlots[] = { 0, 1, 4, 5, 12, 13 };
                for (int32 Index = 0; Index < 6; ++Index)
                {
                    if (!Number(Index, Out.Values[kSlots[Index]]))
                    {
                        return false;
                    }
                }
                return true;
            }
            return false;
        }

        TSharedPtr<FUIValueData> ParseTransform(FStringView Text)
        {
            auto List = MakeShared<FUITransformList>();
            TVector<FStringView> Entries;
            SplitWords(Text, Entries);
            for (FStringView Entry : Entries)
            {
                // Calls may touch each other without a blank in between.
                while (!Entry.IsEmpty())
                {
                    const int32 Open = Entry.Find('(');
                    const int32 Close = FindClose(Entry, Open);
                    if (Open < 0 || Close < Open
                        || !ParseTransformCall(Entry.Left(Open), Entry.Mid(Open + 1, Close - Open - 1), List->Ops.AddDefaultedGetRef()))
                    {
                        return nullptr;
                    }
                    Entry = Entry.RightChop(Close + 1);
                }
            }
            return List;
        }

        FUILength ToLength(const FUIValue& Value, const FUIUnits& Units)
        {
            if (Value.Unit == EUIUnit::Calc)
            {
                FUILength Length;
                std::ignore = static_cast<const FUICalc&>(*Value.Data).Evaluate(Units, Length);
                return Length;
            }
            if (Value.Unit == EUIUnit::Percent)
            {
                return { Value.Number, EUILengthKind::Percent };
            }
            if (Value.Unit == EUIUnit::Keyword)
            {
                return { 0.0f, EUILengthKind::Auto };
            }
            return { Units.Length(Value.Number, Value.Unit), EUILengthKind::Px };
        }

        FUILength ToMaxLength(const FUIValue& Value, const FUIUnits& Units)
        {
            const FUILength Length = ToLength(Value, Units);
            return Length.IsAuto() || (Length.IsPx() && Length.Value < 0.0f) ? FUILength{ FLT_MAX } : Length;
        }

        FUILength ToOrigin(const FUIValue& Value, const FUIUnits& Units)
        {
            return Value.IsKeyword() ? FUILength{ Value.Number * 50.0f, EUILengthKind::Percent } : ToLength(Value, Units);
        }

        float ToBorderWidth(float Length)
        {
            return Length <= 0.0f ? 0.0f : Length <= 1.0f ? 1.0f : std::floor(Length + 0.5f);
        }

        FUIValue FromLength(const FUILength& Length)
        {
            switch (Length.Kind)
            {
            case EUILengthKind::Percent: return FUIValue::MakeNumber(Length.Value, EUIUnit::Percent);
            case EUILengthKind::Auto:    return FUIValue::MakeKeyword(0);
            case EUILengthKind::Mixed:
            {
                auto Calc = MakeShared<FUICalc>();
                Calc->Known = Length;
                FUIValue Value;
                Value.Unit = EUIUnit::Calc;
                Value.Data = Calc;
                return Value;
            }
            default:                     return FUIValue::MakeNumber(Length.Value, EUIUnit::Px);
            }
        }

        FUIValue FromMaxLength(const FUILength& Length)
        {
            return Length.IsPx() && Length.Value == FLT_MAX ? FUIValue::MakeKeyword(0) : FromLength(Length);
        }

        template<typename T>
        FUIValue FromData(const TSharedPtr<const T>& Data)
        {
            FUIValue Value;
            Value.Unit = EUIUnit::Data;
            Value.Data = Data;
            return Value;
        }

        uint8 LerpByte(uint8 A, uint8 B, float T)
        {
            return uint8(Math::Clamp(float(A) + (float(B) - float(A)) * T + 0.5f, 0.0f, 255.0f));
        }

        FUIColor LerpColor(FUIColor A, FUIColor B, float T)
        {
            return FUIColor{ LerpByte(A.R, B.R, T), LerpByte(A.G, B.G, T), LerpByte(A.B, B.B, T), LerpByte(A.A, B.A, T) };
        }

        bool LerpNumeric(const FUINumeric& A, const FUINumeric& B, float T, const FUIUnits& Units, FUINumeric& Out)
        {
            if (A.Unit == B.Unit)
            {
                Out = { Math::Lerp(A.Number, B.Number, T), A.Unit };
                return true;
            }
            if (IsUILengthUnit(A.Unit) && IsUILengthUnit(B.Unit))
            {
                Out = { Math::Lerp(Units.Length(A), Units.Length(B), T), EUIUnit::Px };
                return true;
            }
            // Zero is the same in every unit.
            if (A.Number == 0.0f || B.Number == 0.0f)
            {
                Out = { Math::Lerp(A.Number, B.Number, T), A.Number == 0.0f ? B.Unit : A.Unit };
                return true;
            }
            return false;
        }

        FUITransformOp IdentityOf(const FUITransformOp& Op)
        {
            FUITransformOp Result = Op;
            switch (Op.Kind)
            {
            case EUITransformKind::Matrix:      SetMatrixIdentity(Result.Values); break;
            case EUITransformKind::Scale:       Result.Values[0] = Result.Values[1] = Result.Values[2] = 1.0f; break;
            case EUITransformKind::Rotate:      Result.Values[3] = 0.0f; break;
            case EUITransformKind::Perspective: Result.Values[0] = FLT_MAX; break;
            default:                            Algo::Fill(Result.Values, 0.0f); break;
            }
            return Result;
        }

        TSharedPtr<const FUIValueData> LerpTransform(const FUITransformList* From, const FUITransformList* To, float T, const FUIUnits& Units)
        {
            const int32 NumFrom = From ? From->Ops.Num() : 0;
            const int32 NumTo = To ? To->Ops.Num() : 0;
            auto Result = MakeShared<FUITransformList>();
            for (int32 Index = 0; Index < Math::Max(NumFrom, NumTo); ++Index)
            {
                const FUITransformOp A = Index < NumFrom ? From->Ops[Index] : IdentityOf(To->Ops[Index]);
                const FUITransformOp B = Index < NumTo ? To->Ops[Index] : IdentityOf(From->Ops[Index]);
                if (A.Kind != B.Kind)
                {
                    return nullptr;
                }
                FUITransformOp& Op = Result->Ops.AddGetRef(B);
                for (int32 Slot = 0; Slot < 16; ++Slot)
                {
                    Op.Values[Slot] = Math::Lerp(A.Values[Slot], B.Values[Slot], T);
                }
                for (int32 Slot = 0; A.Kind == EUITransformKind::Translate && Slot < 3; ++Slot)
                {
                    FUINumeric Blended;
                    if (!LerpNumeric({ A.Values[Slot], A.Units[Slot] }, { B.Values[Slot], B.Units[Slot] }, T, Units, Blended))
                    {
                        return nullptr;
                    }
                    Op.Values[Slot] = Blended.Number;
                    Op.Units[Slot] = Blended.Unit;
                }
            }
            return Result;
        }

        TSharedPtr<const FUIValueData> LerpBoxShadow(const FUIBoxShadowList* From, const FUIBoxShadowList* To, float T, const FUIUnits& Units)
        {
            const int32 NumFrom = From ? From->Shadows.Num() : 0;
            const int32 NumTo = To ? To->Shadows.Num() : 0;
            auto Result = MakeShared<FUIBoxShadowList>();
            for (int32 Index = 0; Index < Math::Max(NumFrom, NumTo); ++Index)
            {
                FUIBoxShadow None;
                None.Color = UIColors::Transparent;
                None.bInset = Index < NumTo ? To->Shadows[Index].bInset : From->Shadows[Index].bInset;
                const FUIBoxShadow& A = Index < NumFrom ? From->Shadows[Index] : None;
                const FUIBoxShadow& B = Index < NumTo ? To->Shadows[Index] : None;
                FUIBoxShadow& Shadow = Result->Shadows.AddGetRef(B);
                if (A.bInset != B.bInset || !LerpNumeric(A.OffsetX, B.OffsetX, T, Units, Shadow.OffsetX) || !LerpNumeric(A.OffsetY, B.OffsetY, T, Units, Shadow.OffsetY)
                    || !LerpNumeric(A.Blur, B.Blur, T, Units, Shadow.Blur) || !LerpNumeric(A.Spread, B.Spread, T, Units, Shadow.Spread))
                {
                    return nullptr;
                }
                Shadow.Color = LerpColor(A.Color, B.Color, T);
            }
            return Result;
        }

        FUIFilter NeutralOf(const FUIFilter& Filter)
        {
            FUIFilter Result = Filter;
            const bool bZeroIsNeutral = Filter.Kind == EUIFilter::Invert || Filter.Kind == EUIFilter::Grayscale || Filter.Kind == EUIFilter::Sepia || Filter.Kind == EUIFilter::HueRotate;
            Result.Value = bZeroIsNeutral ? 0.0f : 1.0f;
            Result.Sigma.Number = Result.OffsetX.Number = Result.OffsetY.Number = 0.0f;
            Result.Color.A = 0;
            return Result;
        }

        TSharedPtr<const FUIValueData> LerpFilter(const FUIFilterList* From, const FUIFilterList* To, float T, const FUIUnits& Units)
        {
            const int32 NumFrom = From ? From->Filters.Num() : 0;
            const int32 NumTo = To ? To->Filters.Num() : 0;
            auto Result = MakeShared<FUIFilterList>();
            for (int32 Index = 0; Index < Math::Max(NumFrom, NumTo); ++Index)
            {
                const FUIFilter A = Index < NumFrom ? From->Filters[Index] : NeutralOf(To->Filters[Index]);
                const FUIFilter B = Index < NumTo ? To->Filters[Index] : NeutralOf(From->Filters[Index]);
                FUIFilter& Filter = Result->Filters.AddGetRef(B);
                if (A.Kind != B.Kind || !LerpNumeric(A.Sigma, B.Sigma, T, Units, Filter.Sigma)
                    || !LerpNumeric(A.OffsetX, B.OffsetX, T, Units, Filter.OffsetX) || !LerpNumeric(A.OffsetY, B.OffsetY, T, Units, Filter.OffsetY))
                {
                    return nullptr;
                }
                Filter.Value = Math::Lerp(A.Value, B.Value, T);
                Filter.Color = LerpColor(A.Color, B.Color, T);
            }
            return Result;
        }

        TSharedPtr<const FUIValueData> LerpDecorator(const FUIDecoratorList* From, const FUIDecoratorList* To, float T, const FUIUnits& Units)
        {
            if (!From || !To || From->Decorators.Num() != To->Decorators.Num())
            {
                return nullptr;
            }
            auto Result = MakeShared<FUIDecoratorList>();
            for (int32 Index = 0; Index < To->Decorators.Num(); ++Index)
            {
                const FUIDecorator& A = From->Decorators[Index];
                const FUIDecorator& B = To->Decorators[Index];
                FUIDecorator& Out = Result->Decorators.AddGetRef(B);
                if (A == B)
                {
                    continue;
                }
                if (A.Kind != B.Kind || A.Stops.IsEmpty() || A.Stops.Num() != B.Stops.Num())
                {
                    return nullptr;
                }
                Out.Angle = Math::Lerp(A.Angle, B.Angle, T);
                for (int32 Stop = 0; Stop < B.Stops.Num(); ++Stop)
                {
                    Out.Stops[Stop].Color = LerpColor(A.Stops[Stop].Color, B.Stops[Stop].Color, T);
                    if (!LerpNumeric(A.Stops[Stop].At, B.Stops[Stop].At, T, Units, Out.Stops[Stop].At))
                    {
                        return nullptr;
                    }
                }
            }
            return Result;
        }

        float EaseIn(EUITweenShape Shape, float T)
        {
            const auto Square = [](float V) { return V * V; };
            switch (Shape)
            {
            case EUITweenShape::Back:        return T * T * (2.70158f * T - 1.70158f);
            case EUITweenShape::Bounce:
                if (T > 1.0f - 1.0f / 2.75f)
                {
                    return 1.0f - 7.5625f * Square(1.0f - T);
                }
                if (T > 1.0f - 2.0f / 2.75f)
                {
                    return 1.0f - (7.5625f * Square(1.0f - T - 1.5f / 2.75f) + 0.75f);
                }
                if (T > 1.0f - 2.5f / 2.75f)
                {
                    return 1.0f - (7.5625f * Square(1.0f - T - 2.25f / 2.75f) + 0.9375f);
                }
                return 1.0f - (7.5625f * Square(1.0f - T - 2.625f / 2.75f) + 0.984375f);
            case EUITweenShape::Circular:    return 1.0f - std::sqrt(1.0f - T * T);
            case EUITweenShape::Cubic:       return T * T * T;
            case EUITweenShape::Elastic:     return T == 0.0f || T == 1.0f ? T : -std::exp(7.24f * (T - 1.0f)) * std::sin((T - 1.1f) * Math::TwoPi<float>() / 0.4f);
            case EUITweenShape::Exponential: return T == 0.0f || T == 1.0f ? T : std::exp(7.24f * (T - 1.0f));
            case EUITweenShape::Quadratic:   return T * T;
            case EUITweenShape::Quartic:     return T * T * T * T;
            case EUITweenShape::Quintic:     return T * T * T * T * T;
            case EUITweenShape::Sine:        return 1.0f - std::cos(T * Math::HalfPi<float>());
            default:                         return T;
            }
        }
    }

    float FUITween::operator()(float T) const
    {
        if (Out == EUITweenShape::None)
        {
            return EaseIn(In, T);
        }
        if (In == EUITweenShape::None)
        {
            return 1.0f - EaseIn(Out, 1.0f - T);
        }
        return T < 0.5f ? EaseIn(In, 2.0f * T) * 0.5f : 1.0f - EaseIn(Out, 2.0f - 2.0f * T) * 0.5f;
    }

    const FUITransition* FUITransitionList::Find(EUIProp Prop) const
    {
        for (const FUITransition& Transition : Transitions)
        {
            if (Transition.Prop == Prop || Transition.Prop == EUIProp::Count)
            {
                return &Transition;
            }
        }
        return nullptr;
    }

    bool FUIDecorator::operator==(const FUIDecorator& Other) const
    {
        return Kind == Other.Kind && Area == Other.Area && Name == Other.Name && File == Other.File && Tiles == Other.Tiles && Inner == Other.Inner
            && Algo::Equal(Edges, Other.Edges) && Stops == Other.Stops && bRepeating == Other.bRepeating && bVertical == Other.bVertical
            && bCircle == Other.bCircle && ToSides == Other.ToSides && RadialSize == Other.RadialSize && Angle == Other.Angle
            && Algo::Equal(Size, Other.Size) && Algo::Equal(Center, Other.Center) && Text == Other.Text && Color == Other.Color
            && bInheritColor == Other.bInheritColor;
    }

    float FUIUnits::Length(float Number, EUIUnit Unit) const
    {
        constexpr float kPixelsPerInch = 96.0f;
        switch (Unit)
        {
        case EUIUnit::Dp:   return Number * DpRatio;
        case EUIUnit::Em:   return Number * FontSize;
        case EUIUnit::Rem:  return Number * RootFontSize;
        case EUIUnit::Vw:   return Number * ViewWidth * 0.01f;
        case EUIUnit::Vh:   return Number * ViewHeight * 0.01f;
        case EUIUnit::Inch: return Number * kPixelsPerInch * DpRatio;
        case EUIUnit::Cm:   return Number * kPixelsPerInch * DpRatio * (1.0f / 2.54f);
        case EUIUnit::Mm:   return Number * kPixelsPerInch * DpRatio * (1.0f / 25.4f);
        case EUIUnit::Pt:   return Number * kPixelsPerInch * DpRatio * (1.0f / 72.0f);
        case EUIUnit::Pc:   return Number * kPixelsPerInch * DpRatio * (1.0f / 6.0f);
        default:            return Number;
        }
    }

    float FUIUnits::Resolve(const FUINumeric& Value, float Base) const
    {
        return Value.Unit == EUIUnit::Percent ? Value.Number * 0.01f * Base : Length(Value);
    }

    EUIProp UIStyle::FindProperty(FStringView Name)
    {
        int32 Low = 0;
        int32 High = int32(kUIPropCount);
        while (Low < High)
        {
            const int32 Middle = (Low + High) / 2;
            const int Order = CompareIgnoreCase(kProperties[kPropertiesByName[Middle]].Name, Name);
            if (Order == 0)
            {
                return EUIProp(kPropertiesByName[Middle]);
            }
            (Order < 0 ? Low : High) = Order < 0 ? Middle + 1 : Middle;
        }
        return EUIProp::Count;
    }

    FStringView UIStyle::PropertyName(EUIProp Prop) { return kProperties[uint32(Prop)].Name; }

    FStringView FUIPropertyDecl::GetName() const { return IsVariable() ? FStringView(*Value.Text) : UIStyle::PropertyName(Prop); }
    bool UIStyle::IsInherited(EUIProp Prop) { return (kProperties[uint32(Prop)].Flags & Inherited) != 0; }
    bool UIStyle::AffectsLayout(EUIProp Prop) { return (kProperties[uint32(Prop)].Flags & Layout) != 0; }

    bool UIStyle::ExpandProperty(FStringView Name, TVector<EUIProp>& Out)
    {
        if (const EUIProp Prop = FindProperty(Name); Prop != EUIProp::Count)
        {
            Out.Add(Prop);
            return true;
        }
        if (const FShorthandInfo* Shorthand = FindShorthand(Name))
        {
            Out.Append(Shorthand->Props, Shorthand->Num);
            return true;
        }
        return false;
    }

    int32 UIStyle::ParseFloat(FStringView Text, float& Out)
    {
        const int32 Num = Text.Len();
        int32 At = 0;
        while (At < Num && IsBlank(Text[At]))
        {
            ++At;
        }
        const bool bNegative = At < Num && Text[At] == '-';
        At += At < Num && (Text[At] == '-' || Text[At] == '+') ? 1 : 0;

        double Mantissa = 0.0;
        int32 Exponent = 0;
        int32 NumDigits = 0;
        for (; At < Num && IsDigit(Text[At]); ++At, ++NumDigits)
        {
            Mantissa = Mantissa * 10.0 + double(Text[At] - '0');
        }
        if (At < Num && Text[At] == '.')
        {
            for (++At; At < Num && IsDigit(Text[At]); ++At, ++NumDigits, --Exponent)
            {
                Mantissa = Mantissa * 10.0 + double(Text[At] - '0');
            }
        }
        if (NumDigits == 0)
        {
            return 0;
        }
        // An e without digits behind it starts a unit such as em.
        if (At + 1 < Num && Containers::FoldAscii(Text[At]) == 'e')
        {
            const int32 Sign = Text[At + 1] == '-' || Text[At + 1] == '+' ? 1 : 0;
            int32 Digit = At + 1 + Sign;
            if (Digit < Num && IsDigit(Text[Digit]))
            {
                int32 Power = 0;
                for (; Digit < Num && IsDigit(Text[Digit]); ++Digit)
                {
                    Power = Math::Min(Power * 10 + (Text[Digit] - '0'), 400);
                }
                Exponent += Text[At + 1] == '-' ? -Power : Power;
                At = Digit;
            }
        }
        const double Value = Exponent == 0 ? Mantissa : Exponent < 0 ? Mantissa / std::pow(10.0, -Exponent) : Mantissa * std::pow(10.0, Exponent);
        Out = float(bNegative ? -Value : Value);
        return At;
    }

    bool UIStyle::ParseNumeric(FStringView Text, FUINumeric& Out)
    {
        Text = Text.TrimStartAndEnd();
        if (FCalcParser::Starts(Text))
        {
            FUICalc Calc;
            return FCalcParser(Text, Calc).Read() && FoldCalc(Calc, Calc.Nodes.Num() - 1, Out);
        }
        const int32 Used = ParseFloat(Text, Out.Number);
        if (Used == 0)
        {
            return false;
        }
        const FStringView Unit = Text.RightChop(Used).TrimStart();
        if (Unit.IsEmpty())
        {
            Out.Unit = EUIUnit::Number;
            return true;
        }
        const int32 Index = FindKeyword("%,px,dp,em,rem,vw,vh,in,cm,mm,pt,pc,x,deg,rad", Unit);
        Out.Unit = EUIUnit(int32(EUIUnit::Percent) + Index);
        return Index >= 0;
    }

    bool UIStyle::ParseColor(FStringView Text, FUIColor& Out)
    {
        Text = Text.TrimStartAndEnd();
        if (Text.IsEmpty())
        {
            return false;
        }
        if (Text[0] == '#')
        {
            return ParseHexColor(Text.RightChop(1), Out);
        }
        FStringView Name, Arguments, Rest;
        if (SplitCall(Text, Name, Arguments, Rest))
        {
            return Rest.IsEmpty() && ParseColorCall(Name, Arguments, Out);
        }
        if (EqualsIgnoreCase(Text, "transparent"))
        {
            Out = UIColors::Transparent;
            return true;
        }
        for (const FNamedColor& Named : kNamedColors)
        {
            if (EqualsIgnoreCase(Named.Name, Text))
            {
                Out = FUIColor{ uint8(Named.Rgb >> 16), uint8(Named.Rgb >> 8), uint8(Named.Rgb), 255 };
                return true;
            }
        }
        return false;
    }

    void UIStyle::SplitTopLevel(FStringView Text, char Separator, TVector<FStringView>& Out)
    {
        int32 Depth = 0;
        int32 Start = 0;
        for (int32 Index = 0; Index <= Text.Len(); ++Index)
        {
            const char C = Index < Text.Len() ? Text[Index] : Separator;
            if (C == '"' || C == '\'')
            {
                const int32 Close = Text.Find(C, Index + 1);
                Index = Close < 0 ? Text.Len() - 1 : Close;
            }
            else if (Index == Text.Len() || (C == Separator && Depth == 0))
            {
                if (const FStringView Part = Text.Mid(Start, Index - Start).TrimStartAndEnd(); !Part.IsEmpty())
                {
                    Out.Add(Part);
                }
                Start = Index + 1;
            }
            else
            {
                Depth += C == '(' ? 1 : C == ')' ? -1 : 0;
            }
        }
    }

    bool UIStyle::ParseValue(EUIProp Prop, FStringView Text, FUIValue& Out, FName File)
    {
        const FPropertyInfo& Info = kProperties[uint32(Prop)];
        Text = Text.TrimStartAndEnd();
        Out = FUIValue();

        const bool bUnset = EqualsIgnoreCase(Text, "unset") || EqualsIgnoreCase(Text, "revert");
        if (EqualsIgnoreCase(Text, "inherit") || (bUnset && (Info.Flags & Inherited)))
        {
            Out.Unit = EUIUnit::Inherit;
            return true;
        }
        if (bUnset || EqualsIgnoreCase(Text, "initial"))
        {
            return ParseValue(Prop, Info.Default, Out, File);
        }

        // Both spellings of the sides are in use.
        const bool bAligns = (Prop >= EUIProp::AlignContent && Prop <= EUIProp::AlignSelf) || (Prop >= EUIProp::JustifyContent && Prop <= EUIProp::JustifySelf);
        if (bAligns && (Text == "start" || Text == "end"))
        {
            return ParseValue(Prop, Text == "start" ? "flex-start" : "flex-end", Out, File);
        }
        if (const int32 Keyword = FindKeyword(Info.Keywords, Unquote(Text)); Keyword >= 0)
        {
            Out = FUIValue::MakeKeyword(Keyword);
            return true;
        }

        FUINumeric Number;
        switch (Info.Syntax)
        {
        case ESyntax::Keyword:
            return false;
        case ESyntax::Number:
            if (!ParseNumeric(Text, Number) || Number.Unit != EUIUnit::Number)
            {
                return false;
            }
            Out = FUIValue::MakeNumber(Number.Number);
            return true;
        case ESyntax::Length:
        case ESyntax::LengthPercent:
            if (!ParseLength(Text, Number, Info.Syntax == ESyntax::LengthPercent))
            {
                auto Calc = MakeShared<FUICalc>();
                FUILength Tried;
                if (!FCalcParser::Starts(Text) || !FCalcParser(Text, *Calc).Read() || !Calc->Evaluate(FUIUnits(), Tried)
                    || (Info.Syntax == ESyntax::Length && Tried.Kind != EUILengthKind::Px))
                {
                    return false;
                }
                Calc->Written = FString(Text);
                Out.Unit = EUIUnit::Calc;
                Out.Data = Calc;
                return true;
            }
            Out = FUIValue::MakeNumber(Number.Number, Number.Unit);
            return true;
        case ESyntax::NumberLengthPercent:
            if (!ParseNumeric(Text, Number) || Number.Unit > EUIUnit::Pc)
            {
                return false;
            }
            Out = FUIValue::MakeNumber(Number.Number, Number.Unit);
            return true;
        case ESyntax::Color:
            Out.Unit = EqualsIgnoreCase(Text, "currentcolor") ? EUIUnit::CurrentColor : EUIUnit::Color;
            return Out.Unit == EUIUnit::CurrentColor || ParseColor(Text, Out.Color);
        case ESyntax::Ratio:
        {
            const int32 Slash = Text.Find('/');
            float Below = 1.0f;
            Out.Unit = EUIUnit::Number;
            if (!ParseNumeric(Slash < 0 ? Text : Text.Left(Slash), Number) || Number.Unit != EUIUnit::Number || (Slash >= 0 && ParseFloat(Text.RightChop(Slash + 1), Below) == 0))
            {
                return false;
            }
            Out.Number = Below > 0.0f ? Number.Number / Below : 0.0f;
            return Out.Number > 0.0f;
        }
        case ESyntax::GridLine:
        {
            const bool bSpan = Text.StartsWith("span ");
            float Line = 0.0f;
            if (ParseFloat(bSpan ? Text.RightChop(5) : Text, Line) == 0)
            {
                Out.Unit = EUIUnit::String;
                Out.Text = FName(Text);
                return !bSpan && !Text.IsEmpty();
            }
            Out = FUIValue::MakeNumber(Line, bSpan ? EUIUnit::X : EUIUnit::Number);
            return Math::Abs(Line) >= 1.0f && Math::Abs(Line) < 1000.0f && (!bSpan || Line > 0.0f);
        }
        case ESyntax::String:
        {
            Out.Unit = EUIUnit::String;
            FString Lowered;
            if (Prop == EUIProp::FontFamily)
            {
                TVector<FStringView> Families;
                SplitTopLevel(Text, ',', Families);
                for (FStringView Family : Families)
                {
                    Lowered.Append(Lowered.IsEmpty() ? "" : ",");
                    Lowered.Append(Unquote(Family));
                }
                Lowered.ToLower();
            }
            else
            {
                Lowered = FString(Unquote(Text));
            }
            Out.Text = FName(Lowered);
            return true;
        }
        default:
            break;
        }

        Out.Unit = EUIUnit::Data;
        if (Text.IsEmpty() || EqualsIgnoreCase(Text, "none"))
        {
            return true;
        }
        TSharedPtr<FUIValueData> Data;
        switch (Info.Syntax)
        {
        case ESyntax::Transform:  Data = ParseTransform(Text); break;
        case ESyntax::Transition: Data = ParseTransition(Text); break;
        case ESyntax::Animation:  Data = ParseAnimation(Text); break;
        case ESyntax::Decorator:  Data = ParseDecorator(Text, File); break;
        case ESyntax::FontEffect: Data = ParseFontEffect(Text); break;
        case ESyntax::Filter:     Data = ParseFilter(Text); break;
        case ESyntax::BoxShadow:  Data = ParseBoxShadow(Text); break;
        case ESyntax::Tracks:     Data = ParseTracks(Text); break;
        case ESyntax::Areas:      Data = ParseGridAreas(Text); break;
        default:                  break;
        }
        if (Data)
        {
            Data->Written = FString(Text);
        }
        Out.Data = Data;
        return Data != nullptr;
    }

    bool UIStyle::ParseTween(FStringView Text, FUITween& Out)
    {
        const int32 Dash = Text.Find('-');
        const int32 Shape = Dash < 0 ? -1 : FindKeyword(kTweenShapes, Text.Left(Dash));
        if (Shape <= 0)
        {
            return false;
        }
        const FStringView Direction = Text.RightChop(Dash + 1);
        const bool bIn = EqualsIgnoreCase(Direction, "in") || EqualsIgnoreCase(Direction, "in-out");
        const bool bOut = EqualsIgnoreCase(Direction, "out") || EqualsIgnoreCase(Direction, "in-out");
        Out.In = bIn ? EUITweenShape(Shape) : EUITweenShape::None;
        Out.Out = bOut ? EUITweenShape(Shape) : EUITweenShape::None;
        return bIn || bOut;
    }

    bool UIStyle::Substitute(FStringView Text, TFunctionRef<bool(FName Name, FString& Out)> Find, FString& Out)
    {
        for (int32 At = Text.Find(kVariableCall); At >= 0; At = Text.Find(kVariableCall))
        {
            const int32 Open = At + kVariableCall.Len() - 1;
            const int32 Close = FindClose(Text, Open);
            if (Close < 0)
            {
                return false;
            }
            Out.Append(Text.Left(At));
            const FStringView Inside = Text.Mid(Open + 1, Close - Open - 1);
            const int32 Comma = Inside.Find(',');
            if (!Find(FName((Comma < 0 ? Inside : Inside.Left(Comma)).TrimStartAndEnd()), Out) && (Comma < 0 || !Substitute(Inside.RightChop(Comma + 1).TrimStartAndEnd(), Find, Out)))
            {
                return false;
            }
            Text = Text.RightChop(Close + 1);
        }
        Out.Append(Text);
        return true;
    }

    bool UIStyle::ReadPending(const FUIPropertyDecl& Pending, const FUIVariables* Variables, FUIPropertyDecl& Out)
    {
        const auto& Source = static_cast<const FUISourceText&>(*Pending.Value.Data);
        FString Text;
        const auto Find = [&](FName Name, FString& To)
        {
            const FString* Value = Variables ? Variables->Find(Name) : nullptr;
            To.Append(Value ? Value->View() : FStringView());
            return Value != nullptr;
        };
        TVector<FUIPropertyDecl> Decls;
        if (!Substitute(Source.Written, Find, Text) || !ParseDeclaration(Source.Name, Text, Decls, Source.File))
        {
            return false;
        }
        const int32 Index = Decls.IndexOfByPredicate([&](const FUIPropertyDecl& Decl) { return Decl.Prop == Pending.Prop; });
        if (Index >= 0)
        {
            Out = std::move(Decls[Index]);
            Out.bImportant = Pending.bImportant;
        }
        return Index >= 0;
    }

    int32 UIStyle::EscapeLength(FStringView Text)
    {
        constexpr int32 kMostDigits = 6;
        int32 Length = 1;
        while (Length <= kMostDigits && Length < Text.Len() && HexDigit(Text[Length]) >= 0)
        {
            ++Length;
        }
        if (Length == 1)
        {
            return Math::Min(Text.Len(), 2);
        }
        return Length + (Length < Text.Len() && IsBlank(Text[Length]) ? 1 : 0);
    }

    FName UIStyle::UnescapeName(FStringView Text)
    {
        if (!Text.Contains('\\'))
        {
            return FName(Text);
        }
        FString Out;
        for (int32 Index = 0; Index < Text.Len();)
        {
            if (Text[Index] != '\\' || Index + 1 == Text.Len())
            {
                Out.AppendChar(Text[Index++]);
                continue;
            }
            const FStringView Escape = Text.Mid(Index, EscapeLength(Text.Mid(Index)));
            Index += Escape.Len();
            if (HexDigit(Escape[1]) < 0)
            {
                Out.AppendChar(Escape[1]);
                continue;
            }
            uint32 Codepoint = 0;
            for (int32 Digit = 1; Digit < Escape.Len() && HexDigit(Escape[Digit]) >= 0; ++Digit)
            {
                Codepoint = Codepoint * 16 + uint32(HexDigit(Escape[Digit]));
            }
            UIMarkup::AppendCodepoint(Out, Codepoint);
        }
        return FName(Out);
    }

    bool FUIVariables::operator==(const FUIVariables& Other) const
    {
        if (Values.Num() != Other.Values.Num())
        {
            return false;
        }
        for (const auto& [Name, Value] : Values)
        {
            const FString* Found = Other.Find(Name);
            if (!Found || *Found != Value)
            {
                return false;
            }
        }
        return true;
    }

    TSharedPtr<const FUIVariables> FUIVariables::Extend(const FUIVariables* Parent, TSpan<const FUIPropertyDecl> Sheet, TSpan<const FUIPropertyDecl> Inline)
    {
        struct FOwn { FStringView Text; bool bImportant = false; bool bReading = false; bool bRead = false; };
        THashMap<FName, FOwn> Own;
        for (const TSpan<const FUIPropertyDecl>& Decls : { Sheet, Inline })
        {
            for (const FUIPropertyDecl& Decl : Decls)
            {
                if (Decl.IsVariable() && (Decl.bImportant || !Own.FindOrAdd(Decl.Value.Text).bImportant))
                {
                    Own[Decl.Value.Text] = { Decl.SourceText(), Decl.bImportant };
                }
            }
        }

        auto Result = MakeShared<FUIVariables>();
        if (Parent)
        {
            Result->Values = Parent->Values;
        }
        const auto Read = [&](auto& Self, FName Name, FString& Out) -> bool
        {
            FOwn* Mine = Own.Find(Name);
            if (Mine && !Mine->bRead)
            {
                if (Mine->bReading)
                {
                    return false;
                }
                Mine->bReading = true;
                FString Text;
                const bool bKnown = UIStyle::Substitute(Mine->Text, [&](FName Other, FString& To) { return Self(Self, Other, To); }, Text);
                Mine->bRead = true;
                if (bKnown)
                {
                    Result->Values[Name] = std::move(Text);
                }
                else
                {
                    Result->Values.Remove(Name);
                }
            }
            const FString* Value = Result->Find(Name);
            Out.Append(Value ? Value->View() : FStringView());
            return Value != nullptr;
        };
        for (const auto& [Name, Unused] : Own)
        {
            FString Ignored;
            std::ignore = Read(Read, Name, Ignored);
        }
        return Result;
    }

    bool FUICalc::Evaluate(const FUIUnits& Units, FUILength& Out) const
    {
        if (Nodes.IsEmpty())
        {
            Out = Known;
            return true;
        }
        FCalcTerm Term;
        if (!EvaluateCalc(*this, Nodes.Num() - 1, Units, Term) || (Term.bNumber && Term.Pixels != 0.0f))
        {
            return false;
        }
        Out = Term.IsPixels() || Term.bNumber ? FUILength{ Term.Pixels }
            : Term.Pixels == 0.0f && !Term.HasLimits() ? FUILength{ Term.Percent, EUILengthKind::Percent }
            : FUILength{ Term.Pixels, EUILengthKind::Mixed, Term.Percent, Term.Least, Term.Most };
        return true;
    }

    bool UIStyle::ParseDeclaration(FStringView Name, FStringView Text, TVector<FUIPropertyDecl>& Out, FName File)
    {
        constexpr FStringView kImportant = "important";
        if (const int32 Mark = Text.FindLast('!'); Mark >= 0 && EqualsIgnoreCase(Text.RightChop(Mark + 1).TrimStartAndEnd(), kImportant))
        {
            const int32 First = Out.Num();
            const bool bParsed = ParseDeclaration(Name, Text.Left(Mark).TrimStartAndEnd(), Out, File);
            for (int32 Index = First; Index < Out.Num(); ++Index)
            {
                Out[Index].bImportant = true;
            }
            return bParsed;
        }

        const bool bVariable = Name.StartsWith("--");
        if (bVariable || Text.Contains(kVariableCall))
        {
            TVector<EUIProp> Props;
            if (!bVariable && !ExpandProperty(Name, Props))
            {
                return false;
            }
            auto Source = MakeShared<FUISourceText>();
            Source->Written = FString(Text.TrimStartAndEnd());
            Source->Name = FString(Name);
            Source->File = File;
            FUIPropertyDecl Decl;
            Decl.Value.Unit = EUIUnit::Pending;
            Decl.Value.Text = bVariable ? FName(Name) : FName();
            Decl.Value.Data = Source;
            for (const EUIProp Prop : Props)
            {
                Decl.Prop = Prop;
                Out.Add(Decl);
            }
            if (bVariable)
            {
                Out.Add(std::move(Decl));
            }
            return true;
        }

        if (const EUIProp Prop = FindProperty(Name); Prop != EUIProp::Count)
        {
            FUIPropertyDecl Decl{ Prop, {} };
            if (!ParseValue(Prop, Text, Decl.Value, File))
            {
                return false;
            }
            Out.Add(std::move(Decl));
            return true;
        }

        const FShorthandInfo* Shorthand = FindShorthand(Name);
        if (!Shorthand)
        {
            return false;
        }
        TVector<FStringView> Words;
        SplitWords(Text, Words);
        if (Words.IsEmpty())
        {
            return false;
        }

        const int32 FirstNew = Out.Num();
        const auto Add = [&](EUIProp Prop, FStringView Word)
        {
            FUIPropertyDecl Decl{ Prop, {} };
            if (!ParseValue(Prop, Word, Decl.Value, File))
            {
                return false;
            }
            Out.Add(std::move(Decl));
            return true;
        };
        const auto FallThrough = [&](const EUIProp* Props, int32 NumProps)
        {
            int32 Slot = 0;
            for (FStringView Word : Words)
            {
                while (Slot < NumProps && !Add(Props[Slot], Word))
                {
                    ++Slot;
                }
                if (Slot++ >= NumProps)
                {
                    return false;
                }
            }
            return true;
        };

        bool bParsed = true;
        switch (Shorthand->Kind)
        {
        case EShorthand::Box:
            bParsed = Words.Num() <= 4;
            for (int32 Side = 0; Side < 4 && bParsed; ++Side)
            {
                const int32 Word = Side < Words.Num() ? Side : Side == 3 && Words.Num() > 1 ? 1 : 0;
                bParsed = Add(Shorthand->Props[Side], Words[Word]);
            }
            break;
        case EShorthand::Replicate:
            bParsed = Words.Num() <= Shorthand->Num;
            for (int32 Slot = 0; Slot < Shorthand->Num && bParsed; ++Slot)
            {
                bParsed = Add(Shorthand->Props[Slot], Words[Math::Min(Slot, Words.Num() - 1)]);
            }
            break;
        case EShorthand::Repeat:
            for (int32 Slot = 0; Slot < Shorthand->Num && bParsed; Slot += 2)
            {
                bParsed = FallThrough(Shorthand->Props + Slot, 2);
            }
            break;
        case EShorthand::Flex:
            if (EqualsIgnoreCase(Words[0], "none"))
            {
                bParsed = Add(EUIProp::FlexGrow, "0") && Add(EUIProp::FlexShrink, "0") && Add(EUIProp::FlexBasis, "auto");
                break;
            }
            // Whatever the shorthand leaves out differs from the initial values of its longhands.
            bParsed = Add(EUIProp::FlexGrow, "1") && Add(EUIProp::FlexShrink, "1") && Add(EUIProp::FlexBasis, "0px")
                && FallThrough(Shorthand->Props, Shorthand->Num);
            break;
        case EShorthand::FallThrough:
            bParsed = FallThrough(Shorthand->Props, Shorthand->Num);
            break;
        case EShorthand::Slashed:
        {
            Words.Reset();
            SplitTopLevel(Text, '/', Words);
            const bool bLines = Shorthand->Props[0] >= EUIProp::GridRowStart;
            bParsed = !Words.IsEmpty() && Words.Num() <= Shorthand->Num;
            for (int32 Slot = 0; Slot < Shorthand->Num && bParsed; ++Slot)
            {
                // A side that is left out goes by the same area as its counterpart, or by where the item ends up.
                FUIPropertyDecl Named;
                const FStringView Counterpart = Words[Slot >= 2 && Words.Num() > Slot - 2 ? Slot - 2 : 0];
                const bool bArea = bLines && ParseValue(Shorthand->Props[0], Counterpart, Named.Value) && Named.Value.Unit == EUIUnit::String;
                bParsed = Add(Shorthand->Props[Slot], Slot < Words.Num() ? Words[Slot] : bArea ? Counterpart : bLines ? FStringView("auto") : FStringView("none"));
            }
            break;
        }
        }
        if (!bParsed)
        {
            Out.SetNum(FirstNew);
        }
        return bParsed;
    }

    void UIStyle::Begin(FUIComputedStyle& Out, const FUIComputedStyle* Parent, FUIUnits& Units)
    {
        Out.Box = FUIBoxStyle();
        Out.Paint = FUIPaintStyle();
        Out.Font = Parent ? Parent->Font : FUIFontStyle();
        Out.Ink = Parent ? Parent->Ink : FUIInkStyle();
        Units.FontSize = Out.Font.Size;
    }

    void UIStyle::Apply(FUIComputedStyle& Out, const FUIPropertyDecl& Decl, const FUIComputedStyle* Parent, FUIUnits& Units)
    {
        if (Decl.Value.Unit == EUIUnit::Inherit)
        {
            if (Parent)
            {
                Apply(Out, { Decl.Prop, Read(*Parent, Decl.Prop) }, Parent, Units);
            }
            return;
        }
        if (Decl.Value.Unit == EUIUnit::CurrentColor)
        {
            const FUIColor Inherited = Parent ? Parent->Ink.Color : FUIInkStyle().Color;
            Apply(Out, { Decl.Prop, FUIValue::MakeColor(Decl.Prop == EUIProp::Color ? Inherited : Out.Ink.Color) }, Parent, Units);
            return;
        }
        if (Decl.Value.Unit == EUIUnit::Pending || Decl.Value.Unit == EUIUnit::None)
        {
            return;
        }

        const FUIValue& Value = Decl.Value;
        const auto Length = [&] { return Value.Unit == EUIUnit::Calc ? ToLength(Value, Units).Value : Units.Length(Value.Number, Value.Unit); };
        const auto LengthOf = [&](float Base) { return ToLength(Value, Units).Resolve(Base); };
        const auto Side = [&](EUIProp First) { return uint32(Decl.Prop) - uint32(First); };
        const auto Data = [&]<typename T>(TSharedPtr<const T>& Target) { Target = StaticCastSharedPtr<const T>(Value.Data); };

        switch (Decl.Prop)
        {
        case EUIProp::MarginTop: case EUIProp::MarginRight: case EUIProp::MarginBottom: case EUIProp::MarginLeft:
            Out.Box.Margin[Side(EUIProp::MarginTop)] = ToLength(Value, Units); break;
        case EUIProp::PaddingTop: case EUIProp::PaddingRight: case EUIProp::PaddingBottom: case EUIProp::PaddingLeft:
            Out.Box.Padding[Side(EUIProp::PaddingTop)] = ToLength(Value, Units); break;
        case EUIProp::BorderTopWidth: case EUIProp::BorderRightWidth: case EUIProp::BorderBottomWidth: case EUIProp::BorderLeftWidth:
            Out.Box.Border[Side(EUIProp::BorderTopWidth)] = ToBorderWidth(Length()); break;
        case EUIProp::BorderTopColor: case EUIProp::BorderRightColor: case EUIProp::BorderBottomColor: case EUIProp::BorderLeftColor:
            Out.Paint.BorderColor[Side(EUIProp::BorderTopColor)] = Value.Color; break;
        case EUIProp::BorderTopLeftRadius: case EUIProp::BorderTopRightRadius: case EUIProp::BorderBottomRightRadius: case EUIProp::BorderBottomLeftRadius:
            Out.Paint.Radius[Side(EUIProp::BorderTopLeftRadius)] = ToLength(Value, Units); break;
        case EUIProp::Display:          Out.Box.Display = EUIDisplay(Value.Keyword()); break;
        case EUIProp::Position:         Out.Box.Position = EUIPosition(Value.Keyword()); break;
        case EUIProp::Top: case EUIProp::Right: case EUIProp::Bottom: case EUIProp::Left:
            Out.Box.Inset[Side(EUIProp::Top)] = ToLength(Value, Units); break;
        case EUIProp::Float:            Out.Box.Float = EUIFloat(Value.Keyword()); break;
        case EUIProp::Clear:            Out.Box.Clear = EUIClear(Value.Keyword()); break;
        case EUIProp::BoxSizing:        Out.Box.BoxSizing = EUIBoxSizing(Value.Keyword()); break;
        case EUIProp::ZIndex:
            Out.Paint.bZIndexAuto = Value.IsKeyword();
            Out.Paint.ZIndex = Value.IsKeyword() ? 0.0f : Value.Number;
            break;
        case EUIProp::Width:            Out.Box.Width = ToLength(Value, Units); break;
        case EUIProp::MinWidth:         Out.Box.MinWidth = ToLength(Value, Units); break;
        case EUIProp::MaxWidth:         Out.Box.MaxWidth = ToMaxLength(Value, Units); break;
        case EUIProp::Height:           Out.Box.Height = ToLength(Value, Units); break;
        case EUIProp::MinHeight:        Out.Box.MinHeight = ToLength(Value, Units); break;
        case EUIProp::MaxHeight:        Out.Box.MaxHeight = ToMaxLength(Value, Units); break;
        case EUIProp::LineHeight:
            Out.Font.LineHeightFactor = Value.IsLength() || Value.Unit == EUIUnit::Calc ? -1.0f : Value.Unit == EUIUnit::Percent ? Value.Number * 0.01f : Value.Number;
            Out.Font.LineHeight = Out.Font.LineHeightFactor < 0.0f ? Length() : Out.Font.Size * Out.Font.LineHeightFactor;
            break;
        case EUIProp::VerticalAlign:
            Out.Box.VerticalAlign = Value.IsKeyword() ? EUIVerticalAlign(Value.Keyword()) : EUIVerticalAlign::Length;
            Out.Box.VerticalAlignLength = Value.IsKeyword() ? 0.0f : LengthOf(Out.Font.LineHeight);
            break;
        case EUIProp::OverflowX:        Out.Box.OverflowX = EUIOverflow(Value.Keyword()); break;
        case EUIProp::OverflowY:        Out.Box.OverflowY = EUIOverflow(Value.Keyword()); break;
        case EUIProp::Clip:
            Out.Paint.Clip = Value.IsKeyword() ? EUIClip(Value.Keyword()) : EUIClip::Number;
            Out.Paint.ClipNumber = Value.IsKeyword() ? int8(0) : int8(Value.Number);
            break;
        case EUIProp::Visibility:       Out.Paint.bVisible = Value.Keyword() == 0; break;
        case EUIProp::TextOverflow:
            Out.Paint.bEllipsis = Value.IsKeyword() && Value.Keyword() == 1;
            Out.Paint.OverflowText = Value.IsKeyword() ? FName() : Value.Text;
            break;
        case EUIProp::BackgroundColor:  Out.Paint.Background = Value.Color; break;
        case EUIProp::Color:            Out.Ink.Color = Value.Color; break;
        case EUIProp::CaretColor:
            Out.Ink.bCaretAuto = Value.IsKeyword();
            Out.Ink.CaretColor = Value.Color;
            break;
        case EUIProp::ImageColor:       Out.Paint.ImageColor = Value.Color; break;
        case EUIProp::Opacity:          Out.Ink.Opacity = Math::Clamp(Value.Number, 0.0f, 1.0f); break;
        case EUIProp::FontFamily:       Out.Font.Family = Value.Text; break;
        case EUIProp::FontStyle:        Out.Font.bItalic = Value.Keyword() == 1; break;
        case EUIProp::FontWeight:       Out.Font.Weight = Value.IsKeyword() ? (Value.Keyword() == 1 ? uint16(700) : uint16(400)) : uint16(Value.Number); break;
        case EUIProp::FontSize:
        {
            const float ParentSize = Parent ? Parent->Font.Size : FUIFontStyle().Size;
            Units.FontSize = ParentSize;
            Out.Font.Size = LengthOf(ParentSize);
            Units.FontSize = Out.Font.Size;
            if (Out.Font.LineHeightFactor >= 0.0f)
            {
                Out.Font.LineHeight = Out.Font.Size * Out.Font.LineHeightFactor;
            }
            break;
        }
        case EUIProp::FontKerning:      Out.Font.Kerning = EUIKerning(Value.Keyword()); break;
        case EUIProp::LetterSpacing:    Out.Font.LetterSpacing = Value.IsKeyword() ? 0.0f : Length(); break;
        case EUIProp::TextAlign:        Out.Font.Align = EUITextAlign(Value.Keyword()); break;
        case EUIProp::TextDecoration:   Out.Ink.Decoration = EUITextDecoration(Value.Keyword()); break;
        case EUIProp::TextTransform:    Out.Font.Transform = EUITextTransform(Value.Keyword()); break;
        case EUIProp::WhiteSpace:       Out.Font.WhiteSpace = EUIWhiteSpace(Value.Keyword()); break;
        case EUIProp::WordBreak:        Out.Font.WordBreak = EUIWordBreak(Value.Keyword()); break;
        case EUIProp::RowGap:           Out.Box.RowGap = ToLength(Value, Units); break;
        case EUIProp::ColumnGap:        Out.Box.ColumnGap = ToLength(Value, Units); break;
        case EUIProp::Cursor:           Out.Ink.Cursor = Value.Text; break;
        case EUIProp::Drag:             Out.Paint.Drag = EUIDrag(Value.Keyword()); break;
        case EUIProp::TabIndex:         Out.Paint.bTabStop = Value.Keyword() == 1; break;
        case EUIProp::Focus:            Out.Ink.bFocusable = Value.Keyword() == 1; break;
        case EUIProp::NavUp: case EUIProp::NavRight: case EUIProp::NavDown: case EUIProp::NavLeft:
            Out.Paint.Nav[Side(EUIProp::NavUp)] = Value.IsKeyword() ? EUINavigation(Value.Keyword()) : EUINavigation::Target;
            Out.Paint.NavTarget[Side(EUIProp::NavUp)] = Value.Text;
            break;
        case EUIProp::ScrollbarMargin:  Out.Paint.ScrollbarMargin = Length(); break;
        case EUIProp::OverscrollBehavior: Out.Paint.bOverscrollContain = Value.Keyword() == 1; break;
        case EUIProp::PointerEvents:    Out.Ink.bPointerEvents = Value.Keyword() == 1; break;
        case EUIProp::Perspective:      Out.Paint.Perspective = Value.IsKeyword() ? 0.0f : Length(); break;
        case EUIProp::PerspectiveOriginX: Out.Paint.PerspectiveOrigin[0] = ToOrigin(Value, Units); break;
        case EUIProp::PerspectiveOriginY: Out.Paint.PerspectiveOrigin[1] = ToOrigin(Value, Units); break;
        case EUIProp::TransformOriginX: Out.Paint.TransformOrigin[0] = ToOrigin(Value, Units); break;
        case EUIProp::TransformOriginY: Out.Paint.TransformOrigin[1] = ToOrigin(Value, Units); break;
        case EUIProp::TransformOriginZ: Out.Paint.TransformOriginZ = Length(); break;
        case EUIProp::Transform:        Data(Out.Paint.Transform); break;
        case EUIProp::Transition:       Data(Out.Paint.Transition); break;
        case EUIProp::Animation:        Data(Out.Paint.Animation); break;
        case EUIProp::Decorator:        Data(Out.Paint.Decorators); break;
        case EUIProp::MaskImage:        Data(Out.Paint.MaskImage); break;
        case EUIProp::FontEffect:       Data(Out.Ink.FontEffects); break;
        case EUIProp::Filter:           Data(Out.Paint.Filter); break;
        case EUIProp::BackdropFilter:   Data(Out.Paint.BackdropFilter); break;
        case EUIProp::MixBlendMode:     Out.Paint.Blend = EUIBlend(Value.Keyword()); break;
        case EUIProp::BoxShadow:        Data(Out.Paint.BoxShadow); break;
        case EUIProp::FillImage:        Out.Paint.FillImage = Value.Text; break;
        case EUIProp::AlignContent:     Out.Box.AlignContent = EUIDistribute(Value.Keyword()); break;
        case EUIProp::JustifyContent:   Out.Box.JustifyContent = EUIDistribute(Value.Keyword()); break;
        case EUIProp::AlignItems:       Out.Box.AlignItems = EUIAlign(Value.Keyword()); break;
        case EUIProp::AlignSelf:
            Out.Box.bAlignSelfAuto = Value.Keyword() == 0;
            Out.Box.AlignSelf = Value.Keyword() == 0 ? EUIAlign::Stretch : EUIAlign(Value.Keyword() - 1);
            break;
        case EUIProp::FlexBasis:        Out.Box.FlexBasis = ToLength(Value, Units); break;
        case EUIProp::FlexDirection:    Out.Box.FlexDirection = EUIFlexDirection(Value.Keyword()); break;
        case EUIProp::FlexGrow:         Out.Box.FlexGrow = Value.Number; break;
        case EUIProp::FlexShrink:       Out.Box.FlexShrink = Value.Number; break;
        case EUIProp::FlexWrap:         Out.Box.FlexWrap = EUIFlexWrap(Value.Keyword()); break;
        case EUIProp::JustifyItems:     Out.Box.JustifyItems = EUIAlign(Value.Keyword()); break;
        case EUIProp::JustifySelf:
            Out.Box.bJustifySelfAuto = Value.Keyword() == 0;
            Out.Box.JustifySelf = Value.Keyword() == 0 ? EUIAlign::Stretch : EUIAlign(Value.Keyword() - 1);
            break;
        case EUIProp::Order:            Out.Box.Order = int16(Math::Clamp(Value.Number, -30000.0f, 30000.0f)); break;
        case EUIProp::AspectRatio:      Out.Box.AspectRatio = Value.IsKeyword() ? 0.0f : Value.Number; break;
        case EUIProp::OutlineWidth:     Out.Paint.OutlineWidth = ToBorderWidth(Length()); break;
        case EUIProp::OutlineColor:     Out.Paint.OutlineColor = Value.Color; Out.Paint.bOutlineInColor = false; break;
        case EUIProp::OutlineOffset:    Out.Paint.OutlineOffset = Length(); break;
        case EUIProp::GridTemplateColumns: Data(Out.Box.GridColumns); break;
        case EUIProp::GridTemplateRows: Data(Out.Box.GridRows); break;
        case EUIProp::GridTemplateAreas: Data(Out.Box.GridAreas); break;
        case EUIProp::GridAutoColumns:  Data(Out.Box.GridAutoColumns); break;
        case EUIProp::GridAutoRows:     Data(Out.Box.GridAutoRows); break;
        case EUIProp::GridAutoFlow:
            Out.Box.bGridByColumn = Value.Keyword() == 1 || Value.Keyword() == 4;
            Out.Box.bGridDense = Value.Keyword() >= 2;
            break;
        case EUIProp::GridRowStart: case EUIProp::GridColumnStart: case EUIProp::GridRowEnd: case EUIProp::GridColumnEnd:
        {
            FUIGridLine& Line = Out.Box.GridLines[Side(EUIProp::GridRowStart)];
            Line = FUIGridLine();
            Line.Area = Value.Unit == EUIUnit::String ? Value.Text : FName();
            Line.Line = Value.Unit == EUIUnit::Number ? int16(Value.Number) : int16(0);
            Line.Span = Value.Unit == EUIUnit::X ? int16(Value.Number) : int16(0);
            break;
        }
        case EUIProp::Count:            break;
        }
    }

    FUIValue UIStyle::Read(const FUIComputedStyle& Style, EUIProp Prop)
    {
        const FUIBoxStyle& Box = Style.Box;
        const FUIPaintStyle& Paint = Style.Paint;
        const auto Side = [&](EUIProp First) { return uint32(Prop) - uint32(First); };
        const auto Px = [](float Value) { return FUIValue::MakeNumber(Value, EUIUnit::Px); };
        const auto Key = [](auto Value) { return FUIValue::MakeKeyword(int32(Value)); };
        const auto Name = [](FName Text) { FUIValue Value; Value.Unit = EUIUnit::String; Value.Text = Text; return Value; };

        switch (Prop)
        {
        case EUIProp::MarginTop: case EUIProp::MarginRight: case EUIProp::MarginBottom: case EUIProp::MarginLeft:
            return FromLength(Box.Margin[Side(EUIProp::MarginTop)]);
        case EUIProp::PaddingTop: case EUIProp::PaddingRight: case EUIProp::PaddingBottom: case EUIProp::PaddingLeft:
            return FromLength(Box.Padding[Side(EUIProp::PaddingTop)]);
        case EUIProp::BorderTopWidth: case EUIProp::BorderRightWidth: case EUIProp::BorderBottomWidth: case EUIProp::BorderLeftWidth:
            return Px(Box.Border[Side(EUIProp::BorderTopWidth)]);
        case EUIProp::BorderTopColor: case EUIProp::BorderRightColor: case EUIProp::BorderBottomColor: case EUIProp::BorderLeftColor:
            return FUIValue::MakeColor(Paint.BorderColor[Side(EUIProp::BorderTopColor)]);
        case EUIProp::BorderTopLeftRadius: case EUIProp::BorderTopRightRadius: case EUIProp::BorderBottomRightRadius: case EUIProp::BorderBottomLeftRadius:
            return FromLength(Paint.Radius[Side(EUIProp::BorderTopLeftRadius)]);
        case EUIProp::Display:            return Key(Box.Display);
        case EUIProp::Position:           return Key(Box.Position);
        case EUIProp::Top: case EUIProp::Right: case EUIProp::Bottom: case EUIProp::Left:
            return FromLength(Box.Inset[Side(EUIProp::Top)]);
        case EUIProp::ZIndex:             return Paint.bZIndexAuto ? Key(0) : FUIValue::MakeNumber(Paint.ZIndex);
        case EUIProp::Width:              return FromLength(Box.Width);
        case EUIProp::MinWidth:           return FromLength(Box.MinWidth);
        case EUIProp::MaxWidth:           return FromMaxLength(Box.MaxWidth);
        case EUIProp::Height:             return FromLength(Box.Height);
        case EUIProp::MinHeight:          return FromLength(Box.MinHeight);
        case EUIProp::MaxHeight:          return FromMaxLength(Box.MaxHeight);
        case EUIProp::LineHeight:         return Style.Font.LineHeightFactor >= 0.0f ? FUIValue::MakeNumber(Style.Font.LineHeightFactor) : Px(Style.Font.LineHeight);
        case EUIProp::Visibility:         return Key(Paint.bVisible ? 0 : 1);
        case EUIProp::BackgroundColor:    return FUIValue::MakeColor(Paint.Background);
        case EUIProp::Color:              return FUIValue::MakeColor(Style.Ink.Color);
        case EUIProp::CaretColor:         return Style.Ink.bCaretAuto ? Key(0) : FUIValue::MakeColor(Style.Ink.CaretColor);
        case EUIProp::ImageColor:         return FUIValue::MakeColor(Paint.ImageColor);
        case EUIProp::Opacity:            return FUIValue::MakeNumber(Style.Ink.Opacity);
        case EUIProp::FontSize:           return Px(Style.Font.Size);
        case EUIProp::LetterSpacing:      return Px(Style.Font.LetterSpacing);
        case EUIProp::RowGap:             return FromLength(Box.RowGap);
        case EUIProp::ColumnGap:          return FromLength(Box.ColumnGap);
        case EUIProp::ScrollbarMargin:    return Px(Paint.ScrollbarMargin);
        case EUIProp::Perspective:        return Paint.Perspective > 0.0f ? Px(Paint.Perspective) : Key(0);
        case EUIProp::PerspectiveOriginX: return FromLength(Paint.PerspectiveOrigin[0]);
        case EUIProp::PerspectiveOriginY: return FromLength(Paint.PerspectiveOrigin[1]);
        case EUIProp::TransformOriginX:   return FromLength(Paint.TransformOrigin[0]);
        case EUIProp::TransformOriginY:   return FromLength(Paint.TransformOrigin[1]);
        case EUIProp::TransformOriginZ:   return Px(Paint.TransformOriginZ);
        case EUIProp::Transform:          return FromData(Paint.Transform);
        case EUIProp::Decorator:          return FromData(Paint.Decorators);
        case EUIProp::MaskImage:          return FromData(Paint.MaskImage);
        case EUIProp::FontEffect:         return FromData(Style.Ink.FontEffects);
        case EUIProp::Filter:             return FromData(Paint.Filter);
        case EUIProp::BackdropFilter:     return FromData(Paint.BackdropFilter);
        case EUIProp::MixBlendMode:       return FUIValue::MakeKeyword(int32(Paint.Blend));
        case EUIProp::BoxShadow:          return FromData(Paint.BoxShadow);
        case EUIProp::FillImage:          return Name(Paint.FillImage);
        case EUIProp::FlexBasis:          return FromLength(Box.FlexBasis);
        case EUIProp::FlexGrow:           return FUIValue::MakeNumber(Box.FlexGrow);
        case EUIProp::FlexShrink:         return FUIValue::MakeNumber(Box.FlexShrink);
        case EUIProp::Float:              return Key(Box.Float);
        case EUIProp::Clear:              return Key(Box.Clear);
        case EUIProp::BoxSizing:          return Key(Box.BoxSizing);
        case EUIProp::VerticalAlign:      return Box.VerticalAlign == EUIVerticalAlign::Length ? Px(Box.VerticalAlignLength) : Key(Box.VerticalAlign);
        case EUIProp::OverflowX:          return Key(Box.OverflowX);
        case EUIProp::OverflowY:          return Key(Box.OverflowY);
        case EUIProp::Clip:               return Paint.Clip == EUIClip::Number ? FUIValue::MakeNumber(Paint.ClipNumber) : Key(Paint.Clip);
        case EUIProp::TextOverflow:       return Paint.OverflowText.IsNone() ? Key(Paint.bEllipsis ? 1 : 0) : Name(Paint.OverflowText);
        case EUIProp::FontFamily:         return Name(Style.Font.Family);
        case EUIProp::FontStyle:          return Key(Style.Font.bItalic ? 1 : 0);
        case EUIProp::FontWeight:         return FUIValue::MakeNumber(Style.Font.Weight);
        case EUIProp::FontKerning:        return Key(Style.Font.Kerning);
        case EUIProp::TextAlign:          return Key(Style.Font.Align);
        case EUIProp::TextDecoration:     return Key(Style.Ink.Decoration);
        case EUIProp::TextTransform:      return Key(Style.Font.Transform);
        case EUIProp::WhiteSpace:         return Key(Style.Font.WhiteSpace);
        case EUIProp::WordBreak:          return Key(Style.Font.WordBreak);
        case EUIProp::Cursor:             return Name(Style.Ink.Cursor);
        case EUIProp::Drag:               return Key(Paint.Drag);
        case EUIProp::TabIndex:           return Key(Paint.bTabStop ? 1 : 0);
        case EUIProp::Focus:              return Key(Style.Ink.bFocusable ? 1 : 0);
        case EUIProp::NavUp: case EUIProp::NavRight: case EUIProp::NavDown: case EUIProp::NavLeft:
        {
            const uint32 Way = Side(EUIProp::NavUp);
            return Paint.Nav[Way] == EUINavigation::Target ? Name(Paint.NavTarget[Way]) : Key(Paint.Nav[Way]);
        }
        case EUIProp::OverscrollBehavior: return Key(Paint.bOverscrollContain ? 1 : 0);
        case EUIProp::PointerEvents:      return Key(Style.Ink.bPointerEvents ? 1 : 0);
        case EUIProp::Transition:         return FromData(Paint.Transition);
        case EUIProp::Animation:          return FromData(Paint.Animation);
        case EUIProp::AlignContent:       return Key(Box.AlignContent);
        case EUIProp::AlignItems:         return Key(Box.AlignItems);
        case EUIProp::AlignSelf:          return Key(Box.bAlignSelfAuto ? 0 : int32(Box.AlignSelf) + 1);
        case EUIProp::FlexDirection:      return Key(Box.FlexDirection);
        case EUIProp::FlexWrap:           return Key(Box.FlexWrap);
        case EUIProp::JustifyContent:     return Key(Box.JustifyContent);
        case EUIProp::JustifyItems:       return Key(Box.JustifyItems);
        case EUIProp::JustifySelf:        return Key(Box.bJustifySelfAuto ? 0 : int32(Box.JustifySelf) + 1);
        case EUIProp::Order:              return FUIValue::MakeNumber(Box.Order);
        case EUIProp::AspectRatio:        return Box.AspectRatio > 0.0f ? FUIValue::MakeNumber(Box.AspectRatio) : Key(0);
        case EUIProp::OutlineWidth:       return Px(Paint.OutlineWidth);
        case EUIProp::OutlineColor:       return FUIValue::MakeColor(Paint.bOutlineInColor ? Style.Ink.Color : Paint.OutlineColor);
        case EUIProp::OutlineOffset:      return Px(Paint.OutlineOffset);
        case EUIProp::GridTemplateColumns: return FromData(Box.GridColumns);
        case EUIProp::GridTemplateRows:   return FromData(Box.GridRows);
        case EUIProp::GridTemplateAreas:  return FromData(Box.GridAreas);
        case EUIProp::GridAutoColumns:    return FromData(Box.GridAutoColumns);
        case EUIProp::GridAutoRows:       return FromData(Box.GridAutoRows);
        case EUIProp::GridAutoFlow:       return Key(Box.bGridDense ? (Box.bGridByColumn ? 4 : 3) : Box.bGridByColumn ? 1 : 0);
        case EUIProp::GridRowStart: case EUIProp::GridColumnStart: case EUIProp::GridRowEnd: case EUIProp::GridColumnEnd:
        {
            const FUIGridLine& Line = Box.GridLines[Side(EUIProp::GridRowStart)];
            return !Line.Area.IsNone() ? Name(Line.Area) : Line.Span > 0 ? FUIValue::MakeNumber(Line.Span, EUIUnit::X) : Line.Line != 0 ? FUIValue::MakeNumber(Line.Line) : Key(0);
        }
        case EUIProp::Count:              break;
        }
        return FUIValue();
    }

    FString UIStyle::ToText(EUIProp Prop, const FUIValue& Value)
    {
        switch (Value.Unit)
        {
        case EUIUnit::None:         return {};
        case EUIUnit::Keyword:
        {
            FStringView Word;
            int32 Index = 0;
            StringUtils::ForEachPart(kProperties[uint32(Prop)].Keywords, ',', [&](FStringView Part) { Word = Part; return Index++ < Value.Keyword(); });
            return FString(Word);
        }
        case EUIUnit::Color:
            return Value.Color.A == 255 ? Format("#{:02x}{:02x}{:02x}", Value.Color.R, Value.Color.G, Value.Color.B)
                : Format("#{:02x}{:02x}{:02x}{:02x}", Value.Color.R, Value.Color.G, Value.Color.B, Value.Color.A);
        case EUIUnit::String:       return FString(*Value.Text);
        case EUIUnit::Data:         return !Value.Data ? FString("none") : Value.Data->Written.IsEmpty() ? FString("(changing)") : Value.Data->Written;
        case EUIUnit::CurrentColor: return "currentcolor";
        case EUIUnit::Inherit:      return "inherit";
        case EUIUnit::Pending:      return Value.Data->Written;
        case EUIUnit::Calc:
        {
            const FUILength& Known = static_cast<const FUICalc&>(*Value.Data).Known;
            return !Value.Data->Written.IsEmpty() ? Value.Data->Written : Format("calc({}px + {}%)", Known.Value, Known.Percent);
        }
        default:
        {
            constexpr FStringView kUnits[] = { "", "%", "px", "dp", "em", "rem", "vw", "vh", "in", "cm", "mm", "pt", "pc", "x", "deg", "rad" };
            const bool bSpan = Value.Unit == EUIUnit::X && Prop >= EUIProp::GridRowStart;
            return Format("{}{}{}", bSpan ? "span " : "", Value.Number, bSpan ? FStringView() : kUnits[int32(Value.Unit) - int32(EUIUnit::Number)]);
        }
        }
    }

    FMatrix4 UIStyle::MakeMatrix(const FUITransformOp& Op, const FUIUnits& Units, FVector2 Size)
    {
        FMatrix4 Result = FMatrix4::Identity();
        switch (Op.Kind)
        {
        case EUITransformKind::Matrix:
            for (int32 Index = 0; Index < 16; ++Index)
            {
                Result[Index / 4][Index % 4] = Op.Values[Index];
            }
            break;
        case EUITransformKind::Translate:
            return Math::Translate(Result, FVector3(
                Units.Resolve({ Op.Values[0], Op.Units[0] }, Size.x),
                Units.Resolve({ Op.Values[1], Op.Units[1] }, Size.y),
                Units.Resolve({ Op.Values[2], Op.Units[2] }, 0.0f)));
        case EUITransformKind::Scale:
            return Math::Scale(Result, FVector3(Op.Values[0], Op.Values[1], Op.Values[2]));
        case EUITransformKind::Rotate:
        {
            const FVector3 Axis(Op.Values[0], Op.Values[1], Op.Values[2]);
            return Math::Length(Axis) > 0.0f ? Math::Rotate(Result, Op.Values[3], Math::Normalize(Axis)) : Result;
        }
        case EUITransformKind::Skew:
            Result[1][0] = std::tan(Op.Values[0]);
            Result[0][1] = std::tan(Op.Values[1]);
            break;
        case EUITransformKind::Perspective:
            if (const float Distance = Units.Resolve({ Op.Values[0], Op.Units[0] }, 0.0f); Distance > 0.0f)
            {
                Result[2][3] = -1.0f / Distance;
            }
            break;
        }
        return Result;
    }

    bool UIStyle::Interpolate(EUIProp Prop, const FUIValue& From, const FUIValue& To, float T, const FUIUnits& Units, FUIValue& Out)
    {
        Out = To;
        if (From.Unit == EUIUnit::Color && To.Unit == EUIUnit::Color)
        {
            Out.Color = LerpColor(From.Color, To.Color, T);
            return true;
        }
        if (From.Unit == EUIUnit::Data && To.Unit == EUIUnit::Data)
        {
            const auto Blend = [&]<typename TList>(auto Function)
            {
                Out.Data = Function(static_cast<const TList*>(From.Data.Get()), static_cast<const TList*>(To.Data.Get()), T, Units);
                return Out.Data != nullptr;
            };
            switch (Prop)
            {
            case EUIProp::Transform:      return Blend.operator()<FUITransformList>(&LerpTransform);
            case EUIProp::BoxShadow:      return Blend.operator()<FUIBoxShadowList>(&LerpBoxShadow);
            case EUIProp::Filter:
            case EUIProp::BackdropFilter: return Blend.operator()<FUIFilterList>(&LerpFilter);
            case EUIProp::Decorator:
            case EUIProp::MaskImage:      return Blend.operator()<FUIDecoratorList>(&LerpDecorator);
            default:                      return false;
            }
        }
        if (Prop == EUIProp::Display && From.IsKeyword() && To.IsKeyword())
        {
            const bool bHiding = To.Keyword() == int32(EUIDisplay::None);
            const bool bShowing = From.Keyword() == int32(EUIDisplay::None);
            Out = bHiding && T < 1.0f ? From : To;
            return bHiding || bShowing;
        }
        // Showing something starts at once and hiding it waits for the end.
        if (Prop == EUIProp::Visibility && From.IsKeyword() && To.IsKeyword())
        {
            Out = FUIValue::MakeKeyword(T >= 1.0f ? To.Keyword() : Math::Min(From.Keyword(), To.Keyword()));
            return true;
        }
        const auto IsNumeric = [](const FUIValue& Value) { return Value.Unit >= EUIUnit::Number && Value.Unit <= EUIUnit::Pc; };
        const auto IsAnyLength = [](const FUIValue& Value) { return Value.IsLength() || Value.Unit == EUIUnit::Percent || Value.Unit == EUIUnit::Calc; };
        if (IsAnyLength(From) && IsAnyLength(To) && (From.Unit == EUIUnit::Calc || To.Unit == EUIUnit::Calc || (From.Unit == EUIUnit::Percent) != (To.Unit == EUIUnit::Percent)))
        {
            const FUILength A = ToLength(From, Units);
            const FUILength B = ToLength(To, Units);
            const auto Pixels = [](const FUILength& Length) { return Length.Kind == EUILengthKind::Percent ? 0.0f : Length.Value; };
            const auto Percent = [](const FUILength& Length) { return Length.Kind == EUILengthKind::Percent ? Length.Value : Length.Percent; };
            Out = FromLength({ Math::Lerp(Pixels(A), Pixels(B), T), EUILengthKind::Mixed, Math::Lerp(Percent(A), Percent(B), T),
                T < 1.0f ? A.Least : B.Least, T < 1.0f ? A.Most : B.Most });
            return true;
        }
        if (!IsNumeric(From) || !IsNumeric(To))
        {
            return false;
        }
        FUINumeric Blended;
        if (!LerpNumeric({ From.Number, From.Unit }, { To.Number, To.Unit }, T, Units, Blended))
        {
            return false;
        }
        Out.Number = Blended.Number;
        Out.Unit = Blended.Unit;
        return true;
    }
}
