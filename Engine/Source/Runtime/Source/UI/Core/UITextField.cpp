#include "UIFormControl.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UILayout.h"
#include "UI/Core/UIPainter.h"
#include "UI/Core/UIResources.h"
#include "UI/Core/UIScrollbars.h"

namespace Lumina
{
    namespace
    {
        constexpr double kCaretBlink = 0.7;
        constexpr float  kFieldTolerance = 0.5f;
        // How much of the font size stands for a selected line break.
        constexpr float  kSelectedBreak = 0.4f;
        constexpr int32  kDefaultColumns = 20;
        constexpr int32  kDefaultRows = 2;
        constexpr int32  kMostUndone = 100;

        bool ContinuesCharacter(char C) { return (uint8(C) & 0xC0) == 0x80; }

        int32 CountCharacters(FStringView Text)
        {
            return Text.Len() - int32(Algo::CountIf(Text, ContinuesCharacter));
        }

        // Where character number Count starts, or the end when there are fewer.
        int32 ByteOfCharacter(FStringView Text, int32 Count)
        {
            int32 At = 0;
            for (; At < Text.Len() && Count > 0; --Count)
            {
                ++At;
                while (At < Text.Len() && ContinuesCharacter(Text[At]))
                {
                    ++At;
                }
            }
            return At;
        }

        enum class ECharacter : uint8 { Word, Punctuation, Newline, Blank };

        ECharacter KindOf(char C)
        {
            if (C == '\n')
            {
                return ECharacter::Newline;
            }
            if (StringUtils::IsIdentifierChar(C) || uint8(C) >= 128)
            {
                return ECharacter::Word;
            }
            return C > ' ' && C <= '~' ? ECharacter::Punctuation : ECharacter::Blank;
        }

        // A field to type in, with one line or with several.
        class FTextField final : public FUIFormControl
        {
        public:

            FTextField(FUIElement& InElement, bool bInMultiline) : FUIFormControl(InElement), bMultiline(bInMultiline) {}

            // Draws the text, so that it scrolls and gets cut off like anything else inside the field.
            class FView final : public FUIControl
            {
            public:

                FView(FUIElement& InElement, FTextField& InField) : FUIControl(InElement), Field(InField) {}

                void Paint(FUIPainter& Painter) override { Field.PaintText(Painter); }

            private:

                FTextField& Field;
            };

            void Begin() override
            {
                FUIContext& Context = Element.Context;
                const FUINames& Names = Context.Resources.Names;
                Element.SetProperty(EUIProp::Drag, FUIValue::MakeKeyword(int32(EUIDrag::Drag)));
                Element.SetProperty(EUIProp::WordBreak, FUIValue::MakeKeyword(int32(EUIWordBreak::BreakWord)));
                Element.SetProperty(EUIProp::TextTransform, FUIValue::MakeKeyword(int32(EUITextTransform::None)));
                Element.SetProperty(EUIProp::Clip, FUIValue::MakeKeyword(int32(EUIClip::Always)));
                Element.bClipsToContent = !bMultiline;
                View = Context.CreateChild(Element, Names.TextView, true);
                View->SetProperty(EUIProp::PointerEvents, FUIValue::MakeKeyword(0));
                View->Control = MakeUnique<FView>(*View, *this);
                // These only lend their style to the marks drawn along with the text.
                Selection = Context.CreateChild(Element, Names.Selection, true);
                Caret = Context.CreateChild(Element, Names.TextCursor, true);
                for (FUIElement* Mark : { Selection, Caret })
                {
                    Mark->SetProperty(EUIProp::PointerEvents, FUIValue::MakeKeyword(0));
                    Mark->SetProperty(EUIProp::Visibility, FUIValue::MakeKeyword(1));
                }
                SetWrapping();
                FUIFormControl::Begin();
                ShowValue();
            }

