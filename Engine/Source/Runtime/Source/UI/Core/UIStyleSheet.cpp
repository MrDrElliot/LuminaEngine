#include "UIStyleSheet.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UIElement.h"

namespace Lumina
{
    namespace
    {
        constexpr uint32 kTagSpecificity = 1;
        constexpr uint32 kClassSpecificity = 1000;
        constexpr uint32 kIdSpecificity = 1000000;

        constexpr FStringView kBlanks = " \t\r\n";
        // Pages written for the library this one took over from may still spell their own properties with it.
        constexpr FStringView kVendorPrefix = "-rmlui-";

        struct FPseudoName
        {
            FStringView Name;
            EUIPseudo   Pseudo;
        };

        constexpr FPseudoName kPseudoNames[] =
        {
            { "hover", EUIPseudo::Hover }, { "focus", EUIPseudo::Focus }, { "focus-visible", EUIPseudo::FocusVisible }, { "active", EUIPseudo::Active },
            { "checked", EUIPseudo::Checked }, { "disabled", EUIPseudo::Disabled }, { "selected", EUIPseudo::Selected }, { "drag", EUIPseudo::Drag },
            { "placeholder-shown", EUIPseudo::PlaceholderShown },
        };

        struct FStructureName
        {
            FStringView  Name;
            EUIStructure Kind;
            bool         bArgument;
        };

        constexpr FStructureName kStructureNames[] =
        {
            { "nth-child", EUIStructure::NthChild, true }, { "nth-last-child", EUIStructure::NthLastChild, true },
            { "nth-of-type", EUIStructure::NthOfType, true }, { "nth-last-of-type", EUIStructure::NthLastOfType, true },
            { "first-child", EUIStructure::NthChild, false }, { "last-child", EUIStructure::NthLastChild, false },
            { "first-of-type", EUIStructure::NthOfType, false }, { "last-of-type", EUIStructure::NthLastOfType, false },
            { "only-child", EUIStructure::OnlyChild, false }, { "only-of-type", EUIStructure::OnlyOfType, false },
            { "empty", EUIStructure::Empty, false }, { "scope", EUIStructure::Scope, false }, { "root", EUIStructure::Root, false }, { "not", EUIStructure::Not, true },
            { "is", EUIStructure::Is, true }, { "where", EUIStructure::Where, true },
        };

        int32 ParseInteger(FStringView Text)
        {
            float Value = 0.0f;
            std::ignore = UIStyle::ParseFloat(Text, Value);
            return int32(Value);
        }

        // even, odd, a number, or An+B with blanks anywhere.
        void ParseNth(FStringView Text, FUIStructureTest& Out)
        {
            FString Packed;
            for (const char C : Text)
            {
                if (!kBlanks.Contains(C))
                {
                    Packed.AppendChar(C);
                }
            }
            const FStringView View = Packed.View();
            if (View == "even" || View == "odd")
            {
                Out.A = 2;
                Out.B = View == "odd" ? 1 : 0;
                return;
            }
            const int32 N = View.Find('n');
            if (N < 0)
            {
                Out.B = ParseInteger(View);
                return;
            }
            const FStringView Factor = View.Left(N);
            Out.A = Factor.IsEmpty() || Factor == "+" ? 1 : Factor == "-" ? -1 : ParseInteger(Factor);
            Out.B = ParseInteger(View.RightChop(N + 1));
        }

        uint32 SpecificityOf(const FUICompound& Compound)
        {
            uint32 Sum = (Compound.Tag.IsNone() ? 0 : kTagSpecificity) + (Compound.Id.IsNone() ? 0 : kIdSpecificity);
            uint32 NumClassLike = uint32(Compound.Classes.Num() + Compound.Attributes.Num()) + uint32(std::popcount(Compound.Pseudo));
            for (const FUIStructureTest& Test : Compound.Structure)
            {
                if (!Test.Selectors || Test.Kind == EUIStructure::Where)
                {
                    NumClassLike += Test.Selectors ? 0 : 1;
                    continue;
                }
                uint32 Strongest = 0;
                for (const FUISelector& Selector : *Test.Selectors)
                {
                    Strongest = Math::Max(Strongest, Selector.Specificity);
                }
                Sum += Strongest;
            }
            return Sum + NumClassLike * kClassSpecificity;
        }

        // Whether elements coming and going around an element can change if it matches.
        bool LooksAround(const FUICompound& Compound)
        {
            return Algo::AnyOf(Compound.Structure, [](const FUIStructureTest& Test)
            {
                return !Test.Selectors ? Test.Kind != EUIStructure::Scope : Algo::AnyOf(*Test.Selectors, [](const FUISelector& Selector)
                {
                    return Algo::AnyOf(Selector.Compounds, [](const FUICompound& Inside) { return LooksAround(Inside) || Inside.Left >= EUICombinator::NextSibling; });
                });
            });
        }

        bool ParsePseudo(FStringView Text, FUICompound& Out)
        {
            const int32 Open = Text.Find('(');
            const FStringView Name = Open < 0 ? Text : Text.Left(Open);
            if (const EUIPseudo Pseudo = FUIStyleSheet::FindPseudo(Name); Pseudo != EUIPseudo::None)
            {
                Out.Pseudo |= uint16(Pseudo);
                return Open < 0;
            }
            for (const FStructureName& Structure : kStructureNames)
            {
                if (Structure.Name != Name)
                {
                    continue;
                }
                if (Structure.bArgument != (Open >= 0) || (Open >= 0 && Text.Last() != ')'))
                {
                    return false;
                }
                FUIStructureTest& Test = Out.Structure.AddDefaultedGetRef();
                Test.Kind = Structure.Kind;
                Test.B = 1;
                if (Open >= 0)
                {
                    const FStringView Argument = Text.Mid(Open + 1, Text.Len() - Open - 2).TrimStartAndEnd();
                    if (Structure.Kind >= EUIStructure::Not)
                    {
                        Test.Selectors = MakeShared<TVector<FUISelector>>();
                        return FUIStyleSheet::ParseSelectors(Argument, *Test.Selectors);
                    }
                    ParseNth(Argument, Test);
                }
                return true;
            }
            return false;
        }

