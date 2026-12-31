#include "UIElement.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIControl.h"
#include "UI/Core/UIAnimation.h"
#include "UI/Core/UILayout.h"
#include "UI/Core/UIPaint.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    FUIElement::FUIElement(FUIContext& InContext, FName InTag) : Tag(InTag), Context(InContext) {}

    FUIElement::~FUIElement()
    {
        for (FUIElement* Child = FirstChild; Child;)
        {
            FUIElement* Following = Child->Next;
            Memory::Delete(Child);
            Child = Following;
        }
    }

    const FString* FUIElement::FindAttribute(FName Name) const
    {
        const int32 Index = Attributes.IndexOfByPredicate([&](const FUIAttribute& Entry) { return Entry.Name == Name; });
        return Index >= 0 ? &Attributes[Index].Value : nullptr;
    }

    FStringView FUIElement::Attribute(FName Name, FStringView Default) const
    {
        const FString* Value = FindAttribute(Name);
        return Value ? Value->View() : Default;
    }

    float FUIElement::NumberAttribute(FName Name, float Default) const
    {
        float Number = Default;
        const FString* Value = FindAttribute(Name);
        return Value && UIStyle::ParseFloat(Value->View(), Number) > 0 ? Number : Default;
    }

    void FUIElement::SetAttribute(FName Name, FStringView Value)
    {
        const int32 Index = Attributes.IndexOfByPredicate([&](const FUIAttribute& Entry) { return Entry.Name == Name; });
        if (Index >= 0 && Attributes[Index].Value.View() == Value)
        {
            return;
        }
        FUIAttribute& Entry = Index >= 0 ? Attributes[Index] : Attributes.AddDefaultedGetRef();
        const FString Old = std::move(Entry.Value);
        Entry.Name = Name;
        Entry.Value = FString(Value);
        AttributeChanged(Name, Old, Value);
    }

    void FUIElement::AttributeChanged(FName Name, FStringView Old, FStringView Value)
    {
        Note(EUIChange::Attribute, *Name);
        if (Name == Context.Resources.Names.Id)
        {
            Id = FName(Value);
        }
        else if (Name == Context.Resources.Names.Class)
        {
            SetClasses(Value);
        }
        else if (Name == Context.Resources.Names.Style)
        {
            TVector<FUIPropertyDecl> Before;
            TVector<FUIPropertyDecl> After;
            TVector<FUIDiagnostic> Ignored;
            const FName File = Written.Path.IsNone() && Document ? Document->Path : Written.Path;
            const int32 Line = Math::Max(1, Written.Line);
            FUIStyleSheet::ParseInline(Old, File, Line, Before, Ignored);
            FUIStyleSheet::ParseInline(Value, File, Line, After, Context.Problems);
            for (const FUIPropertyDecl& Decl : Before)
            {
                if (!After.ContainsByPredicate([&](const FUIPropertyDecl& Other) { return Other.SetsSame(Decl); }))
                {
                    RemoveProperty(Decl);
                }
            }
            for (const FUIPropertyDecl& Decl : After)
            {
                SetProperty(Decl);
            }
        }
        DirtyMatch();
        if (Document && Document->Styles && Document->Styles->ReachesOthers(Name == Context.Resources.Names.Id ? Id : Name))
        {
            bChildrenMatchDirty = true;
        }
        if (Control)
        {
            Control->OnAttribute(Name);
        }
    }

    void FUIElement::RemoveAttribute(FName Name)
    {
        const int32 Index = Attributes.IndexOfByPredicate([&](const FUIAttribute& Entry) { return Entry.Name == Name; });
        if (Index >= 0)
        {
            const FString Old = std::move(Attributes[Index].Value);
            Attributes.RemoveAt(Index);
            AttributeChanged(Name, Old, {});
        }
    }


    void FUIElement::SetClass(FName Name, bool bOn)
    {
        if (Name.IsNone() || HasClass(Name) == bOn)
        {
            return;
        }
        Note(EUIChange::Class, *Name);
        if (bOn)
        {
            Classes.Add(Name);
        }
        else
        {
            Classes.Remove(Name);
        }
        DirtyMatch();
        if (Document && Document->Styles && Document->Styles->ReachesOthers(Name))
        {
            bChildrenMatchDirty = true;
        }
    }

    void FUIElement::SetClasses(FStringView Names)
    {
        TVector<FName, 8> Wanted;
        StringUtils::ForEachPart(Names, ' ', [&](FStringView Name)
        {
            if (!Name.TrimStartAndEnd().IsEmpty())
            {
                Wanted.AddUnique(FName(Name.TrimStartAndEnd()));
            }
            return true;
        });
        const TVector<FName, 4> Before = Classes;
        for (const FName Name : Before)
        {
            SetClass(Name, Wanted.Contains(Name));
        }
        for (const FName Name : Wanted)
        {
            SetClass(Name, true);
        }
    }

    void FUIElement::SetPseudo(EUIPseudo State, bool bOn)
    {
        if (HasPseudo(State) == bOn)
        {
            return;
        }
        Note(EUIChange::State, FUIStyleSheet::NameOf(State));
        Pseudo = uint16(bOn ? Pseudo | uint16(State) : Pseudo & ~uint16(State));
        DirtyMatch();
        if (Document && Document->Styles && Document->Styles->ReachesOthers(State))
        {
            bChildrenMatchDirty = true;
        }
    }

    const FUIValue* FUIElement::FindProperty(EUIProp Prop) const
    {
        const int32 Index = Inline.IndexOfByPredicate([&](const FUIPropertyDecl& Decl) { return Decl.Prop == Prop; });
        const FUIPropertyDecl* Decl = Index >= 0 ? &Inline[Index] : Applied ? Applied->Find(Prop) : nullptr;
        return Decl ? &Decl->Value : nullptr;
    }

    void FUIElement::SetProperty(const FUIPropertyDecl& Decl)
    {
        const int32 Index = Inline.IndexOfByPredicate([&](const FUIPropertyDecl& Other) { return Other.SetsSame(Decl); });
        if (Index >= 0)
        {
            if (Inline[Index].Value == Decl.Value && Inline[Index].bImportant == Decl.bImportant)
            {
                return;
            }
            Inline[Index] = Decl;
        }
        else
        {
            Inline.Add(Decl);
        }
        Note(EUIChange::Property, Decl.GetName());
        DirtyCompute();
    }

    void FUIElement::Note(EUIChange Kind, FStringView What) const
    {
        if (FUITrace* Trace = Context.Trace.Get())
        {
            Trace->Changed(*this, Kind, What);
        }
    }

    FString FUIElement::Describe() const
    {
        // A name has the capitals of whoever wrote it first anywhere in the engine, so what the page says is looked for.
        const auto Spell = [](FName Name, FStringView Written)
        {
            FString Out(*Name);
            Out.ToLower();
            StringUtils::ForEachPart(Written, ' ', [&](FStringView Part)
            {
                const bool bSame = EqualsIgnoreCase(Part, Out.View());
                Out = bSame ? FString(Part) : Out;
                return !bSame;
            });
            return Out;
        };
        const FUINames& Names = Context.Resources.Names;
        FString Out = Spell(Tag, {});
        if (!Id.IsNone())
        {
            Out.Append(Format("#{}", Spell(Id, Attribute(Names.Id))));
        }
        for (const FName Class : Classes)
        {
            Out.Append(Format(".{}", Spell(Class, Attribute(Names.Class))));
        }
        return Out;
    }

    const FUIElement& FUIElement::FindWritten() const
    {
        const FUIElement* Found = this;
        while (Found->Written.From < 0 && Found->Parent)
        {
            Found = Found->Parent;
        }
        return *Found;
    }

    void FUIElement::Report(bool bError, FString Message, bool bAboutData) const
    {
        const FUISource& Source = FindWritten().Written;
        Context.Problems.Add({ .bError = bError, .Message = Move(Message), .Path = Source.Path, .Line = Source.Line, .bAboutData = bAboutData });
    }

    FString FUIElement::ReadProperty(FStringView Name) const
    {
        if (Name.StartsWith("--"))
        {
            const FString* Value = Variables ? Variables->Find(FName(Name)) : nullptr;
            return Value ? *Value : FString();
        }
        TVector<EUIProp> Props;
        FString Out;
        if (UIStyle::ExpandProperty(Name, Props))
        {
            for (const EUIProp Prop : Props)
            {
                Out.Append(Out.IsEmpty() ? "" : " ");
                Out.Append(UIStyle::ToText(Prop, UIStyle::Read(Style, Prop)));
            }
        }
        return Out;
    }

    bool FUIElement::SetProperty(FStringView Name, FStringView Value)
    {
        TVector<FUIPropertyDecl> Decls;
        if (!UIStyle::ParseDeclaration(Name, Value, Decls, Document ? Document->Path : FName()))
        {
            return false;
        }
        for (const FUIPropertyDecl& Decl : Decls)
        {
            SetProperty(Decl);
        }
        return true;
    }

    void FUIElement::RemoveProperty(const FUIPropertyDecl& Decl)
    {
        if (Inline.RemoveAll([&](const FUIPropertyDecl& Other) { return Other.SetsSame(Decl); }) > 0)
        {
            Note(EUIChange::Property, Decl.GetName());
            DirtyCompute();
        }
    }

    bool FUIElement::RemoveProperty(FStringView Name)
    {
        if (Name.StartsWith("--"))
        {
            FUIPropertyDecl Decl;
            Decl.Value.Text = FName(Name);
            RemoveProperty(Decl);
            return true;
        }
        TVector<EUIProp> Props;
        if (!UIStyle::ExpandProperty(Name, Props))
        {
            return false;
        }
        for (const EUIProp Prop : Props)
        {
            RemoveProperty(Prop);
        }
        return true;
    }

    void FUIElement::SetText(FStringView NewText)
    {
        if (Text.View() != NewText)
        {
            Text = FString(NewText);
            Note(EUIChange::Text);
            bPaintDirty = true;
            DirtyLayout();
        }
    }

    void FUIElement::SetInnerMarkup(FStringView Markup)
    {
        RemoveChildren();
        if (!Markup.IsEmpty())
        {
            const TSharedPtr<const FUIMarkup> Parsed = FUIMarkup::ParseFragment(Markup, Document ? Document->Path : FName(), Context.Problems);
            Context.BuildChildren(*this, Parsed->Body, Parsed);
        }
    }

    void FUIElement::SetInnerText(FStringView NewText)
    {
        if (FirstChild && FirstChild == LastChild && FirstChild->bText)
        {
            FirstChild->SetText(NewText);
            return;
        }
        RemoveChildren();
        FUIElement* Inside = Context.Create(FName());
        Inside->bText = true;
        Inside->bMatchDirty = Inside->bComputeDirty = Inside->bBelowStyleDirty = false;
        Inside->Text = FString(NewText);
        InsertChild(Inside);
    }

    FUIElement* FUIElement::InsertMarkup(FStringView Markup, FUIElement* Before)
    {
        const TSharedPtr<const FUIMarkup> Parsed = FUIMarkup::ParseFragment(Markup, Document ? Document->Path : FName(), Context.Problems);
        FUIElement* First = nullptr;
        for (const FUIMarkupNode& Node : Parsed->Body.Children)
        {
            FUIElement* Added = Context.Build(*this, Node, Parsed, Before);
            First = !First && Added && !Added->bText ? Added : First;
        }
        return First;
    }

    FString FUIElement::InnerMarkup() const
    {
        FString Out;
        for (const FUIElement* Child = FirstChild; Child; Child = Child->Next)
        {
            if (!Child->bInternal)
            {
                Child->WriteMarkup(Out);
            }
        }
        return Out;
    }

    void FUIElement::WriteMarkup(FString& Out) const
    {
        if (bText)
        {
            Out.Append(UIMarkup::Encode(Text));
            return;
        }
        const FString Name = UIMarkup::LowerName(Tag);
        Out.AppendChar('<');
        Out.Append(Name);
        for (const FUIAttribute& Entry : Attributes)
        {
            if (Entry.Name != Context.Resources.Names.Class)
            {
                Out.Append(Format(" {}=\"{}\"", UIMarkup::LowerName(Entry.Name), UIMarkup::Encode(Entry.Value)));
            }
        }
        if (!Classes.IsEmpty())
        {
            Out.Append(" class=\"");
            for (int32 Index = 0; Index < Classes.Num(); ++Index)
            {
                Out.Append(Index > 0 ? " " : "");
                Out.Append(*Classes[Index]);
            }
            Out.AppendChar('"');
        }
        const FString Inside = InnerMarkup();
        if (Inside.IsEmpty())
        {
            Out.Append(" />");
            return;
        }
        Out.Append(Format(">{}</{}>", Inside, Name));
    }

    void FUIElement::InsertChild(FUIElement* Child, FUIElement* Before)
    {
        LUMINA_ASSERT(!Child->Parent && (!Before || Before->Parent == this));
        if (!Before && !Child->bInternal)
        {
            Before = LastChild;
            while (Before && Before->bInternal && Before->Prev && Before->Prev->bInternal)
            {
                Before = Before->Prev;
            }
            Before = Before && Before->bInternal ? Before : nullptr;
        }
        Child->Parent = this;
        Child->Next = Before;
        Child->Prev = Before ? Before->Prev : LastChild;
        (Child->Prev ? Child->Prev->Next : FirstChild) = Child;
        (Before ? Before->Prev : LastChild) = Child;
        if (Child->Document != Document)
        {
            Child->ForEachBelow([&](FUIElement& Element) { Element.Document = Document; });
        }

        Child->Note(EUIChange::Added);
        Child->bMatchDirty = false;
        Child->DirtyMatch();
        Child->bChildrenMatchDirty = Child->FirstChild != nullptr;
        if (Document && Document->Styles && Document->Styles->HasSiblingRules())
        {
            DirtyMatch();
            bChildrenMatchDirty = true;
        }
        Child->bLayoutDirty = true;
        if (!Child->bInternal)
        {
            DirtyLayout();
        }
        DirtyStack();
    }

    void FUIElement::Remove()
    {
        if (!Parent)
        {
            return;
        }
        Note(EUIChange::Removed);
        FUIElement* Old = Parent;
        (Prev ? Prev->Next : Old->FirstChild) = Next;
        (Next ? Next->Prev : Old->LastChild) = Prev;
        if (Old->FocusChild == this)
        {
            Old->FocusChild = nullptr;
        }
        Parent = Next = Prev = nullptr;
        OffsetParent = nullptr;
        if (Document && Document->Styles && Document->Styles->HasSiblingRules())
        {
            Old->DirtyMatch();
            Old->bChildrenMatchDirty = true;
        }
        if (!bInternal)
        {
            Old->DirtyLayout();
        }
        Old->DirtyStack();
    }

    void FUIElement::RemoveChildren()
    {
        for (FUIElement* Child = FirstChild; Child;)
        {
            FUIElement* Following = Child->Next;
            if (!Child->bInternal)
            {
                Context.Destroy(*Child);
            }
            Child = Following;
        }
    }

    FUIElement* FUIElement::FirstElement() const
    {
        FUIElement* Child = FirstChild;
        while (Child && (Child->bText || Child->bInternal))
        {
            Child = Child->Next;
        }
        return Child;
    }

    FUIElement* FUIElement::NextElement() const
    {
        FUIElement* Sibling = Next;
        while (Sibling && (Sibling->bText || Sibling->bInternal))
        {
            Sibling = Sibling->Next;
        }
        return Sibling;
    }

    FUIElement* FUIElement::PreviousElement() const
    {
        FUIElement* Sibling = Prev;
        while (Sibling && (Sibling->bText || Sibling->bInternal))
        {
            Sibling = Sibling->Prev;
        }
        return Sibling;
    }

    FUIElement* FUIElement::FindById(FName InId)
    {
        FUIElement* Found = nullptr;
        ForEachBelow([&](FUIElement& Element) { Found = !Found && Element.Id == InId ? &Element : Found; });
        return Found;
    }

    void FUIElement::QueryEach(FStringView Selectors, TFunctionRef<bool(FUIElement& Found)> Function)
    {
        TVector<FUISelector> Parsed;
        if (!FUIStyleSheet::ParseSelectors(Selectors, Parsed))
        {
            Context.Problems.Add({ false, Format("Query selector '{}' is empty or malformed", Selectors) });
            return;
        }
        bool bGoesOn = true;
        ForEachBelow([&](FUIElement& Element)
        {
            if (bGoesOn && &Element != this && !Element.bText && Algo::AnyOf(Parsed, [&](const FUISelector& Selector) { return Selector.Matches(Element, this); }))
            {
                bGoesOn = Function(Element);
            }
        });
    }

    FUIElement* FUIElement::Query(FStringView Selectors)
    {
        FUIElement* First = nullptr;
        QueryEach(Selectors, [&](FUIElement& Found) { First = &Found; return false; });
        return First;
    }

    bool FUIElement::Matches(FStringView Selectors) const
    {
        TVector<FUISelector> Parsed;
        return FUIStyleSheet::ParseSelectors(Selectors, Parsed) && Algo::AnyOf(Parsed, [&](const FUISelector& Selector) { return Selector.Matches(*this); });
    }

    bool FUIElement::IsInside(const FUIElement* Ancestor) const
    {
        for (const FUIElement* Element = this; Element; Element = Element->Parent)
        {
            if (Element == Ancestor)
            {
                return true;
            }
        }
        return false;
    }

    bool FUIElement::IsShown() const
    {
        for (const FUIElement* Element = this; Element; Element = Element->Parent)
        {
            if (!Element->bText && (Element->Style.Box.Display == EUIDisplay::None || !Element->Style.Paint.bVisible))
            {
                return false;
            }
        }
        return Document && Document->bVisible;
    }

    void FUIElement::DirtyMatch()
    {
        if (bText)
        {
            return;
        }
        bMatchDirty = true;
        for (FUIElement* Ancestor = Parent; Ancestor && !Ancestor->bBelowStyleDirty; Ancestor = Ancestor->Parent)
        {
            Ancestor->bBelowStyleDirty = true;
        }
    }

    void FUIElement::DirtyCompute()
    {
        bComputeDirty = true;
        for (FUIElement* Ancestor = Parent; Ancestor && !Ancestor->bBelowStyleDirty; Ancestor = Ancestor->Parent)
        {
            Ancestor->bBelowStyleDirty = true;
        }
    }

    void FUIElement::DirtyLayout()
    {
        for (FUIElement* Element = this; Element; Element = Element->Parent)
        {
            Element->bLayoutDirty = true;
            if (Element->bOnTop)
            {
                Element->DirtyOffsets();
                return;
            }
            // Nothing inside of what is not displayed can be seen, and it is laid out in full once it is.
            if (Element->bStyled && Element->Style.Box.Display == EUIDisplay::None)
            {
                return;
            }
        }
    }

    void FUIElement::DirtyPaint()
    {
        bPaintDirty = true;
        if (Document)
        {
            Document->bPaintDirty = true;
        }
    }

    void FUIElement::DirtyStack()
    {
        for (FUIElement* Element = this; Element; Element = Element->Parent)
        {
            if (Element->bOwnStack || !Element->Parent)
            {
                Element->bStackDirty = true;
                break;
            }
        }
        DirtyOffsets();
    }

    void FUIElement::DirtyOffsets()
    {
        if (Document)
        {
            Document->bOffsetsDirty = true;
            Document->bPaintDirty = true;
        }
    }

    FUIUnits FUIElement::Units() const
    {
        const FUIElement& Styled = bText && Parent ? *Parent : *this;
        FUIUnits Units;
        Units.FontSize = Styled.Style.Font.Size;
        Units.RootFontSize = Document && Document->Root ? Document->Root->Style.Font.Size : Units.RootFontSize;
        Units.DpRatio = Context.DpRatio;
        Units.ViewWidth = Context.Size.x;
        Units.ViewHeight = Context.Size.y;
        return Units;
    }

    void FUIElement::ScrollTo(FVector2 To)
    {
        const FVector2 Most = ScrollSize() - ClientSize();
        const FVector2 Clamped(Math::Clamp(Math::Round(To.x), 0.0f, Math::Max(Most.x, 0.0f)), Math::Clamp(Math::Round(To.y), 0.0f, Math::Max(Most.y, 0.0f)));
        if (Clamped != ScrollOffset)
        {
            ScrollOffset = Clamped;
            Note(EUIChange::Scrolled);
            DirtyOffsets();
            FUIElementEvent Event;
            Event.Id = EUIEvent::Scroll;
            Context.Queue(*this, Event);
        }
    }

    void FUIElement::ScrollIntoView(EUIScrollTo Down, EUIScrollTo Across, bool bSmooth)
    {
        const FVector2 Extent = Box.BorderSize();
        const auto Distance = [](EUIScrollTo Place, float Start, float End)
        {
            switch (Place)
            {
            case EUIScrollTo::Start:  return Start;
            case EUIScrollTo::Center: return 0.5f * (Start + End);
            case EUIScrollTo::End:    return End;
            default:                  return Start >= 0.0f && End <= 0.0f ? 0.0f : Math::Abs(Start) < Math::Abs(End) ? Start : End;
            }
        };
        for (FUIElement* Outer = bOnTop ? nullptr : Parent; Outer; Outer = Outer->bOnTop ? nullptr : Outer->Parent)
        {
            const bool bX = Outer->Style.Box.OverflowX >= EUIOverflow::Auto;
            const bool bY = Outer->Style.Box.OverflowY >= EUIOverflow::Auto;
            const FVector2 Client = Outer->ClientSize();
            const FVector2 Start = Absolute - Outer->Absolute - Outer->Box.PaddingOffset();
            const FVector2 End = Start + Extent - Client;
            const FVector2 Delta(bX ? Distance(Across, Start.x, End.x) : 0.0f, bY ? Distance(Down, Start.y, End.y) : 0.0f);
            if ((Delta.x != 0.0f || Delta.y != 0.0f) && bSmooth)
            {
                // Only one element can glide at a time, and the rest of the way is done at once.
                Context.ScrollBy(*Outer, Delta);
                bSmooth = false;
            }
            else if (Delta.x != 0.0f || Delta.y != 0.0f)
            {
                Outer->ScrollTo(Outer->ScrollOffset + Delta);
                Context.UpdateDocument(*Document);
            }
        }
    }

    bool FUIElement::Project(FVector2& Point) const
    {
        if (!Transform)
        {
            return true;
        }
        if (!Transform->bInvertible)
        {
            return false;
        }
        // The point is a line into the page, which is followed to where it meets the plane of the element.
        const FVector4 Near = Transform->Inverse * FVector4(Point.x, Point.y, -10.0f, 1.0f);
        const FVector4 Far = Transform->Inverse * FVector4(Point.x, Point.y, 10.0f, 1.0f);
        const FVector3 From = FVector3(Near.x, Near.y, Near.z) / Near.w;
        const FVector3 Ray = FVector3(Far.x, Far.y, Far.z) / Far.w - From;
        if (Math::Abs(Ray.z) <= 1.0f)
        {
            return false;
        }
        const FVector3 Hit = From + Ray * (-From.z / Ray.z);
        Point = FVector2(Hit.x, Hit.y);
        return true;
    }

    FVector2 FUIElement::ToPage(FVector2 Point) const
    {
        if (!Transform)
        {
            return Point;
        }
        const FVector4 Shown = Transform->Matrix * FVector4(Point.x, Point.y, 0.0f, 1.0f);
        return FVector2(Shown.x, Shown.y) / (Shown.w != 0.0f ? Shown.w : 1.0f);
    }

    bool FUIElement::Contains(FVector2 Point) const
    {
        if (!Project(Point))
        {
            return false;
        }
        const auto Hits = [&](const FUIBox& Area, FVector2 Corner)
        {
            const FVector2 End = Corner + Area.BorderSize();
            return Point.x >= Corner.x && Point.x <= End.x && Point.y >= Corner.y && Point.y <= End.y;
        };
        return Hits(Box, Absolute) || Algo::AnyOf(ExtraBoxes, [&](const FUIPlacedBox& Extra) { return Hits(Extra.Box, Absolute + Extra.Offset); });
    }

    FUIElement* FUIElement::ScrollableAncestor()
    {
        for (FUIElement* Element = this; Element; Element = Element->Parent)
        {
            const FVector2 Client = Element->ClientSize();
            const FVector2 Whole = Element->ScrollSize();
            const bool bX = Element->Style.Box.OverflowX >= EUIOverflow::Auto && Whole.x > Client.x;
            const bool bY = Element->Style.Box.OverflowY >= EUIOverflow::Auto && Whole.y > Client.y;
            if (bX || bY || Element->Style.Paint.bOverscrollContain)
            {
                return Element;
            }
        }
        return nullptr;
    }
}