            void Finish() override
            {
                // Whatever was written between the tags is the value to start with.
                FString Written;
                for (FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
                {
                    Written.Append(Child->bText ? Child->Text.View() : FStringView());
                }
                if (!Written.IsEmpty())
                {
                    Element.RemoveChildren();
                    Element.SetAttribute(Element.Context.Resources.Names.Value, Written);
                }
            }

            void OnAttribute(FName Name) override
            {
                FUIFormControl::OnAttribute(Name);
                const FUINames& Names = Element.Context.Resources.Names;
                if (!View)
                {
                    return;
                }
                if (Name == Names.Value || Name == Names.Placeholder || Name == Names.Type)
                {
                    // Text from elsewhere leaves nothing to go back to.
                    if (Name == Names.Value && !bEditing && Value() != Known.View())
                    {
                        Undone.Reset();
                        Redone.Reset();
                        LastEdit = EEdit::Other;
                        bComposing = false;
                    }
                    ShowValue();
                }
                else if (Name == Names.Wrap)
                {
                    SetWrapping();
                }
                else if (Name == Names.Size || Name == Names.Cols || Name == Names.Rows)
                {
                    Element.DirtyLayout();
                }
            }

            bool Measure(FVector2& OutSize, float& OutRatio) override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                const float Columns = Element.NumberAttribute(bMultiline ? Names.Cols : Names.Size, float(kDefaultColumns));
                const float Rows = bMultiline ? Element.NumberAttribute(Names.Rows, float(kDefaultRows)) : 1.0f;
                OutSize = FVector2(Columns * float(Element.Font ? Element.Font->Measure("m", Element.Style.Font) : 0), Rows * LineHeight());
                return true;
            }

            void OnLayout() override { Arrange(); }

            void Tick() override
            {
                if (!bFocused)
                {
                    return;
                }
                if (NextBlink <= Element.Context.Time)
                {
                    bCaretOn = !bCaretOn;
                    NextBlink = Element.Context.Time + kCaretBlink;
                    View->DirtyPaint();
                }
                Element.Context.RequestUpdate(NextBlink - Element.Context.Time);
            }

            void OnEvent(FUIElementEvent& Event) override
            {
                if (IsDisabled() || (Event.Target != &Element && Event.Id != EUIEvent::KeyDown && Event.Id != EUIEvent::TextInput))
                {
                    return;
                }
                switch (Event.Id)
                {
                case EUIEvent::KeyDown:
                    OnKey(Event);
                    break;
                case EUIEvent::TextInput:
                    if (!Event.Has(UIControlKey) && !Event.Has(UIAltKey) && !Event.Has(UIMetaKey))
                    {
                        if (bComposing)
                        {
                            Uncompose();
                        }
                        Insert(Event.Text, EEdit::Typing);
                    }
                    Event.Stop();
                    break;
                case EUIEvent::Focus:
                    Event.bFocusVisible = true;
                    bFocused = true;
                    MoveTo(Cursor, true);
                    break;
                case EUIEvent::Blur:
                    KeepComposed();
                    bFocused = bCaretOn = false;
                    Anchor = Cursor;
                    View->DirtyPaint();
                    break;
                case EUIEvent::MouseDown:
                    if (Event.Button == 0)
                    {
                        KeepComposed();
                        bWordPicked = false;
                        MoveTo(CursorAt(Event.Mouse), Event.Has(UIShiftKey));
                    }
                    break;
                case EUIEvent::Drag:
                    if (!bWordPicked)
                    {
                        MoveTo(CursorAt(Event.Mouse), true);
                    }
                    break;
                case EUIEvent::DoubleClick:
                    bWordPicked = true;
                    PickWord();
                    break;
                default:
                    break;
                }
            }

            bool Compose(FStringView Text, int32 At) override
            {
                if (IsLocked() || IsPassword() || (!bComposing && Text.IsEmpty()))
                {
                    return bComposing;
                }
                if (!bComposing)
                {
                    Remember(EEdit::Other);
                    ComposedFrom = Math::Min(Cursor, Anchor);
                    ComposedTo = Math::Max(Cursor, Anchor);
                    bComposing = true;
                }
                if (Text.IsEmpty())
                {
                    Uncompose();
                    SendChange(Value());
                    return true;
                }
                ShowComposed(Clean(Text), At);
                return true;
            }

            bool FindCaret(FVector2& OutAt, FVector2& OutExtent) const override
            {
                if (IsLocked() || IsPassword() || !View)
                {
                    return false;
                }
                OutAt = View->Absolute + CaretPlace();
                OutExtent = FVector2(CaretWidth(), LineHeight());
                return true;
            }

            bool SelectText(int32 Begin, int32 End) override
            {
                const FStringView Text = Shown.View().Left(Extent());
                Anchor = ByteOfCharacter(Text, Math::Max(Begin, 0));
                MoveTo(End < 0 ? Extent() : ByteOfCharacter(Text, End), true);
                return true;
            }