        bool ParseAttributeTest(FStringView Text, FUIAttributeTest& Out)
        {
            const int32 Operator = Text.FindFirstOf("=~|^$*");
            if (Operator < 0)
            {
                Out.Name = FName(Text.TrimStartAndEnd());
                return !Text.IsEmpty();
            }
            Out.Name = FName(Text.Left(Operator).TrimStartAndEnd());
            switch (Text[Operator])
            {
            case '=': Out.Match = EUIAttributeMatch::Equals; break;
            case '~': Out.Match = EUIAttributeMatch::Word; break;
            case '|': Out.Match = EUIAttributeMatch::Dash; break;
            case '^': Out.Match = EUIAttributeMatch::StartsWith; break;
            case '$': Out.Match = EUIAttributeMatch::EndsWith; break;
            case '*': Out.Match = EUIAttributeMatch::Contains; break;
            }
            FStringView Value = Text.RightChop(Operator + (Text[Operator] == '=' ? 1 : 2)).TrimStartAndEnd();
            if (Value.Len() >= 2 && (Value[0] == '"' || Value[0] == '\'') && Value.Last() == Value[0])
            {
                Value = Value.Mid(1, Value.Len() - 2);
            }
            Out.Value = FString(Value);
            return true;
        }

        bool ParseSelector(FStringView Text, FUISelector& Out)
        {
            TVector<FUICompound> LeftToRight;
            EUICombinator Combinator = EUICombinator::Descendant;
            int32 At = 0;
            while (At < Text.Len())
            {
                for (; At < Text.Len(); ++At)
                {
                    const char C = Text[At];
                    if (C == '>')
                    {
                        Combinator = EUICombinator::Child;
                    }
                    else if (C == '+')
                    {
                        Combinator = EUICombinator::NextSibling;
                    }
                    else if (C == '~')
                    {
                        Combinator = EUICombinator::SubsequentSibling;
                    }
                    else if (!kBlanks.Contains(C))
                    {
                        break;
                    }
                }
                if (At == Text.Len())
                {
                    break;
                }

                FUICompound& Compound = LeftToRight.AddDefaultedGetRef();
                Compound.Left = Combinator;
                Combinator = EUICombinator::Descendant;
                while (At < Text.Len() && !FStringView(" \t\r\n>+~").Contains(Text[At]))
                {
                    const char Kind = Text[At];
                    if (Kind == '[')
                    {
                        const int32 Close = Text.Find(']', At);
                        if (Close < 0 || !ParseAttributeTest(Text.Mid(At + 1, Close - At - 1), Compound.Attributes.AddDefaultedGetRef()))
                        {
                            return false;
                        }
                        At = Close + 1;
                        continue;
                    }
                    const bool bPrefixed = Kind == '#' || Kind == '.' || Kind == ':';
                    const int32 Start = At + (bPrefixed ? 1 : 0);
                    int32 Depth = 0;
                    for (At = Start; At < Text.Len() && (Depth > 0 || !FStringView("#.:[ \t\r\n>+~").Contains(Text[At]));)
                    {
                        Depth += Text[At] == '(' ? 1 : Text[At] == ')' ? -1 : 0;
                        At += Text[At] == '\\' ? UIStyle::EscapeLength(Text.Mid(At)) : 1;
                    }
                    const FStringView Token = Text.Mid(Start, At - Start);
                    if (Token.IsEmpty())
                    {
                        return false;
                    }
                    switch (Kind)
                    {
                    case '#': Compound.Id = UIStyle::UnescapeName(Token); break;
                    case '.': Compound.Classes.Add(UIStyle::UnescapeName(Token)); break;
                    case ':':
                        if (!ParsePseudo(Token, Compound))
                        {
                            return false;
                        }
                        break;
                    default:
                        if (Token != "*")
                        {
                            Compound.Tag = UIStyle::UnescapeName(Token);
                        }
                        break;
                    }
                }
            }
            if (LeftToRight.IsEmpty())
            {
                return false;
            }

            for (int32 Index = LeftToRight.Num() - 1; Index >= 0; --Index)
            {
                const FUICompound& Compound = Out.Compounds.AddGetRef(std::move(LeftToRight[Index]));
                Out.Specificity += SpecificityOf(Compound);
                if (Out.Compounds.Num() < 2)
                {
                    continue;
                }
                const EUICombinator Relation = Out.Compounds[Out.Compounds.Num() - 2].Left;
                if (Relation == EUICombinator::Descendant || Relation == EUICombinator::Child)
                {
                    Out.AncestorBloom |= Compound.Tag.IsNone() ? 0 : UIStyle::BloomBit(Compound.Tag);
                    Out.AncestorBloom |= Compound.Id.IsNone() ? 0 : UIStyle::BloomBit(Compound.Id);
                    for (FName Class : Compound.Classes)
                    {
                        Out.AncestorBloom |= UIStyle::BloomBit(Class);
                    }
                }
            }
            return true;
        }

        bool TestAttribute(const FUIElement& Element, const FUIAttributeTest& Test)
        {
            const FString* Found = Element.FindAttribute(Test.Name);
            if (!Found)
            {
                return false;
            }
            const FStringView Value = Found->View();
            const FStringView Wanted = Test.Value.View();
            switch (Test.Match)
            {
            case EUIAttributeMatch::Exists:     return true;
            case EUIAttributeMatch::Equals:     return Value == Wanted;
            case EUIAttributeMatch::Dash:       return Value == Wanted || (Value.StartsWith(Wanted) && Value.Len() > Wanted.Len() && Value[Wanted.Len()] == '-');
            case EUIAttributeMatch::StartsWith: return !Wanted.IsEmpty() && Value.StartsWith(Wanted);
            case EUIAttributeMatch::EndsWith:   return !Wanted.IsEmpty() && Value.EndsWith(Wanted);
            case EUIAttributeMatch::Contains:   return !Wanted.IsEmpty() && Value.Contains(Wanted);
            case EUIAttributeMatch::Word:
            {
                bool bFound = false;
                StringUtils::ForEachPart(Value, ' ', [&](FStringView Part) { bFound |= Part == Wanted; return !bFound; });
                return bFound;
            }
            }
            return false;
        }

