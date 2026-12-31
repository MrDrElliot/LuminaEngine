#include "RmlEditing.h"

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "RmlBindingAnalysis.h"
#include "UI/Core/UIMarkup.h"

namespace Lumina::RmlEditing
{
    // Named rather than anonymous, so a unity build cannot collide on helper names.
    namespace Tags
    {
        constexpr std::string_view kBlanks = " \t\r\n";

        FStringView View(std::string_view Text)
        {
            return FStringView(Text.data(), IntCastChecked<int32>(Text.size()));
        }

        struct FTag
        {
            TVector<RmlBinding::FRawAttribute> Attributes;
            size_t                             NameEnd = 0;
        };

        TOptional<FTag> Read(std::string_view Text, size_t At)
        {
            if (At >= Text.size() || Text[At] != '<')
            {
                return {};
            }
            FTag Out;
            Out.NameEnd = std::min(Text.find_first_of(" \t\r\n/>", At), Text.size());
            bool bSelfClosing = false;
            RmlBinding::ParseAttributes(Text, Out.NameEnd, Out.Attributes, bSelfClosing);
            return Out;
        }

        const RmlBinding::FRawAttribute* Find(const FTag& Tag, FStringView Name)
        {
            const RmlBinding::FRawAttribute* Found = Algo::FindIf(Tag.Attributes, [&](const RmlBinding::FRawAttribute& Attribute) { return EqualsIgnoreCase(View(Attribute.Name), Name); });
            return Found != Tag.Attributes.end() ? Found : nullptr;
        }

        FSpan SpanOf(std::string_view Text, const RmlBinding::FRawAttribute& Attribute)
        {
            const size_t From = size_t(Attribute.Name.data() - Text.data());
            if (Attribute.ValueOffset == 0)
            {
                return { From, From + Attribute.Name.size() };
            }
            const size_t End = Attribute.ValueOffset + Attribute.Value.size();
            const char Before = Text[Attribute.ValueOffset - 1];
            const bool bQuoted = (Before == '"' || Before == '\'') && End < Text.size() && Text[End] == Before;
            return { From, End + (bQuoted ? 1 : 0) };
        }

        struct FDeclaration
        {
            FStringView Name;
            FStringView Value;
            // The semicolon and the blanks after it included.
            int32       From = 0;
            int32       To = 0;
        };

        // A semicolon inside of quotes or brackets belongs to the value.
        TVector<FDeclaration> ReadStyle(FStringView Style)
        {
            TVector<FDeclaration> Out;
            int32 Start = 0;
            int32 Depth = 0;
            char Quote = 0;
            for (int32 At = 0; At <= Style.Len(); ++At)
            {
                const char Letter = At < Style.Len() ? Style[At] : ';';
                if (Quote != 0 && At < Style.Len())
                {
                    Quote = Letter == Quote ? char(0) : Quote;
                    continue;
                }
                Quote = Letter == '"' || Letter == '\'' ? Letter : char(0);
                Depth += Letter == '(' ? 1 : Letter == ')' ? -1 : 0;
                if (Letter != ';' || (Depth > 0 && At < Style.Len()))
                {
                    continue;
                }
                const FStringView Whole = Style.Mid(Start, At - Start);
                int32 To = Math::Min(At + 1, Style.Len());
                while (To < Style.Len() && kBlanks.contains(Style[To]))
                {
                    ++To;
                }
                if (const int32 Colon = Whole.Find(':'); Colon > 0)
                {
                    Out.Add({ Whole.Left(Colon).TrimStartAndEnd(), Whole.Mid(Colon + 1).TrimStartAndEnd(), Start, To });
                }
                Start = To;
                At = Math::Max(At, To - 1);
            }
            return Out;
        }

        size_t LineStart(std::string_view Text, size_t At)
        {
            const size_t Break = At == 0 ? std::string_view::npos : Text.rfind('\n', At - 1);
            return Break == std::string_view::npos ? 0 : Break + 1;
        }

        bool IsBlank(std::string_view Text)
        {
            return Text.find_first_not_of(kBlanks) == std::string_view::npos;
        }

        bool HasOwnLines(std::string_view Text, FSpan Element)
        {
            const size_t LineEnd = std::min(Text.find('\n', Element.To), Text.size());
            const size_t Start = LineStart(Text, Element.From);
            return IsBlank(Text.substr(Start, Element.From - Start)) && IsBlank(Text.substr(Element.To, LineEnd - Element.To));
        }
    }

    TOptional<FChange> SetAttribute(std::string_view Text, size_t At, FStringView Name, TOptional<FStringView> Value)
    {
        const TOptional<Tags::FTag> Tag = Tags::Read(Text, At);
        if (!Tag)
        {
            return {};
        }
        FString Encoded = Value ? UIMarkup::Encode(*Value) : FString();
        // Quotes keep it from ending the tag, and conditions read better with it.
        Encoded.ReplaceInline("&gt;", ">");
        const FString Written = Value ? Format("{}=\"{}\"", Name, Encoded) : FString();
        if (const RmlBinding::FRawAttribute* Found = Tags::Find(*Tag, Name))
        {
            FSpan Span = Tags::SpanOf(Text, *Found);
            while (!Value && Tags::kBlanks.contains(Text[Span.From - 1]))
            {
                --Span.From;
            }
            const bool bSame = Text.substr(Span.From, Span.To - Span.From) == std::string_view(*Written, Written.Len());
            return bSame ? TOptional<FChange>() : FChange{ Span.From, Span.To, Written };
        }
        if (!Value)
        {
            return {};
        }
        const size_t End = Tag->Attributes.IsEmpty() ? Tag->NameEnd : Tags::SpanOf(Text, Tag->Attributes.Last()).To;
        return FChange{ End, End, Format(" {}", Written) };
    }