            bool FindTyped(FStringView& OutBefore, FStringView& OutAfter) const override
            {
                // A placeholder is not typed.
                const FStringView Typed = Value().IsEmpty() ? FStringView() : Shown.View();
                OutBefore = Typed.Left(Cursor);
                OutAfter = Typed.RightChop(Cursor);
                return true;
            }

            bool FindSelection(int32& OutBegin, int32& OutEnd) const override
            {
                OutBegin = CountCharacters(Shown.View().Left(Math::Min(Cursor, Anchor)));
                OutEnd = CountCharacters(Shown.View().Left(Math::Max(Cursor, Anchor)));
                return true;
            }

            void PaintText(FUIPainter& Painter)
            {
                const FUIFont* Font = Element.Font;
                if (!Font)
                {
                    return;
                }
                const FUIFontStyle& Style = Element.Style.Font;
                const FUIColor Ink = Element.Style.Ink.Color;
                const FUIColor SelectedInk = Selection->FindProperty(EUIProp::Color) ? Selection->Style.Ink.Color : FUIColor{ uint8(255 - Ink.R), uint8(255 - Ink.G), uint8(255 - Ink.B), Ink.A };
                const FUIColor Behind = Selection->FindProperty(EUIProp::BackgroundColor) ? Selection->Style.Paint.Background : FUIColor{ uint8(255 - SelectedInk.R), uint8(255 - SelectedInk.G), uint8(255 - SelectedInk.B), SelectedInk.A };

                const float Height = LineHeight();
                const float Baseline = Font->Ascent + 0.5f * (Height - (Font->Ascent + Font->Descent));
                const int32 First = Math::Min(Cursor, Anchor);
                const int32 Last = Math::Max(Cursor, Anchor);
                const FStringView Text(Shown);
                for (int32 Index = 0; Index < Lines.Num(); ++Index)
                {
                    const FLine& Line = Lines[Index];
                    const float Top = float(Index) * Height;
                    const int32 End = Line.Begin + Line.Length;
                    const int32 From = Math::Clamp(First, Line.Begin, End);
                    const int32 To = Math::Clamp(Last, Line.Begin, End);
                    const bool bBreakSelected = First <= End && Last > End;
                    if (From < To || bBreakSelected)
                    {
                        const float Start = PlaceOf(Line, From);
                        const float Width = PlaceOf(Line, To) - Start + (bBreakSelected ? Math::Trunc(kSelectedBreak * Style.Size) : 0.0f);
                        Painter.Fill(FVector2(Start, Top), FVector2(Width, Height), Behind);
                    }
                    FVector2 Pen(Line.Start, Top + Baseline);
                    const int32 Edges[] = { Line.Begin, From, To, End };
                    for (int32 Part = 0; Part < 3; ++Part)
                    {
                        const FStringView Run = Text.Mid(Edges[Part], Edges[Part + 1] - Edges[Part]);
                        const uint32 Before = FUILineBreaker::LastCodepoint(Text.Mid(Line.Begin, Edges[Part] - Line.Begin));
                        Pen.x += Painter.Text(Run, Pen, Part == 1 ? SelectedInk : Ink, Before);
                    }
                    const int32 LineFrom = Math::Clamp(ComposedFrom, Line.Begin, End);
                    const int32 LineTo = Math::Clamp(ComposedTo, Line.Begin, End);
                    if (bComposing && LineFrom < LineTo)
                    {
                        const float Thick = Math::Max(Math::Round(Element.Context.DpRatio), 1.0f);
                        const float Start = PlaceOf(Line, LineFrom);
                        Painter.Fill(FVector2(Start, Top + Height - Thick), FVector2(PlaceOf(Line, LineTo) - Start, Thick), Ink);
                    }
                }
                if (bCaretOn && First == Last && !IsDisabled())
                {
                    const FUIColor Color = Caret->FindProperty(EUIProp::BackgroundColor) ? Caret->Style.Paint.Background : Element.Style.Ink.bCaretAuto ? Ink : Element.Style.Ink.CaretColor;
                    Painter.Fill(CaretPlace(), FVector2(CaretWidth(), Height), Color);
                }
            }

        private:

            enum class EEdit : uint8 { Other, Typing, Erasing };

            struct FState
            {
                FString Text;
                int32   Cursor = 0;
                int32   Anchor = 0;
            };

            // A stretch of the shown text. A break that ends the line counts to Size but not to Length.
            struct FLine
            {
                int32 Begin = 0;
                int32 Length = 0;
                int32 Size = 0;
                float Width = 0.0f;
                float Start = 0.0f;
            };