        // How many matching siblings come before or after, where text never counts.
        int32 CountSiblings(const FUIElement& Element, bool bAfter, bool bSameTag)
        {
            int32 Count = 0;
            for (const FUIElement* Sibling = bAfter ? Element.NextElement() : Element.PreviousElement(); Sibling; Sibling = bAfter ? Sibling->NextElement() : Sibling->PreviousElement())
            {
                Count += Sibling->StandsFor >= 0 ? Sibling->StandsFor : !bSameTag || Sibling->Tag == Element.Tag ? 1 : 0;
            }
            return Count;
        }

        bool IsNth(int32 Position, int32 A, int32 B)
        {
            const int32 Rest = Position - B;
            return A == 0 ? Rest == 0 : Rest % A == 0 && Rest / A >= 0;
        }

        bool TestStructure(const FUIElement& Element, const FUIStructureTest& Test, const FUIElement* Scope)
        {
            switch (Test.Kind)
            {
            case EUIStructure::NthChild:      return IsNth(CountSiblings(Element, false, false) + 1, Test.A, Test.B);
            case EUIStructure::NthLastChild:  return IsNth(CountSiblings(Element, true, false) + 1, Test.A, Test.B);
            case EUIStructure::NthOfType:     return IsNth(CountSiblings(Element, false, true) + 1, Test.A, Test.B);
            case EUIStructure::NthLastOfType: return IsNth(CountSiblings(Element, true, true) + 1, Test.A, Test.B);
            case EUIStructure::OnlyChild:     return !Element.PreviousElement() && !Element.NextElement();
            case EUIStructure::OnlyOfType:    return CountSiblings(Element, false, true) + CountSiblings(Element, true, true) == 0;
            case EUIStructure::Empty:         return !Element.FirstChild || Element.FirstChild->bInternal;
            case EUIStructure::Scope:         return &Element == Scope;
            case EUIStructure::Root:          return !Element.Parent;
            case EUIStructure::Not:
            case EUIStructure::Is:
            case EUIStructure::Where:
                return Algo::AnyOf(*Test.Selectors, [&](const FUISelector& Selector) { return Selector.Matches(Element, Scope); }) != (Test.Kind == EUIStructure::Not);
            }
            return false;
        }

        bool TestCompound(const FUIElement& Element, const FUICompound& Compound, const FUIElement* Scope)
        {
            if ((!Compound.Tag.IsNone() && Compound.Tag != Element.Tag) || (!Compound.Id.IsNone() && Compound.Id != Element.Id)
                || (Element.Pseudo & Compound.Pseudo) != Compound.Pseudo)
            {
                return false;
            }
            return Algo::AllOf(Compound.Classes, [&](FName Class) { return Element.HasClass(Class); })
                && Algo::AllOf(Compound.Attributes, [&](const FUIAttributeTest& Test) { return TestAttribute(Element, Test); })
                && Algo::AllOf(Compound.Structure, [&](const FUIStructureTest& Test) { return TestStructure(Element, Test, Scope); });
        }

        bool TestFrom(const FUIElement* Element, TSpan<const FUICompound> Compounds, const FUIElement* Scope)
        {
            if (!TestCompound(*Element, Compounds[0], Scope))
            {
                return false;
            }
            if (Compounds.Num() == 1)
            {
                return true;
            }
            const EUICombinator Relation = Compounds[0].Left;
            const bool bSibling = Relation == EUICombinator::NextSibling || Relation == EUICombinator::SubsequentSibling;
            const bool bOnce = Relation == EUICombinator::NextSibling || Relation == EUICombinator::Child;
            const TSpan<const FUICompound> Rest(Compounds.GetData() + 1, Compounds.Num() - 1);
            for (Element = bSibling ? Element->PreviousElement() : Element->Parent; Element; Element = bSibling ? Element->PreviousElement() : Element->Parent)
            {
                if (TestFrom(Element, Rest, Scope))
                {
                    return true;
                }
                if (bOnce)
                {
                    break;
                }
            }
            return false;
        }

        // Reads a sheet from front to back, leaving broken rules out and going on after them.
        class FSheetReader
        {
        public:

            FSheetReader(FStringView InText, FName InPath, int32 InFirstLine, FUIStyleSheet& InSheet, TVector<FUIDiagnostic>& InOut)
                : Path(InPath), FirstLine(InFirstLine), Sheet(InSheet), Out(InOut)
            {
                Source.Reserve(InText.Len());
                for (int32 Index = 0; Index < InText.Len(); ++Index)
                {
                    if (InText[Index] == '/' && Index + 1 < InText.Len() && InText[Index + 1] == '*')
                    {
                        const int32 Close = InText.Find("*/", Index + 2);
                        const int32 End = Close < 0 ? InText.Len() : Close + 2;
                        // Line breaks inside a comment stay, so that messages keep the right line.
                        for (; Index < End; ++Index)
                        {
                            if (InText[Index] == '\n')
                            {
                                Source.AppendChar('\n');
                            }
                        }
                        --Index;
                        continue;
                    }
                    Source.AppendChar(InText[Index]);
                }
                Text = Source.View();
            }

