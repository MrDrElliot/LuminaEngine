#include "UIMarkup.h"

#include "Containers/Algorithm.h"

namespace Lumina
{
    namespace
    {
        constexpr FStringView kMarkupBlanks = " \t\r\n";
        constexpr FStringView kLineAttribute = "line";

        class FMarkupReader
        {
        public:

            FMarkupReader(FStringView InText, FName InPath, TVector<FUIDiagnostic>& InOut) : Text(InText), Path(InPath), Out(InOut) {}

            void Read(TVector<FUIMarkupNode>& Roots)
            {
                TVector<FUIMarkupNode*> Open;
                const auto Siblings = [&]() -> TVector<FUIMarkupNode>& { return Open.IsEmpty() ? Roots : Open.Last()->Children; };
                while (At < Text.Len())
                {
                    ReadText(Siblings());
                    if (At >= Text.Len())
                    {
                        break;
                    }
                    if (Skip("<!--"))
                    {
                        SkipPast("-->");
                    }
                    else if (Skip("<![CDATA["))
                    {
                        const int32 Start = At;
                        SkipPast("]]>");
                        AddText(Siblings(), Text.Mid(Start, Math::Max(At - Start - 3, 0)), true);
                    }
                    else if (Text.RightChop(At).StartsWith("<?") || Text.RightChop(At).StartsWith("<!"))
                    {
                        SkipPast(">");
                    }
                    else if (Skip("</"))
                    {
                        const int32 Start = At;
                        SkipPast(">");
                        FString Name(Text.Mid(Start, At - Start - 1).TrimStartAndEnd());
                        Name.ToLower();
                        if (Open.IsEmpty())
                        {
                            Error(Format("Found unexpected close tag '{}'", Name));
                            continue;
                        }
                        if (Open.Last()->Tag != FName(Name))
                        {
                            Error(Format("Closing tag '{}' mismatched, was expecting '{}'", Name, Open.Last()->Tag));
                        }
                        Open.Last()->To = At;
                        Open.Pop();
                    }
                    else
                    {
                        ++At;
                        FUIMarkupNode& Node = Siblings().AddDefaultedGetRef();
                        Node.From = At - 1;
                        Node.Line = Line();
                        const bool bClosed = ReadTag(Node);
                        if (!bClosed && (Node.Tag == FName("style") || Node.Tag == FName("script")))
                        {
                            ReadRaw(Node);
                        }
                        else if (!bClosed)
                        {
                            Open.Add(&Node);
                        }
                        Node.To = At;
                    }
                }
                for (FUIMarkupNode* Unclosed : Open)
                {
                    Unclosed->To = Text.Len();
                }
                if (!Open.IsEmpty())
                {
                    Error(Format("Tag '{}' is never closed", Open.Last()->Tag));
                }
            }

        private:

            // Only ever asked further on, so everything before the last place is counted once.
            int32 Line()
            {
                LineAt += int32(Algo::Count(Text.Mid(Counted, At - Counted), '\n'));
                Counted = At;
                return LineAt;
            }
            void Error(FStringView Message) { Out.Add({ .bError = true, .Message = Format("{} on {}:{}", Message, Path, Line()), .Path = Path, .Line = Line() }); }

            bool Skip(FStringView Token)
            {
                if (!Text.RightChop(At).StartsWith(Token))
                {
                    return false;
                }
                At += Token.Len();
                return true;
            }

            void SkipPast(FStringView Token)
            {
                const int32 Found = Text.Find(Token, At);
                At = Found < 0 ? Text.Len() : Found + Token.Len();
            }

            void SkipBlanks()
            {
                while (At < Text.Len() && kMarkupBlanks.Contains(Text[At]))
                {
                    ++At;
                }
            }