            float LineHeight() const { return Math::Round(Element.Style.Font.LineHeight); }
            FVector2 Room() const { return Element.ClientSize() - (Element.Box.PaddingSize() - Element.Box.Content); }
            bool Wraps() const { return bMultiline && Element.Attribute(Element.Context.Resources.Names.Wrap) != "nowrap"; }
            // Can still be read and copied from while it is only locked.
            bool IsLocked() const { return IsDisabled() || Element.FindAttribute(Element.Context.Resources.Names.ReadOnly) != nullptr; }
            bool IsPassword() const { return Element.Attribute(Element.Context.Resources.Names.Type) == "password"; }
            FStringView Value() const { return Element.Attribute(Element.Context.Resources.Names.Value); }
            // What the cursor moves through, which is nothing while a placeholder shows.
            int32 Extent() const { return Element.HasPseudo(EUIPseudo::PlaceholderShown) ? 0 : Shown.Len(); }

            float CaretWidth() const
            {
                const FUILength& Styled = Caret->Style.Box.Width;
                return Styled.IsPx() && Styled.Value > 0.0f ? Styled.Value : Math::Max(Math::Round(Element.Context.DpRatio), 1.0f);
            }

            void SetWrapping()
            {
                const bool bWraps = Wraps();
                Element.SetProperty(EUIProp::WhiteSpace, FUIValue::MakeKeyword(int32(bWraps ? EUIWhiteSpace::PreWrap : EUIWhiteSpace::Pre)));
                Element.SetProperty(EUIProp::OverflowX, FUIValue::MakeKeyword(int32(!bMultiline || bWraps ? EUIOverflow::Hidden : EUIOverflow::Auto)));
                Element.SetProperty(EUIProp::OverflowY, FUIValue::MakeKeyword(int32(bMultiline ? EUIOverflow::Auto : EUIOverflow::Hidden)));
            }

            // Text

            FString Clean(FStringView Text) const
            {
                FString Out;
                for (const char C : Text)
                {
                    if (C != '\r' && (bMultiline || (C != '\n' && C != '\t')))
                    {
                        Out.AppendChar(C);
                    }
                }
                return Out;
            }

            void ShowValue()
            {
                const FUINames& Names = Element.Context.Resources.Names;
                const FString Text = Clean(Value());
                const FStringView Placeholder = Element.Attribute(Names.Placeholder);
                const bool bPlaceholder = Text.IsEmpty() && !Placeholder.IsEmpty();
                Element.SetPseudo(EUIPseudo::PlaceholderShown, bPlaceholder);
                Shown.Reset();
                if (IsPassword() && !bPlaceholder)
                {
                    for (int32 Left = CountCharacters(Text); Left > 0; --Left)
                    {
                        Shown.AppendChar('*');
                    }
                }
                else
                {
                    Shown.Append(bPlaceholder ? Placeholder : Text.View());
                }
                Cursor = Math::Min(Cursor, Extent());
                Anchor = Math::Min(Anchor, Extent());
                Arrange();
            }

            // From a place in the shown text to the same place in the value.
            int32 ToValue(int32 At) const { return IsPassword() ? ByteOfCharacter(Value(), At) : At; }

            // Changes the value without anybody hearing of it.
            void Write(FStringView Text)
            {
                bEditing = true;
                Known = FString(Text);
                Element.SetAttribute(Element.Context.Resources.Names.Value, Text);
                bEditing = false;
            }

            // Letters typed or erased one after another are one step back together.
            void Remember(EEdit Edit)
            {
                const bool bGoesOn = Edit != EEdit::Other && Edit == LastEdit && Cursor == EditedTo && Cursor == Anchor;
                LastEdit = Edit;
                Redone.Reset();
                if (bGoesOn || (!Undone.IsEmpty() && Undone.Last().Text == Value()))
                {
                    return;
                }
                if (Undone.Num() == kMostUndone)
                {
                    Undone.RemoveAt(0);
                }
                Undone.Add({ FString(Value()), Cursor, Anchor });
            }

            void StepBack(TVector<FState>& From, TVector<FState>& Into)
            {
                KeepComposed();
                if (From.IsEmpty() || IsLocked())
                {
                    return;
                }
                Into.Add({ FString(Value()), Cursor, Anchor });
                const FState State = Move(From.Last());
                From.Pop();
                LastEdit = EEdit::Other;
                Write(State.Text);
                Anchor = Math::Min(State.Anchor, Extent());
                MoveTo(State.Cursor, true);
                SendChange(State.Text);
            }