            void ReadSheet()
            {
                int16 Media = -1;
                while (At < Text.Len())
                {
                    const int32 Start = At;
                    const int32 Token = Text.FindFirstOf("{}@", At);
                    if (Token < 0)
                    {
                        return;
                    }
                    At = Token + 1;
                    const FStringView Before = Text.Mid(Start, Token - Start).TrimStartAndEnd();
                    if (Text[Token] == '{')
                    {
                        ReadRule(Before, Media);
                    }
                    else if (Text[Token] == '@')
                    {
                        const int32 Open = Text.Find('{', At);
                        if (Open < 0)
                        {
                            Warn("Unfinished at-rule");
                            return;
                        }
                        const FStringView Head = Text.Mid(At, Open - At).TrimStartAndEnd();
                        At = Open + 1;
                        const int32 Blank = Head.FindFirstOf(kBlanks);
                        const FStringView Keyword = Blank < 0 ? Head : Head.Left(Blank);
                        const FStringView Name = Blank < 0 ? FStringView() : Head.RightChop(Blank).TrimStartAndEnd();
                        if (Keyword == "media")
                        {
                            FUIMediaRule& Rule = Sheet.Media.AddDefaultedGetRef();
                            Rule.Outer = Media;
                            Media = int16(Sheet.Media.Num() - 1);
                            ReadMedia(Name, Rule);
                        }
                        else if (Keyword == "keyframes")
                        {
                            ReadKeyframes(Name, Media);
                        }
                        else if (Keyword == "spritesheet")
                        {
                            ReadSprites(Name);
                        }
                        else if (Keyword == "decorator")
                        {
                            ReadDecorator(Name);
                        }
                        else if (Keyword == "font-face")
                        {
                            ReadFontFace();
                        }
                        else
                        {
                            Warn(Format("Invalid at-rule identifier '{}' found in stylesheet", Keyword));
                            ReadBlock([](FStringView, FStringView) { return true; });
                        }
                    }
                    else if (Media >= 0)
                    {
                        Media = Sheet.Media[Media].Outer;
                    }
                    else
                    {
                        Warn("Invalid character '}' found while parsing stylesheet");
                    }
                }
            }

            void ReadDeclarations(TVector<FUIPropertyDecl>& Decls)
            {
                ReadBlock([&](FStringView Name, FStringView Value) { return UIStyle::ParseDeclaration(Name, Value, Decls, Path); });
            }

        private:

            void Warn(FStringView Message)
            {
                Out.Add({ .Message = Format("{} at {}:{}", Message, Path, LineAt(At)), .Path = Path, .Line = LineAt(At) });
            }

            // Counts on from the last answer, since questions mostly come in the order of the text.
            int32 LineAt(int32 Offset)
            {
                if (Offset < CountedTo)
                {
                    CountedTo = 0;
                    CountedLines = 0;
                }
                CountedLines += int32(Algo::Count(Text.Mid(CountedTo, Offset - CountedTo), '\n'));
                CountedTo = Offset;
                return FirstLine + CountedLines;
            }

            // Hands every declaration up to the closing bracket to Take, which returns whether it made sense.
            template<typename F>
            void ReadBlock(F&& Take)
            {
                while (At < Text.Len())
                {
                    const int32 Start = At;
                    int32 Colon = -1;
                    char Quote = 0;
                    for (; At < Text.Len(); ++At)
                    {
                        const char C = Text[At];
                        if (Quote)
                        {
                            Quote = C == Quote ? 0 : Quote;
                            continue;
                        }
                        if (C == ';' || C == '}')
                        {
                            break;
                        }
                        Quote = Colon >= 0 && C == '"' ? C : char(0);
                        Colon = Colon < 0 && C == ':' ? At : Colon;
                    }
                    const bool bLast = At >= Text.Len() || Text[At] == '}';
                    const FStringView Whole = Text.Mid(Start, At - Start).TrimStartAndEnd();
                    if (Colon >= 0)
                    {
                        FStringView Name = Text.Mid(Start, Colon - Start).TrimStartAndEnd();
                        Name = Name.StartsWith(kVendorPrefix) ? Name.RightChop(kVendorPrefix.Len()) : Name;
                        const FStringView Value = Text.Mid(Colon + 1, At - Colon - 1).TrimStartAndEnd();
                        if (!Take(Name, Value))
                        {
                            Warn(Format("Syntax error parsing property declaration '{}: {};'", Name, Value));
                        }
                    }
                    else if (!Whole.IsEmpty())
                    {
                        Warn(Format("Found name with no value while parsing property declaration '{}'", Whole));
                    }
                    ++At;
                    if (bLast)
                    {
                        return;
                    }
                }
            }

            void ReadRule(FStringView Selectors, int16 Media)
            {
                const int32 Block = Sheet.Blocks.Num();
                ReadDeclarations(Sheet.Blocks.AddDefaultedGetRef());
                TVector<FStringView> Parts;
                UIStyle::SplitTopLevel(Selectors, ',', Parts);
                for (FStringView Part : Parts)
                {
                    FUIStyleRule Rule;
                    Rule.Block = Block;
                    Rule.Order = Block;
                    Rule.Media = Media;
                    Rule.Line = LineAt(int32(Part.GetData() - Text.GetData()));
                    Rule.Written = FString(Part);
                    if (ParseSelector(Part, Rule.Selector))
                    {
                        Sheet.Rules.Add(std::move(Rule));
                    }
                    else
                    {
                        Warn(Format("Invalid selector '{}' encountered while parsing stylesheet", Part));
                    }
                }
            }

            void ReadMedia(FStringView Conditions, FUIMediaRule& Rule)
            {
                TVector<FStringView> Queries;
                UIStyle::SplitTopLevel(Conditions, ',', Queries);
                for (FStringView Query : Queries)
                {
                    for (int32 Or = Query.Find(") or "); Or >= 0; Or = Query.Find(") or "))
                    {
                        ReadMediaQuery(Query.Left(Or + 1), Rule.Queries.AddDefaultedGetRef());
                        Query = Query.RightChop(Or + 5);
                    }
                    ReadMediaQuery(Query, Rule.Queries.AddDefaultedGetRef());
                }
            }