            void AddText(TVector<FUIMarkupNode>& Siblings, FStringView Raw, bool bLiteral)
            {
                if (Raw.TrimStartAndEnd().IsEmpty())
                {
                    return;
                }
                FUIMarkupNode& Node = Siblings.AddDefaultedGetRef();
                Node.Text = bLiteral ? FString(Raw) : UIMarkup::Decode(Raw);
                Node.bBound = !bLiteral && Raw.Contains("{{");
            }

            // Text runs to the next tag, but a < inside of {{ }} is part of the expression.
            void ReadText(TVector<FUIMarkupNode>& Siblings)
            {
                const int32 Start = At;
                bool bExpression = false;
                bool bString = false;
                for (; At < Text.Len(); ++At)
                {
                    const char C = Text[At];
                    const bool bDoubled = At > Start && Text[At - 1] == C;
                    if (bExpression)
                    {
                        bString ^= C == '\'';
                        bExpression = bString || C != '}' || !bDoubled;
                    }
                    else if (C == '{' && bDoubled)
                    {
                        bExpression = true;
                    }
                    else if (C == '<')
                    {
                        break;
                    }
                }
                if (bExpression)
                {
                    Error("Closing double curly brackets not found");
                }
                AddText(Siblings, Text.Mid(Start, At - Start), false);
            }

            FStringView ReadWord(FStringView Terminators)
            {
                const int32 Start = At;
                while (At < Text.Len() && !kMarkupBlanks.Contains(Text[At]) && !Terminators.Contains(Text[At]))
                {
                    ++At;
                }
                return Text.Mid(Start, At - Start);
            }

            // Returns whether the tag closes itself.
            bool ReadTag(FUIMarkupNode& Node)
            {
                FString Name(ReadWord("/>"));
                Name.ToLower();
                Node.Tag = FName(Name);
                while (true)
                {
                    SkipBlanks();
                    if (At >= Text.Len())
                    {
                        Error(Format("Tag '{}' is cut off", Name));
                        return true;
                    }
                    if (Skip(">"))
                    {
                        return false;
                    }
                    if (Skip("/"))
                    {
                        SkipBlanks();
                        Skip(">");
                        return true;
                    }
                    const FStringView Key = ReadWord("=/>");
                    FStringView Value;
                    SkipBlanks();
                    if (Skip("="))
                    {
                        SkipBlanks();
                        const char Quote = At < Text.Len() ? Text[At] : char(0);
                        if (Quote == '"' || Quote == '\'')
                        {
                            const int32 Start = ++At;
                            const int32 Close = Text.Find(Quote, At);
                            At = Close < 0 ? Text.Len() : Close + 1;
                            Value = Text.Mid(Start, (Close < 0 ? Text.Len() : Close) - Start);
                        }
                        else
                        {
                            Value = ReadWord("/>");
                        }
                    }
                    if (Key.IsEmpty())
                    {
                        ++At;
                        continue;
                    }
                    const FName KeyName(Key);
                    const int32 Existing = Node.Attributes.IndexOfByPredicate([&](const FUIAttribute& Attribute) { return Attribute.Name == KeyName; });
                    FUIAttribute& Attribute = Existing >= 0 ? Node.Attributes[Existing] : Node.Attributes.AddDefaultedGetRef();
                    Attribute.Name = KeyName;
                    Attribute.Value = UIMarkup::Decode(Value);
                    Node.bBound |= Key.StartsWith("data-") || Key.StartsWith("on");
                }
            }

            void ReadRaw(FUIMarkupNode& Node)
            {
                const FString Close = Format("</{}", Node.Tag);
                FUIMarkupNode& Content = Node.Children.AddDefaultedGetRef();
                const int32 Start = At;
                const int32 End = Text.Find(Close.View(), At);
                Content.Text = FString(Text.Mid(Start, (End < 0 ? Text.Len() : End) - Start));
                // Where the block started, which style messages count their lines from.
                Node.Attributes.Add({ FName(kLineAttribute), Format("{}", Line()) });
                At = End < 0 ? Text.Len() : End;
                SkipPast(">");
            }