            void ShowComposed(FStringView Text, int32 At)
            {
                const FString Old(Value());
                FString New(Old.View().Left(ComposedFrom));
                New.Append(Text);
                New.Append(Old.View().Mid(ComposedTo));
                ComposedTo = ComposedFrom + Text.Len();
                Write(New);
                MoveTo(ComposedFrom + Math::Clamp(At, 0, Text.Len()), false);
            }

            void Uncompose()
            {
                ShowComposed({}, 0);
                bComposing = false;
            }

            // Ends the composition with whatever it shows by now.
            void KeepComposed()
            {
                if (std::exchange(bComposing, false))
                {
                    SendChange(Value());
                }
            }

            void Replace(int32 Begin, int32 End, FStringView With, EEdit Edit)
            {
                Remember(Edit);
                const FString Old(Value());
                const int32 From = ToValue(Begin);
                FString New(Old.View().Left(From));
                New.Append(With);
                const int32 After = New.Len();
                New.Append(Old.View().Mid(ToValue(End)));
                Write(New);
                MoveTo(IsPassword() ? CountCharacters(New.View().Left(After)) : After, false);
                EditedTo = Cursor;
                SendChange(New);
            }

            void Insert(FStringView Text, EEdit Edit = EEdit::Other)
            {
                if (IsLocked())
                {
                    return;
                }
                const int32 First = Math::Min(Cursor, Anchor);
                const int32 Last = Math::Max(Cursor, Anchor);
                FString Added = Clean(Text);
                const float Most = Element.NumberAttribute(Element.Context.Resources.Names.MaxLength, -1.0f);
                if (Most >= 0.0f)
                {
                    const int32 Kept = CountCharacters(Value()) - CountCharacters(Value().Mid(ToValue(First), ToValue(Last) - ToValue(First)));
                    Added.SetLen(ByteOfCharacter(Added, Math::Max(int32(Most) - Kept, 0)));
                }
                if (!Added.IsEmpty() || First != Last)
                {
                    // A new word is a step of its own.
                    const bool bNewWord = Added == " " || Added == "\n";
                    LastEdit = bNewWord ? EEdit::Other : LastEdit;
                    Replace(First, Last, Added, Edit);
                }
            }

            void Erase(int32 Towards)
            {
                const int32 Other = Cursor == Anchor ? Towards : Anchor;
                if (Other != Cursor && !IsLocked())
                {
                    Replace(Math::Min(Cursor, Other), Math::Max(Cursor, Other), {}, Cursor == Anchor ? EEdit::Erasing : EEdit::Other);
                }
            }

            void Copy() const
            {
                if (Cursor != Anchor && !IsPassword() && Element.Context.Resources.WriteClipboard)
                {
                    Element.Context.Resources.WriteClipboard(Shown.View().Mid(Math::Min(Cursor, Anchor), Math::Abs(Cursor - Anchor)));
                }
            }

            // Lines

            void Arrange()
            {
                if (!Element.Font || !Element.bStyled)
                {
                    return;
                }
                const FUIBoxStyle& Style = Element.Style.Box;
                const float Around = Element.Box.PaddingSize().x;
                const FVector2 Before = Element.ScrollbarSize;
                Element.ScrollbarSize = FVector2(Style.OverflowY == EUIOverflow::Scroll ? UIScrollbars::Thickness(Element, true, Around) : 0.0f,
                    Style.OverflowX == EUIOverflow::Scroll ? UIScrollbars::Thickness(Element, false, Around) : 0.0f);
                FVector2 Needed = BreakLines();
                if (Style.OverflowY == EUIOverflow::Auto && Needed.y > Room().y + kFieldTolerance)
                {
                    Element.ScrollbarSize.x = UIScrollbars::Thickness(Element, true, Around);
                    Needed = BreakLines();
                }
                if (Style.OverflowX == EUIOverflow::Auto && Needed.x > Room().x + kFieldTolerance)
                {
                    Element.ScrollbarSize.y = UIScrollbars::Thickness(Element, false, Around);
                }
                Element.ScrollableSize = Needed + Element.Box.PaddingSize() - Element.Box.Content;
                if (Element.ScrollbarSize != Before || Element.ScrollbarSize != FVector2(0.0f, 0.0f))
                {
                    UIScrollbars::Arrange(Element);
                }
                Element.ScrollTo(Element.ScrollOffset);

                FUIBox Box;
                Box.Content = FVector2(Math::Max(Needed.x, Room().x), Math::Max(Needed.y, Room().y));
                UILayout::SetBox(*View, Box);
                UILayout::SetOffset(*View, Element.Box.ContentOffset(), &Element);
                View->DirtyPaint();
                Element.DirtyOffsets();
            }