            void ReadMediaQuery(FStringView Conditions, FUIMediaQuery& Rule)
            {
                Conditions = Conditions.TrimStartAndEnd();
                if (Conditions.StartsWith("not"))
                {
                    Rule.bNot = true;
                    Conditions = Conditions.RightChop(3);
                }
                for (int32 Open = Conditions.Find('('); Open >= 0; Open = Conditions.Find('('))
                {
                    const int32 Close = Conditions.Find(')', Open);
                    const int32 Colon = Conditions.Find(':', Open);
                    if (Close < 0 || Colon < 0 || Colon > Close)
                    {
                        Warn("Malformed @media query list");
                        return;
                    }
                    FStringView Name = Conditions.Mid(Open + 1, Colon - Open - 1).TrimStartAndEnd();
                    const FStringView Value = Conditions.Mid(Colon + 1, Close - Colon - 1).TrimStartAndEnd();
                    Conditions = Conditions.RightChop(Close + 1);

                    FUIMediaTest Test;
                    Test.Bound = Name.StartsWith("min-") ? int8(-1) : Name.StartsWith("max-") ? int8(1) : int8(0);
                    Name = Test.Bound != 0 ? Name.RightChop(4) : Name;
                    bool bValid = true;
                    if (Name == "width" || Name == "height")
                    {
                        Test.Feature = Name == "width" ? EUIMediaFeature::Width : EUIMediaFeature::Height;
                        bValid = UIStyle::ParseNumeric(Value, Test.Value);
                    }
                    else if (Name == "aspect-ratio")
                    {
                        Test.Feature = EUIMediaFeature::AspectRatio;
                        const int32 Slash = Value.Find('/');
                        bValid = Slash > 0 && UIStyle::ParseNumeric(Value.Left(Slash), Test.Value) && UIStyle::ParseFloat(Value.RightChop(Slash + 1), Test.Denominator) > 0;
                    }
                    else if (Name == "resolution")
                    {
                        Test.Feature = EUIMediaFeature::Resolution;
                        bValid = UIStyle::ParseNumeric(Value, Test.Value);
                    }
                    else if (Name == "orientation")
                    {
                        Test.Feature = EUIMediaFeature::Portrait;
                        Test.Value.Number = Value == "portrait" ? 1.0f : 0.0f;
                    }
                    else if (Name == "theme")
                    {
                        Test.Feature = EUIMediaFeature::Theme;
                        Test.Theme = FName(Value);
                        Test.Value.Number = 1.0f;
                    }
                    else
                    {
                        bValid = false;
                    }
                    if (bValid)
                    {
                        Rule.Tests.Add(Test);
                    }
                    else
                    {
                        Warn(Format("Syntax error parsing media-query property declaration '{}: {};'", Name, Value));
                    }
                }
            }

            void ReadKeyframes(FStringView Name, int16 Media)
            {
                FUIKeyframes& Keyframes = Sheet.Keyframes.AddDefaultedGetRef();
                Keyframes.Name = FName(Name);
                Keyframes.Media = Media;
                while (At < Text.Len())
                {
                    const int32 Start = At;
                    const int32 Token = Text.FindFirstOf("{}", At);
                    if (Token < 0)
                    {
                        At = Text.Len();
                        break;
                    }
                    At = Token + 1;
                    if (Text[Token] == '}')
                    {
                        break;
                    }
                    const FStringView Selectors = Text.Mid(Start, Token - Start);
                    TVector<FUIPropertyDecl> Decls;
                    ReadDeclarations(Decls);
                    if (Decls.IsEmpty())
                    {
                        continue;
                    }
                    TVector<FStringView> Parts;
                    UIStyle::SplitTopLevel(Selectors, ',', Parts);
                    for (FStringView Part : Parts)
                    {
                        FUINumeric Percent;
                        const bool bFrom = EqualsIgnoreCase(Part, "from");
                        const bool bTo = EqualsIgnoreCase(Part, "to");
                        if (!bFrom && !bTo && (!UIStyle::ParseNumeric(Part, Percent) || Percent.Unit != EUIUnit::Percent || Percent.Number < 0.0f || Percent.Number > 100.0f))
                        {
                            Warn(Format("Invalid keyframes rule(s) '{}'", Part));
                            continue;
                        }
                        const float Time = bFrom ? 0.0f : bTo ? 1.0f : Percent.Number * 0.01f;
                        const int32 Existing = Keyframes.Frames.IndexOfByPredicate([&](const FUIKeyframe& Frame) { return Math::Abs(Frame.At - Time) < 0.0001f; });
                        FUIKeyframe& Frame = Existing >= 0 ? Keyframes.Frames[Existing] : Keyframes.Frames.AddDefaultedGetRef();
                        Frame.At = Time;
                        Frame.Decls = Decls;
                    }
                }
                Algo::Sort(Keyframes.Frames, [](const FUIKeyframe& A, const FUIKeyframe& B) { return A.At < B.At; });
                for (const FUIKeyframe& Frame : Keyframes.Frames)
                {
                    for (const FUIPropertyDecl& Decl : Frame.Decls)
                    {
                        Keyframes.Props.AddUnique(Decl.Prop);
                    }
                }
            }

            void ReadSprites(FStringView SheetName)
            {
                FName Image;
                float Resolution = 1.0f;
                const int32 First = Sheet.Sprites.Num();
                ReadBlock([&](FStringView Name, FStringView Value)
                {
                    if (Name == "src")
                    {
                        Image = UIStyle::JoinPath(Path, Value);
                        return true;
                    }
                    if (Name == "resolution")
                    {
                        return UIStyle::ParseFloat(Value, Resolution) > 0;
                    }
                    FUISprite& Sprite = Sheet.Sprites.AddDefaultedGetRef();
                    Sprite.Name = FName(Name);
                    float* const Edges[] = { &Sprite.X, &Sprite.Y, &Sprite.Width, &Sprite.Height };
                    int32 NumEdges = 0;
                    StringUtils::ForEachPart(Value, ' ', [&](FStringView Part)
                    {
                        if (!Part.TrimStartAndEnd().IsEmpty())
                        {
                            NumEdges += NumEdges < 4 && UIStyle::ParseFloat(Part, *Edges[NumEdges]) > 0 ? 1 : 100;
                        }
                        return NumEdges <= 4;
                    });
                    return NumEdges == 4;
                });
                if (Image.IsNone() || Resolution <= 0.0f || Resolution >= 100.0f)
                {
                    Warn(Format("Spritesheet '{}' needs an image source and a resolution between 0 and 100, ignored", SheetName));
                    Sheet.Sprites.SetNum(First);
                    return;
                }
                for (int32 Index = First; Index < Sheet.Sprites.Num(); ++Index)
                {
                    Sheet.Sprites[Index].Image = Image;
                    Sheet.Sprites[Index].Scale = 1.0f / Resolution;
                }
            }