            FStringView             Text;
            FName                   Path;
            int32                   At = 0;
            int32                   Counted = 0;
            int32                   LineAt = 1;
            TVector<FUIDiagnostic>& Out;
        };

        FUIMarkupNode* FindNode(TVector<FUIMarkupNode>& Nodes, FName Tag)
        {
            const int32 Index = Nodes.IndexOfByPredicate([&](const FUIMarkupNode& Node) { return Node.Tag == Tag; });
            return Index >= 0 ? &Nodes[Index] : nullptr;
        }

        void ReadHead(const FUIMarkupNode& Head, FUIMarkup& Out, TVector<FUIDiagnostic>& Problems)
        {
            for (const FUIMarkupNode& Node : Head.Children)
            {
                if (Node.Tag == FName("title"))
                {
                    Out.Title = Node.Children.IsEmpty() ? FString() : Node.Children[0].Text;
                }
                else if (Node.Tag == FName("style"))
                {
                    float Line = 1.0f;
                    std::ignore = UIStyle::ParseFloat(Node.FindAttribute(FName(kLineAttribute))->View(), Line);
                    Out.Styles.Add({ Out.Path, FUIStyleSheet::Parse(Node.Children[0].Text, Out.Path, Problems, int32(Line)) });
                }
                else if (Node.Tag == FName("link"))
                {
                    const FString* Type = Node.FindAttribute(FName("type"));
                    const FString* Target = Node.FindAttribute(FName("href"));
                    if (!Type || !Target)
                    {
                        Problems.Add({ true, Format("Link tag requires type and href attributes in {}", Out.Path) });
                        continue;
                    }
                    const FName Joined = UIStyle::JoinPath(Out.Path, Target->View());
                    if (EqualsIgnoreCase(Type->View(), "text/rcss") || EqualsIgnoreCase(Type->View(), "text/css"))
                    {
                        Out.Styles.AddDefaultedGetRef().Path = Joined;
                    }
                    else if (EqualsIgnoreCase(Type->View(), "text/template"))
                    {
                        Out.Templates.Add(Joined);
                    }
                    else
                    {
                        Problems.Add({ true, Format("Invalid link type '{}' in {}", *Type, Out.Path) });
                    }
                }
            }
        }
    }

    const FString* FUIMarkupNode::FindAttribute(FName Name) const
    {
        const int32 Index = Attributes.IndexOfByPredicate([&](const FUIAttribute& Attribute) { return Attribute.Name == Name; });
        return Index >= 0 ? &Attributes[Index].Value : nullptr;
    }

    TSharedPtr<const FUIMarkup> FUIMarkup::Parse(FStringView Text, FName Path, TVector<FUIDiagnostic>& Out)
    {
        auto Markup = MakeShared<FUIMarkup>();
        Markup->Path = Path;
        TVector<FUIMarkupNode> Roots;
        FMarkupReader(Text, Path, Out).Read(Roots);

        FUIMarkupNode* Template = FindNode(Roots, FName("template"));
        FUIMarkupNode* Root = Template ? Template : FindNode(Roots, FName("rml"));
        TVector<FUIMarkupNode>& Top = Root ? Root->Children : Roots;
        if (Template)
        {
            const FString* Name = Template->FindAttribute(FName("name"));
            const FString* Content = Template->FindAttribute(FName("content"));
            Markup->TemplateName = Name ? FName(*Name) : FName();
            Markup->TemplateContent = Content ? FName(*Content) : FName();
        }
        if (const FUIMarkupNode* Head = FindNode(Top, FName("head")))
        {
            ReadHead(*Head, *Markup, Out);
        }
        if (FUIMarkupNode* Body = FindNode(Top, FName("body")))
        {
            Markup->Body = std::move(*Body);
        }
        else
        {
            Out.Add({ true, Format("No body tag found in {}", Path) });
            Markup->Body.Tag = FName("body");
        }
        return Markup;
    }