            FVector2 BreakLines()
            {
                Lines.Reset();
                const FUIFontStyle& Style = Element.Style.Font;
                const FUIFont& Font = *Element.Font;
                const FUILineBreaker Breaker(Shown, Style, Font);
                const float Width = Room().x;
                const float Most = Width - CaretWidth();
                FUILineBreaker::FLine Built;
                float Widest = 0.0f;
                bool bLast = Most <= 0.0f;
                if (bLast)
                {
                    Lines.AddDefaultedGetRef().Size = Lines.Last().Length = Shown.Len();
                }
                for (int32 At = 0; !bLast;)
                {
                    bLast = Breaker.Build(At, Most, 0.0f, false, false, Built);
                    FLine& Line = Lines.AddDefaultedGetRef();
                    Line.Begin = At;
                    Line.Size = Built.Length;
                    Line.Length = Built.Text.Len() - (Built.Text.EndsWith("\n") ? 1 : 0);
                    Line.Width = float(Built.Width);
                    // Blanks that no longer fit stay at the end of the line instead of starting the next one.
                    int32 End = At + Line.Length;
                    while (End < Shown.Len() && Shown[End] == ' ')
                    {
                        ++End;
                    }
                    if (const int32 Extra = End - At - Line.Length)
                    {
                        Line.Length += Extra;
                        Line.Size += Extra + (End < Shown.Len() && Shown[End] == '\n' ? 1 : 0);
                        Line.Width += float(Font.Measure(" ", Style) * Extra);
                        bLast |= End == Shown.Len();
                    }
                    const float Free = Math::Max(Width - Line.Width, 0.0f);
                    Line.Start = Style.Align == EUITextAlign::Right ? Free : Style.Align == EUITextAlign::Center ? 0.5f * Free : 0.0f;
                    Widest = Math::Max(Widest, Line.Width + CaretWidth());
                    At += Line.Size;
                }
                return FVector2(Widest, float(Lines.Num()) * LineHeight());
            }

            float PlaceOf(const FLine& Line, int32 At) const
            {
                return Line.Start + float(Element.Font->Measure(Shown.View().Mid(Line.Begin, At - Line.Begin), Element.Style.Font));
            }

            // A place between two lines without a break belongs to the second one, unless the cursor came from the first.
            int32 LineOf(int32 At) const
            {
                for (int32 Index = 0; Index < Lines.Num(); ++Index)
                {
                    const FLine& Line = Lines[Index];
                    const int32 End = Line.Begin + Line.Length;
                    const bool bContinues = Line.Length == Line.Size && Index + 1 < Lines.Num();
                    if (At < End || (At == End && (!bContinues || bAtLineEnd)))
                    {
                        return Index;
                    }
                }
                return Lines.Num() - 1;
            }

            FVector2 CaretPlace() const
            {
                if (Lines.IsEmpty() || !Element.Font)
                {
                    return FVector2(0.0f, 0.0f);
                }
                const int32 Index = LineOf(Cursor);
                float At = 0.0f;
                if (Element.HasPseudo(EUIPseudo::PlaceholderShown))
                {
                    const EUITextAlign Align = Element.Style.Font.Align;
                    At = Align == EUITextAlign::Right ? Room().x : Align == EUITextAlign::Center ? 0.5f * Room().x : 0.0f;
                }
                else
                {
                    At = PlaceOf(Lines[Index], Cursor);
                }
                return FVector2(Wraps() ? Math::Min(At, Room().x - CaretWidth()) : At, float(Index) * LineHeight());
            }