            void ReadDecorator(FStringView Head)
            {
                const int32 Colon = Head.Find(':');
                const FStringView Name = Head.Left(Math::Max(Colon, 0)).TrimStartAndEnd();
                const FStringView Type = Head.RightChop(Colon + 1).TrimStartAndEnd();
                FString Lead;
                FString Stops;
                ReadBlock([&](FStringView Key, FStringView Value)
                {
                    if (Key == "color-stops" || Key == "color-stop-list")
                    {
                        Stops = FString(Value);
                        return true;
                    }
                    Lead.Append(Lead.IsEmpty() ? "" : " ");
                    Lead.Append(Key == "position" ? "at " : Key == "angle" ? "from " : "");
                    Lead.Append(Value);
                    return true;
                });
                // The block spells out what the short form writes in one line, so it is read as that line.
                const FString Line = Format("{}({}{}{})", Type, Lead, Lead.IsEmpty() || Stops.IsEmpty() ? "" : ", ", Stops);
                FUIValue Value;
                if (Colon <= 0 || !UIStyle::ParseValue(EUIProp::Decorator, Line.View(), Value, Path) || !Value.Data)
                {
                    Warn(Format("Invalid decorator '{}', use the syntax '@decorator name : type {{ ... }}'", Head));
                    return;
                }
                FUIDecorator& Decorator = Sheet.Decorators.AddGetRef(static_cast<const FUIDecoratorList&>(*Value.Data).Decorators[0]);
                Decorator.Name = FName(Name);
            }

            void ReadFontFace()
            {
                FUIFontFace Face;
                TVector<FString> Sources;
                ReadBlock([&](FStringView Name, FStringView Value)
                {
                    if (Name == "font-family")
                    {
                        FUIValue Family;
                        const bool bParsed = UIStyle::ParseValue(EUIProp::FontFamily, Value, Family);
                        Face.Family = Family.Text;
                        return bParsed;
                    }
                    if (Name == "src")
                    {
                        TVector<FStringView> Parts;
                        UIStyle::SplitTopLevel(Value, ',', Parts);
                        for (FStringView Part : Parts)
                        {
                            Sources.Add(FString(*UIStyle::JoinPath(Path, Part)));
                        }
                        return true;
                    }
                    if (Name == "font-weight")
                    {
                        float Weight = 0.0f;
                        Face.Weight = Value == "normal" ? uint16(400) : Value == "bold" ? uint16(700) : UIStyle::ParseFloat(Value, Weight) > 0 ? uint16(Weight) : uint16(0);
                        return true;
                    }
                    if (Name == "font-style")
                    {
                        Face.bItalic = Value == "italic";
                        return true;
                    }
                    if (Name == "face-index")
                    {
                        float Index = 0.0f;
                        const bool bParsed = UIStyle::ParseFloat(Value, Index) > 0 && Index >= 0.0f;
                        Face.Index = uint16(Index);
                        return bParsed;
                    }
                    Face.bFallback |= Name == "fallback-face" && Value == "true";
                    return Name == "fallback-face";
                });
                if (Face.Family.IsNone() || Sources.IsEmpty())
                {
                    Warn("@font-face block missing font-family or src");
                    return;
                }
                for (FString& File : Sources)
                {
                    Sheet.FontFaces.AddGetRef(Face).Path = std::move(File);
                }
            }

            FString                 Source;
            FStringView             Text;
            FName                   Path;
            int32                   At = 0;
            int32                   FirstLine = 1;
            int32                   CountedTo = 0;
            int32                   CountedLines = 0;
            FUIStyleSheet&          Sheet;
            TVector<FUIDiagnostic>& Out;
        };
    }

    FName UIStyle::JoinPath(FName File, FStringView Path)
    {
        Path = Path.TrimStartAndEnd();
        if (Path.Len() >= 2 && (Path[0] == '"' || Path[0] == '\'') && Path.Last() == Path[0])
        {
            Path = Path.Mid(1, Path.Len() - 2);
        }
        const int32 Colon = Path.Find(':');
        const int32 Slash = Path.Find('/');
        if (Path.StartsWith("/") || (Colon >= 0 && (Slash < 0 || Colon < Slash)))
        {
            return FName(Path);
        }
        const FStringView FileView(*File);
        FString Joined(FileView.Left(FileView.FindLast('/') + 1));
        Joined.Append(Path);
        return FName(Joined);
    }

    bool FUISelector::Matches(const FUIElement& Element, const FUIElement* Scope) const
    {
        return (Element.Bloom & AncestorBloom) == AncestorBloom && TestFrom(&Element, Compounds, Scope);
    }

    bool FUIMediaRule::Matches(const FUIMedia& Media) const
    {
        const FUIUnits& Units = Media.Units;
        const auto Passes = [&](const FUIMediaTest& Test)
        {
            float Actual = 0.0f;
            float Wanted = Test.Value.Number;
            switch (Test.Feature)
            {
            case EUIMediaFeature::Width:       Actual = Units.ViewWidth; Wanted = Units.Length(Test.Value); break;
            case EUIMediaFeature::Height:      Actual = Units.ViewHeight; Wanted = Units.Length(Test.Value); break;
            case EUIMediaFeature::AspectRatio: Actual = Units.ViewWidth * Test.Denominator; Wanted *= Units.ViewHeight; break;
            case EUIMediaFeature::Resolution:  Actual = Units.DpRatio; break;
            case EUIMediaFeature::Portrait:    Actual = Units.ViewWidth <= Units.ViewHeight ? 1.0f : 0.0f; break;
            case EUIMediaFeature::Theme:       Actual = Algo::Contains(Media.Themes, Test.Theme) ? 1.0f : 0.0f; break;
            }
            return Test.Bound < 0 ? Actual >= Wanted : Test.Bound > 0 ? Actual <= Wanted : Actual == Wanted;
        };
        return Queries.IsEmpty() || Algo::AnyOf(Queries, [&](const FUIMediaQuery& Query) { return Algo::AllOf(Query.Tests, Passes) != Query.bNot; });
    }