    TOptional<FChange> SetStyle(std::string_view Text, size_t At, FStringView Property, TOptional<FStringView> Value)
    {
        const TOptional<Tags::FTag> Tag = Tags::Read(Text, At);
        if (!Tag)
        {
            return {};
        }
        const RmlBinding::FRawAttribute* Found = Tags::Find(*Tag, "style");
        const FString Style = Found ? UIMarkup::Decode(Tags::View(Found->Value)) : FString();
        const TVector<Tags::FDeclaration> Declarations = Tags::ReadStyle(Style.View());
        // The last of several is the one that counts.
        const int32 Index = Declarations.FindLastByPredicate([&](const Tags::FDeclaration& Each) { return EqualsIgnoreCase(Each.Name, Property); });
        if (Index < 0 && !Value)
        {
            return {};
        }
        FString Changed;
        if (Index < 0)
        {
            const FStringView Before = Style.View().TrimStartAndEnd();
            Changed = Format("{}{}{}: {};", Before, Before.IsEmpty() ? "" : Before.EndsWith(";") ? " " : "; ", Property, *Value);
        }
        else
        {
            const Tags::FDeclaration& Old = Declarations[Index];
            const int32 ValueAt = int32(Old.Value.GetData() - *Style);
            Changed = Value ? Format("{}{}{}", Style.View().Left(ValueAt), *Value, Style.View().Mid(ValueAt + Old.Value.Len()))
                : FString(Format("{}{}", Style.View().Left(Old.From), Style.View().Mid(Old.To)).View().TrimStartAndEnd());
        }
        return SetAttribute(Text, At, "style", Changed.IsEmpty() ? TOptional<FStringView>() : Changed.View());
    }

    TOptional<FChange> SetClass(std::string_view Text, size_t At, FStringView Name, bool bOn)
    {
        const TOptional<Tags::FTag> Tag = Tags::Read(Text, At);
        if (!Tag)
        {
            return {};
        }
        FString Classes;
        bool bHad = false;
        if (const RmlBinding::FRawAttribute* Found = Tags::Find(*Tag, "class"))
        {
            StringUtils::ForEachPart(Tags::View(Found->Value), ' ', [&](FStringView Each)
            {
                const FStringView Class = Each.TrimStartAndEnd();
                const bool bIs = EqualsIgnoreCase(Class, Name);
                bHad |= bIs;
                if (!Class.IsEmpty() && (!bIs || bOn))
                {
                    Classes.Append(Format("{}{}", Classes.IsEmpty() ? "" : " ", Class));
                }
                return true;
            });
        }
        if (bHad == bOn)
        {
            return {};
        }
        if (bOn)
        {
            Classes.Append(Format("{}{}", Classes.IsEmpty() ? "" : " ", Name));
        }
        return SetAttribute(Text, At, "class", Classes.IsEmpty() ? TOptional<FStringView>() : Classes.View());
    }

    FChange Duplicate(std::string_view Text, FSpan Element)
    {
        const size_t Start = Tags::LineStart(Text, Element.From);
        const FStringView Indent = Tags::HasOwnLines(Text, Element) ? Tags::View(Text.substr(Start, Element.From - Start)) : FStringView();
        return { Element.To, Element.To, Format("{}{}{}", Tags::HasOwnLines(Text, Element) ? "\n" : "", Indent, Tags::View(Text.substr(Element.From, Element.To - Element.From))) };
    }

    FChange Remove(std::string_view Text, FSpan Element)
    {
        if (!Tags::HasOwnLines(Text, Element))
        {
            return { Element.From, Element.To, FString() };
        }
        const size_t Break = Text.find('\n', Element.To);
        return { Tags::LineStart(Text, Element.From), Break == std::string_view::npos ? Text.size() : Break + 1, FString() };
    }

    FChange Swap(std::string_view Text, FSpan First, FSpan Second)
    {
        const auto Part = [&](size_t From, size_t To) { return Tags::View(Text.substr(From, To - From)); };
        return { First.From, Second.To, Format("{}{}{}", Part(Second.From, Second.To), Part(First.To, Second.From), Part(First.From, First.To)) };
    }

    TOptional<size_t> Follow(std::string_view Before, std::string_view After, size_t Place)
    {
        const size_t Shorter = std::min(Before.size(), After.size());
        size_t Same = 0;
        while (Same < Shorter && Before[Same] == After[Same])
        {
            ++Same;
        }
        if (Place < Same || Before == After)
        {
            return Place;
        }
        size_t SameEnd = 0;
        while (SameEnd < Shorter - Same && Before[Before.size() - 1 - SameEnd] == After[After.size() - 1 - SameEnd])
        {
            ++SameEnd;
        }
        return Place >= Before.size() - SameEnd ? Place + After.size() - Before.size() : TOptional<size_t>();
    }
}