            int32 CursorInLine(int32 Index, float Across)
            {
                const FLine& Line = Lines[Math::Clamp(Index, 0, Lines.Num() - 1)];
                const int32 End = Math::Min(Line.Begin + Line.Length, Extent());
                int32 Best = Math::Min(Line.Begin, End);
                float Nearest = Math::Abs(PlaceOf(Line, Best) - Across);
                for (int32 At = Best; At < End;)
                {
                    At = Next(At);
                    const float Distance = Math::Abs(PlaceOf(Line, At) - Across);
                    if (Distance > Nearest)
                    {
                        break;
                    }
                    Best = At;
                    Nearest = Distance;
                }
                bAtLineEnd = Best == Line.Begin + Line.Length;
                return Best;
            }

            int32 CursorAt(FVector2 Mouse)
            {
                std::ignore = Element.Project(Mouse);
                const FVector2 At = Mouse - Element.Absolute - Element.Box.ContentOffset() + Element.ScrollOffset;
                return Lines.IsEmpty() ? 0 : CursorInLine(int32(Math::Floor(At.y / LineHeight())), At.x);
            }

            // Cursor

            int32 Next(int32 At) const
            {
                At = Math::Min(At + 1, Extent());
                while (At < Extent() && ContinuesCharacter(Shown[At]))
                {
                    ++At;
                }
                return At;
            }

            int32 Previous(int32 At) const
            {
                At = Math::Max(At - 1, 0);
                while (At > 0 && ContinuesCharacter(Shown[At]))
                {
                    --At;
                }
                return At;
            }

            int32 NextWord(int32 At) const
            {
                const int32 End = Extent();
                const ECharacter Kind = At < End ? KindOf(Shown[At]) : ECharacter::Blank;
                while (At < End && KindOf(Shown[At]) == Kind)
                {
                    ++At;
                }
                while (At < End && KindOf(Shown[At]) == ECharacter::Blank)
                {
                    ++At;
                }
                return At;
            }

            int32 PreviousWord(int32 At) const
            {
                while (At > 0 && KindOf(Shown[At - 1]) == ECharacter::Blank)
                {
                    --At;
                }
                const ECharacter Kind = At > 0 ? KindOf(Shown[At - 1]) : ECharacter::Blank;
                while (At > 0 && KindOf(Shown[At - 1]) == Kind)
                {
                    --At;
                }
                return At;
            }

            void PickWord()
            {
                const int32 End = Extent();
                const int32 Under = Cursor < End ? Cursor : Cursor - 1;
                if (Under < 0)
                {
                    return;
                }
                const ECharacter Kind = KindOf(Shown[Under]);
                int32 From = Under;
                int32 To = Under;
                while (From > 0 && KindOf(Shown[From - 1]) == Kind)
                {
                    --From;
                }
                while (To < End && KindOf(Shown[To]) == Kind)
                {
                    ++To;
                }
                Anchor = From;
                MoveTo(To, true);
            }

            void MoveTo(int32 At, bool bSelect, bool bKeepColumn = false)
            {
                Cursor = Math::Clamp(At, 0, Extent());
                Anchor = bSelect ? Anchor : Cursor;
                const FVector2 Place = CaretPlace();
                Column = bKeepColumn ? Column : Place.x;
                bCaretOn = bFocused;
                NextBlink = Element.Context.Time + kCaretBlink;
                Element.Context.RequestUpdate(kCaretBlink);
                View->DirtyPaint();

                const FVector2 Fits = Place + FVector2(CaretWidth(), LineHeight()) - Room();
                FVector2 Scrolled = Element.ScrollOffset;
                Scrolled.x = Wraps() ? 0.0f : Math::Clamp(Scrolled.x, Math::Min(Fits.x, Place.x), Place.x);
                Scrolled.y = Math::Clamp(Scrolled.y, Math::Min(Fits.y, Place.y), Place.y);
                Element.ScrollTo(Scrolled);
            }

            // Returns whether there was any line to go to.
            bool MoveLines(int32 Count, bool bSelect)
            {
                const int32 Wanted = (Lines.IsEmpty() ? 0 : LineOf(Cursor)) + Count;
                if (Wanted < 0 || Wanted >= Lines.Num())
                {
                    MoveTo(Wanted < 0 ? 0 : Extent(), bSelect);
                    return false;
                }
                MoveTo(CursorInLine(Wanted, Column), bSelect, true);
                return true;
            }