    TSharedPtr<const FUIStyleSheet> FUIStyleSheet::Parse(FStringView Text, FName Path, TVector<FUIDiagnostic>& Out, int32 FirstLine)
    {
        auto Sheet = MakeShared<FUIStyleSheet>();
        Sheet->Path = Path;
        FSheetReader(Text, Path, FirstLine, *Sheet, Out).ReadSheet();
        return Sheet;
    }

    void FUIStyleSheet::ParseInline(FStringView Text, FName Path, int32 Line, TVector<FUIPropertyDecl>& OutDecls, TVector<FUIDiagnostic>& Out)
    {
        FUIStyleSheet Unused;
        FSheetReader(Text, Path, Line, Unused, Out).ReadDeclarations(OutDecls);
    }

    EUIPseudo FUIStyleSheet::FindPseudo(FStringView Name)
    {
        const FPseudoName* Found = Algo::FindIf(kPseudoNames, [&](const FPseudoName& Pseudo) { return EqualsIgnoreCase(Pseudo.Name, Name); });
        return Found != std::end(kPseudoNames) ? Found->Pseudo : EUIPseudo::None;
    }

    FStringView FUIStyleSheet::NameOf(EUIPseudo State)
    {
        const FPseudoName* Found = Algo::FindIf(kPseudoNames, [&](const FPseudoName& Pseudo) { return Pseudo.Pseudo == State; });
        return Found != std::end(kPseudoNames) ? FStringView(Found->Name) : FStringView();
    }

    bool FUIStyleSheet::ParseSelectors(FStringView Text, TVector<FUISelector>& Out)
    {
        TVector<FStringView> Parts;
        UIStyle::SplitTopLevel(Text, ',', Parts);
        for (FStringView Part : Parts)
        {
            if (!ParseSelector(Part, Out.AddDefaultedGetRef()))
            {
                Out.Pop();
                return false;
            }
        }
        return !Out.IsEmpty();
    }

    const FUIPropertyDecl* FUIStyleDefinition::Find(EUIProp Prop) const
    {
        const int32 Index = Decls.IndexOfByPredicate([&](const FUIPropertyDecl& Decl) { return Decl.Prop == Prop; });
        return Index >= 0 ? &Decls[Index] : nullptr;
    }

    template<typename T, typename F>
    TSharedPtr<const T> FUIStyleDefinition::FindKept(TVector<TKept<T>>& Kept, const TSharedPtr<const FUIVariables>& For, F&& Make) const
    {
        constexpr int32 kMostKept = 16;
        FScopeLock Guard(KeptLock);
        for (const TKept<T>& Entry : Kept)
        {
            if (Entry.For == For)
            {
                return Entry.Result;
            }
        }
        if (Kept.Num() >= kMostKept)
        {
            Kept.RemoveAt(0);
        }
        return Kept.AddGetRef({ For, Make() }).Result;
    }

    TSharedPtr<const FUIVariables> FUIStyleDefinition::Extend(const TSharedPtr<const FUIVariables>& Parent) const
    {
        return Variables.IsEmpty() ? Parent : FindKept(KeptVariables, Parent, [&] { return FUIVariables::Extend(Parent.Get(), Variables, {}); });
    }

    TSharedPtr<const FUIStyleDefinition> FUIStyleDefinition::With(const TSharedPtr<const FUIVariables>& Set) const
    {
        return FindKept(KeptDefinitions, Set, [&]() -> TSharedPtr<const FUIStyleDefinition>
        {
            auto Result = MakeShared<FUIStyleDefinition>();
            Result->bImportant = bImportant;
            Result->Decls.Reserve(Decls.Num());
            for (const FUIPropertyDecl& Decl : Decls)
            {
                FUIPropertyDecl Read;
                if (Decl.Value.Unit != EUIUnit::Pending)
                {
                    Result->Decls.Add(Decl);
                }
                else if (UIStyle::ReadPending(Decl, Set.Get(), Read))
                {
                    Result->Decls.Add(std::move(Read));
                }
            }
            return Result;
        });
    }

    FUIStyleSet::FUIStyleSet(TSpan<const TSharedPtr<const FUIStyleSheet>> InSheets, const FUIMedia& Media)
        : Sheets(InSheets.GetData(), InSheets.Num())
    {
        GatherMedia(Media, ActiveMedia);

        struct FRanked
        {
            const FUIStyleSheet* Sheet;
            const FUIStyleRule*  Rule;
        };
        TVector<FRanked> Ranked;
        int32 FirstMedia = 0;
        for (const TSharedPtr<const FUIStyleSheet>& Sheet : Sheets)
        {
            const auto IsActive = [&](int16 Rule) { return Rule < 0 || ActiveMedia[FirstMedia + Rule]; };
            for (const FUIStyleRule& Rule : Sheet->Rules)
            {
                if (IsActive(Rule.Media))
                {
                    Ranked.Add({ Sheet.Get(), &Rule });
                }
            }
            for (const FUIKeyframes& Frames : Sheet->Keyframes)
            {
                if (IsActive(Frames.Media))
                {
                    Keyframes[Frames.Name] = &Frames;
                }
            }
            for (const FUISprite& Sprite : Sheet->Sprites)
            {
                Sprites[Sprite.Name] = &Sprite;
            }
            for (const FUIDecorator& Decorator : Sheet->Decorators)
            {
                Decorators[Decorator.Name] = &Decorator;
            }
            FirstMedia += Sheet->Media.Num();
        }
        Algo::StableSort(Ranked, [](const FRanked& A, const FRanked& B) { return A.Rule->Selector.Specificity < B.Rule->Selector.Specificity; });

        Rules.Reserve(Ranked.Num());
        for (const FRanked& Entry : Ranked)
        {
            const uint32 Rank = uint32(Rules.Num());
            const FUISelector& Selector = Entry.Rule->Selector;
            Rules.Add({ Entry.Sheet, Entry.Rule, &Selector, &Entry.Sheet->Blocks[Entry.Rule->Block] });

            const FUICompound& Subject = Selector.Compounds[0];
            TVector<uint32>& Bucket = !Subject.Id.IsNone() ? ById[Subject.Id]
                : !Subject.Classes.IsEmpty() ? ByClass[Subject.Classes[0]]
                : !Subject.Tag.IsNone() ? ByTag[Subject.Tag]
                : Universal;
            Bucket.Add(Rank);

            for (int32 Index = 0; Index < Selector.Compounds.Num(); ++Index)
            {
                const FUICompound& Compound = Selector.Compounds[Index];
                bSiblingRules |= LooksAround(Compound) || (Index + 1 < Selector.Compounds.Num()
                    && (Compound.Left == EUICombinator::NextSibling || Compound.Left == EUICombinator::SubsequentSibling));
                Index == 0 ? GatherInnerReach(Compound) : GatherReach(Compound);
            }
        }
    }