    TSharedPtr<const FUIMarkup> FUIMarkup::ParseFragment(FStringView Text, FName Path, TVector<FUIDiagnostic>& Out)
    {
        auto Markup = MakeShared<FUIMarkup>();
        Markup->Path = Path;
        Markup->bFragment = true;
        FMarkupReader(Text, Path, Out).Read(Markup->Body.Children);
        return Markup;
    }

    FString UIMarkup::LowerName(FName Name)
    {
        FString Lower(*Name);
        Lower.ToLower();
        return Lower;
    }

    void UIMarkup::AppendCodepoint(FString& Out, uint32 Codepoint)
    {
        if (Codepoint < 0x80)
        {
            Out.AppendChar(char(Codepoint));
        }
        else if (Codepoint < 0x800)
        {
            Out.AppendChar(char(0xC0 | Codepoint >> 6));
            Out.AppendChar(char(0x80 | (Codepoint & 0x3F)));
        }
        else if (Codepoint < 0x10000)
        {
            Out.AppendChar(char(0xE0 | Codepoint >> 12));
            Out.AppendChar(char(0x80 | (Codepoint >> 6 & 0x3F)));
            Out.AppendChar(char(0x80 | (Codepoint & 0x3F)));
        }
        else
        {
            Out.AppendChar(char(0xF0 | Codepoint >> 18));
            Out.AppendChar(char(0x80 | (Codepoint >> 12 & 0x3F)));
            Out.AppendChar(char(0x80 | (Codepoint >> 6 & 0x3F)));
            Out.AppendChar(char(0x80 | (Codepoint & 0x3F)));
        }
    }

    FString UIMarkup::Decode(FStringView Text)
    {
        FString Result;
        Result.Reserve(Text.Len());
        while (!Text.IsEmpty())
        {
            const int32 Ampersand = Text.Find('&');
            Result.Append(Ampersand < 0 ? Text : Text.Left(Ampersand));
            if (Ampersand < 0)
            {
                break;
            }
            Text = Text.RightChop(Ampersand);
            const int32 End = Text.Find(';');
            constexpr int32 kLongestEntity = 10;
            const FStringView Name = End > 1 && End < kLongestEntity ? Text.Mid(1, End - 1) : FStringView();
            uint32 Codepoint = 0;
            if (Name == "lt")        { Codepoint = '<'; }
            else if (Name == "gt")   { Codepoint = '>'; }
            else if (Name == "amp")  { Codepoint = '&'; }
            else if (Name == "quot") { Codepoint = '"'; }
            else if (Name == "apos") { Codepoint = '\''; }
            else if (Name == "nbsp") { Codepoint = 0xA0; }
            else if (Name.StartsWith("#"))
            {
                const bool bHex = Name.Len() > 1 && (Name[1] == 'x' || Name[1] == 'X');
                for (const char C : Name.RightChop(bHex ? 2 : 1))
                {
                    const char Lower = Containers::FoldAscii(C);
                    const bool bLetter = bHex && Lower >= 'a' && Lower <= 'f';
                    if (!bLetter && (C < '0' || C > '9'))
                    {
                        Codepoint = 0;
                        break;
                    }
                    Codepoint = Codepoint * (bHex ? 16 : 10) + uint32(bLetter ? Lower - 'a' + 10 : C - '0');
                }
            }
            if (Codepoint == 0 || Codepoint > 0x10FFFF)
            {
                Result.AppendChar('&');
                Text = Text.RightChop(1);
                continue;
            }
            AppendCodepoint(Result, Codepoint);
            Text = Text.RightChop(End + 1);
        }
        return Result;
    }

    FString UIMarkup::Encode(FStringView Text)
    {
        FString Result;
        Result.Reserve(Text.Len());
        for (const char C : Text)
        {
            switch (C)
            {
            case '<': Result.Append("&lt;"); break;
            case '>': Result.Append("&gt;"); break;
            case '&': Result.Append("&amp;"); break;
            case '"': Result.Append("&quot;"); break;
            default:  Result.AppendChar(C); break;
            }
        }
        return Result;
    }
}