            void OnKey(FUIElementEvent& Event)
            {
                const bool bSelect = Event.Has(UIShiftKey);
                const bool bControl = Event.Has(UIControlKey);
                const bool bPlainControl = bControl && !Event.Has(UIAltKey);
                const int32 Page = Math::Max(int32(Room().y / Math::Max(LineHeight(), 1.0f)) - 1, 1);
                const int32 Before = Cursor;
                const bool bHadSelection = Cursor != Anchor;
                bool bMoved = true;
                switch (Event.Key)
                {
                case EKey::Tab:
                    return;
                case EKey::Left:
                case EKey::Right:
                {
                    const bool bRight = Event.Key == EKey::Right;
                    bAtLineEnd = false;
                    if (bHadSelection && !bSelect && !bControl)
                    {
                        MoveTo(bRight ? Math::Max(Cursor, Anchor) : Math::Min(Cursor, Anchor), false);
                        break;
                    }
                    MoveTo(bRight ? (bControl ? NextWord(Cursor) : Next(Cursor)) : (bControl ? PreviousWord(Cursor) : Previous(Cursor)), bSelect);
                    bMoved = Cursor != Before;
                    break;
                }
                case EKey::Up:       bMoved = MoveLines(-1, bSelect); break;
                case EKey::Down:     bMoved = MoveLines(1, bSelect); break;
                case EKey::PageUp:   bMoved = MoveLines(-Page, bSelect); break;
                case EKey::PageDown: bMoved = MoveLines(Page, bSelect); break;
                case EKey::Home:
                    MoveTo(bControl || Lines.IsEmpty() ? 0 : Lines[LineOf(Cursor)].Begin, bSelect);
                    bAtLineEnd = false;
                    break;
                case EKey::End:
                {
                    const FLine* Line = bControl || Lines.IsEmpty() ? nullptr : &Lines[LineOf(Cursor)];
                    bAtLineEnd = true;
                    MoveTo(Line ? Line->Begin + Line->Length : Extent(), bSelect);
                    break;
                }
                case EKey::Backspace: Erase(bControl ? PreviousWord(Cursor) : Previous(Cursor)); break;
                case EKey::Delete:    Erase(bControl ? NextWord(Cursor) : Next(Cursor)); break;
                case EKey::Enter:
                case EKey::KPEnter:
                    if (bMultiline)
                    {
                        Insert("\n");
                        break;
                    }
                    SendChange(Value(), true);
                    SubmitForm();
                    break;
                case EKey::Z:
                    if (bPlainControl)
                    {
                        bSelect ? StepBack(Redone, Undone) : StepBack(Undone, Redone);
                    }
                    break;
                case EKey::Y:
                    if (bPlainControl)
                    {
                        StepBack(Redone, Undone);
                    }
                    break;
                case EKey::A:
                    if (bPlainControl)
                    {
                        Anchor = 0;
                        MoveTo(Extent(), true);
                    }
                    break;
                case EKey::C:
                    if (bControl)
                    {
                        Copy();
                    }
                    break;
                case EKey::X:
                    if (bControl && bHadSelection)
                    {
                        Copy();
                        Erase(Cursor);
                    }
                    break;
                case EKey::V:
                    if (bPlainControl && Element.Context.Resources.ReadClipboard)
                    {
                        Insert(Element.Context.Resources.ReadClipboard());
                    }
                    break;
                default:
                    break;
                }
                // At the end of the text the arrows go on to whatever is next to the field.
                if (bMoved || bSelect || bControl || bHadSelection)
                {
                    Event.Stop();
                }
            }

            bool           bMultiline = false;
            FUIElement*    View = nullptr;
            FUIElement*    Selection = nullptr;
            FUIElement*    Caret = nullptr;
            FString        Shown;
            TVector<FLine> Lines;
            // Both count in bytes of the shown text, and everything between them is selected.
            int32          Cursor = 0;
            int32          Anchor = 0;
            // How far across the cursor tries to stay while it moves up and down.
            float          Column = 0.0f;
            double         NextBlink = 0.0;
            TVector<FState> Undone;
            TVector<FState> Redone;
            // The last text this field wrote itself.
            FString        Known;
            int32          EditedTo = -1;
            int32          ComposedFrom = 0;
            int32          ComposedTo = 0;
            EEdit          LastEdit = EEdit::Other;
            bool           bEditing = false;
            bool           bComposing = false;
            bool           bAtLineEnd = false;
            bool           bFocused = false;
            bool           bCaretOn = false;
            bool           bWordPicked = false;
        };
    }

    TUniquePtr<FUIControl> UIFormControls::MakeTextField(FUIElement& Element)
    {
        return MakeUnique<FTextField>(Element, Element.Is(Element.Context.Resources.Names.TextArea));
    }
}