    void FUIStyleSet::GatherInnerReach(const FUICompound& Subject)
    {
        for (const FUIStructureTest& Test : Subject.Structure)
        {
            for (int32 Index = 0; Test.Selectors && Index < Test.Selectors->Num(); ++Index)
            {
                const auto& Compounds = (*Test.Selectors)[Index].Compounds;
                GatherInnerReach(Compounds[0]);
                for (int32 Outer = 1; Outer < Compounds.Num(); ++Outer)
                {
                    GatherReach(Compounds[Outer]);
                }
            }
        }
    }

    void FUIStyleSet::GatherReach(const FUICompound& Compound)
    {
        ReachingPseudo |= Compound.Pseudo;
        if (!Compound.Id.IsNone())
        {
            Reaching.Add(Compound.Id);
        }
        for (FName Class : Compound.Classes)
        {
            Reaching.Add(Class);
        }
        for (const FUIAttributeTest& Test : Compound.Attributes)
        {
            Reaching.Add(Test.Name);
        }
        for (const FUIStructureTest& Test : Compound.Structure)
        {
            for (int32 Index = 0; Test.Selectors && Index < Test.Selectors->Num(); ++Index)
            {
                for (const FUICompound& Inside : (*Test.Selectors)[Index].Compounds)
                {
                    GatherReach(Inside);
                }
            }
        }
    }

    void FUIStyleSet::GatherMedia(const FUIMedia& Media, TVector<bool>& Out) const
    {
        for (const TSharedPtr<const FUIStyleSheet>& Sheet : Sheets)
        {
            const int32 First = Out.Num();
            for (const FUIMediaRule& Rule : Sheet->Media)
            {
                Out.Add((Rule.Outer < 0 || Out[First + Rule.Outer]) && Rule.Matches(Media));
            }
        }
    }

    bool FUIStyleSet::Fits(TSpan<const TSharedPtr<const FUIStyleSheet>> OtherSheets, const FUIMedia& Media) const
    {
        if (!Algo::Equal(Sheets, OtherSheets))
        {
            return false;
        }
        TVector<bool> Active;
        GatherMedia(Media, Active);
        return Active == ActiveMedia;
    }

    TSharedPtr<const FUIStyleDefinition> FUIStyleSet::Match(const FUIElement& Element) const
    {
        TVector<uint32, 32> Matched;
        const auto TestBucket = [&](const TVector<uint32>* Bucket)
        {
            if (!Bucket)
            {
                return;
            }
            for (const uint32 Rank : *Bucket)
            {
                if (Rules[int32(Rank)].Selector->Matches(Element))
                {
                    Matched.Add(Rank);
                }
            }
        };
        TestBucket(&Universal);
        TestBucket(ByTag.Find(Element.Tag));
        if (!Element.Id.IsNone())
        {
            TestBucket(ById.Find(Element.Id));
        }
        for (FName Class : Element.Classes)
        {
            TestBucket(ByClass.Find(Class));
        }
        if (Matched.IsEmpty())
        {
            return nullptr;
        }
        Algo::Sort(Matched);

        const uint64 Key = Containers::HashBytes(Matched.GetData(), size_t(Matched.Num()) * sizeof(uint32));
        const auto FindCached = [&]() -> TSharedPtr<const FUIStyleDefinition>
        {
            if (const TVector<TSharedPtr<const FUIStyleDefinition>>* Bucket = Definitions.Find(Key))
            {
                for (const TSharedPtr<const FUIStyleDefinition>& Definition : *Bucket)
                {
                    if (Algo::Equal(Definition->Rules, Matched))
                    {
                        return Definition;
                    }
                }
            }
            return nullptr;
        };
        {
            FReadScopeLock Lock(DefinitionLock);
            if (TSharedPtr<const FUIStyleDefinition> Found = FindCached())
            {
                return Found;
            }
        }

        auto Definition = MakeShared<FUIStyleDefinition>();
        Definition->Rules.Append(Matched.GetData(), Matched.Num());
        int16 Slots[kUIPropCount];
        Algo::Fill(Slots, int16(-1));
        for (const uint32 Rank : Matched)
        {
            for (const FUIPropertyDecl& Decl : *Rules[int32(Rank)].Decls)
            {
                Definition->bPending |= Decl.Value.Unit == EUIUnit::Pending && !Decl.IsVariable();
                Definition->bImportant |= Decl.bImportant;
                if (Decl.IsVariable())
                {
                    Definition->Variables.Add(Decl);
                    continue;
                }
                int16& Slot = Slots[uint32(Decl.Prop)];
                if (Slot < 0)
                {
                    Slot = int16(Definition->Decls.Num());
                    Definition->Decls.Add(Decl);
                }
                else if (Decl.bImportant || !Definition->Decls[Slot].bImportant)
                {
                    Definition->Decls[Slot] = Decl;
                }
            }
        }
        Algo::StableSort(Definition->Decls, [](const FUIPropertyDecl& A, const FUIPropertyDecl& B) { return UIStyle::ApplyOrder(A.Prop) < UIStyle::ApplyOrder(B.Prop); });

        FWriteScopeLock Lock(DefinitionLock);
        if (TSharedPtr<const FUIStyleDefinition> Found = FindCached())
        {
            return Found;
        }
        Definitions[Key].Add(Definition);
        return Definition;
    }
}
