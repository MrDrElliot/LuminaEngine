#include "UIScrollbars.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIFormControl.h"
#include "UI/Core/UILayout.h"
#include "UI/Core/UIPainter.h"
#include "UI/Core/UIResources.h"
#include "UI/Core/UIStylePass.h"

namespace Lumina
{
    namespace
    {
        constexpr float kScrollLine = 30.0f;
        constexpr float kScrollPage = 0.8f;
        constexpr float kProgressLength = 256.0f;

        void Show(FUIElement& Element, bool bShow)
        {
            if (Element.Style.Paint.bVisible != bShow)
            {
                Element.SetProperty(EUIProp::Visibility, FUIValue::MakeKeyword(bShow ? 0 : 1));
                UIStylePass::RunFor(Element);
                Element.DirtyStack();
            }
        }

        // One bar along the edge of a scrolling element, made of a track, a handle and two arrows.
        class FScrollbar final : public FUIControl
        {
        public:

            FScrollbar(FUIElement& InElement, bool bVertical) : FUIControl(InElement), Track(InElement, bVertical) {}

            void Begin() override { Track.Create(); }

            void OnEvent(FUIElementEvent& Event) override
            {
                const float At = Track.Along(Event.Mouse);
                switch (Event.Id)
                {
                case EUIEvent::DragStart:
                    Anchor = Event.Target == Track.Handle ? At - Track.Along(Track.Handle->Absolute) : Anchor;
                    break;
                case EUIEvent::Drag:
                    if (const float Travel = TravelLength(); Event.Target == Track.Handle && Travel > 0.0f)
                    {
                        ScrollTo((At - Track.Along(Track.Rail->Absolute) - Anchor) / Travel * MostScroll(), false);
                    }
                    break;
                case EUIEvent::Click:
                    if (Event.Target == Track.Rail)
                    {
                        const float Page = Track.Along(Owner().ClientSize()) * kScrollPage;
                        ScrollTo(Position() + (At < Track.Along(Track.Handle->Absolute) ? -Page : Page), true);
                    }
                    break;
                default:
                    break;
                }
                ScrollLines(Track.Press(Event));
            }

            void Tick() override { ScrollLines(float(Track.Repeat())); }

            void Arrange()
            {
                const FUIElement& Around = Owner();
                const FVector2 Containing = Around.Box.PaddingSize();
                FUIBox Whole = UILayout::MakeBox(Element, Containing);
                const float Kept = Math::Max(Element.Style.Paint.ScrollbarMargin, Track.bVertical ? Around.ScrollbarSize.y : Around.ScrollbarSize.x);
                const float Length = Track.Along(Containing) - Kept - Track.EdgesAlong(Whole);
                Track.SetAlong(Whole.Content, Length);
                UILayout::SetBox(Element, Whole);
                Track.Arrange(Whole.Content, Length);

                const FVector2 End = Containing - Element.Box.BorderSize() - FVector2(Element.Box.Margin[UIRight], Element.Box.Margin[UIBottom]);
                const FVector2 Start(Element.Box.Margin[UILeft], Element.Box.Margin[UITop]);
                Element.bPinned = true;
                UILayout::SetOffset(Element, Around.Box.PaddingOffset() + (Track.bVertical ? FVector2(End.x, Start.y) : FVector2(Start.x, End.y)), Element.Parent);
                ArrangeHandle(Whole.Content);
            }

            void Follow()
            {
                FUIElement& Handle = *Track.Handle;
                const float Most = MostScroll();
                const float Share = Most > 0.0f ? Math::Clamp(Position() / Most, 0.0f, 1.0f) : 0.0f;
                const float At = Track.Along(Track.Rail->Offset) + (Track.Along(Track.Rail->Box.Content) - Track.Along(Handle.Box.BorderSize())) * Share;
                const float Across = Track.bVertical ? Handle.Box.Margin[UILeft] : Handle.Box.Margin[UITop];
                Handle.Offset = Track.OnAxis(Math::Round(At), Math::Round(Across));
                Handle.OffsetParent = &Element;
            }

        private:

            FUIElement& Owner() const { return *Element.Parent; }
            float Position() const { return Track.Along(Owner().ScrollOffset); }
            float MostScroll() const { return Track.Along(Owner().ScrollSize() - Owner().ClientSize()); }
            float TravelLength() const { return Track.Along(Track.Rail->Box.Content) - Track.Along(Track.Handle->Box.Content); }

            void ScrollLines(float Lines)
            {
                if (Lines != 0.0f)
                {
                    ScrollTo(Position() + Lines * kScrollLine * Element.Context.DpRatio, true);
                }
            }

            void ScrollTo(float To, bool bSmooth)
            {
                FUIElement& Around = Owner();
                FVector2 Wanted = Around.ScrollOffset;
                Track.SetAlong(Wanted, Math::Clamp(To, 0.0f, Math::Max(MostScroll(), 0.0f)));
                if (bSmooth)
                {
                    Element.Context.ScrollBy(Around, Wanted - Around.ScrollOffset);
                    return;
                }
                Around.ScrollTo(Wanted);
            }

            void ArrangeHandle(FVector2 Containing)
            {
                const bool bVertical = Track.bVertical;
                const FUIBoxStyle& Style = Track.Handle->Style.Box;
                FUIBox Box = UILayout::MakeBox(*Track.Handle, Containing);
                Box.Content.y = !bVertical && Style.Height.IsAuto() ? Containing.y : Box.Content.y;
                const float Room = Track.Along(Track.Rail->Box.Content) - Track.EdgesAlong(Box);
                float Length = Track.Along(Box.Content);
                if ((bVertical ? Style.Height : Style.Width).IsAuto())
                {
                    const float Whole = Track.Along(Owner().ScrollSize());
                    const float Shown = Track.Along(Owner().ClientSize());
                    Length = Room * (Whole <= 0.0f ? 1.0f : Shown / Whole);
                    Length = Math::Max(Length, (bVertical ? Style.MinHeight : Style.MinWidth).Resolve(Room));
                    Length = Math::Min(Length, (bVertical ? Style.MaxHeight : Style.MaxWidth).ResolveOr(Room, FLT_MAX));
                }
                Track.SetAlong(Box.Content, Math::Min(Length, Room));
                Box.Content = FVector2(Math::Round(Box.Content.x), Math::Round(Box.Content.y));
                UILayout::SetBox(*Track.Handle, Box);
                Follow();
            }

            FUITrack Track;
            float    Anchor = 0.0f;
        };

        FUIElement* FindBar(FUIElement& Element, FName Tag)
        {
            for (FUIElement* Child = Element.LastChild; Child && Child->bInternal; Child = Child->Prev)
            {
                if (Child->Is(Tag))
                {
                    return Child;
                }
            }
            return nullptr;
        }

        FUIElement& EnsureBar(FUIElement& Element, FName Tag)
        {
            FUIElement* Bar = FindBar(Element, Tag);
            if (!Bar)
            {
                Bar = Element.Context.CreateChild(Element, Tag, true);
                Bar->SetProperty(EUIProp::Clip, FUIValue::MakeNumber(1.0f));
                Bar->SetProperty(EUIProp::Drag, FUIValue::MakeKeyword(int32(EUIDrag::Block)));
                if (!Bar->Control)
                {
                    Element.Context.AddControl(*Bar);
                }
                UIStylePass::RunFor(*Bar);
            }
            return *Bar;
        }

        // A picture, or the part of one that a sprite or a rect attribute names.
        class FImage final : public FUIControl
        {
        public:

            using FUIControl::FUIControl;

            void OnAttribute(FName Name) override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                if (Name == Names.Src || Name == Names.Sprite || Name == Names.Width || Name == Names.Height || Name == Names.Rect)
                {
                    Element.DirtyLayout();
                    Element.DirtyPaint();
                }
            }

            bool Measure(FVector2& OutSize, float& OutRatio) override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                const FUIPicture Picture = Resolve();
                OutSize = FVector2(Element.NumberAttribute(Names.Width, -1.0f), Element.NumberAttribute(Names.Height, -1.0f));
                if (OutSize.x < 0.0f && OutSize.y < 0.0f)
                {
                    OutSize = Picture.NaturalSize(Element.Context.DpRatio);
                }
                OutSize.x = OutSize.x < 0.0f ? Picture.Size.x : OutSize.x;
                OutSize.y = OutSize.y < 0.0f ? Picture.Size.y : OutSize.y;
                OutRatio = OutSize.x > 0.0f && OutSize.y > 0.0f ? OutSize.x / OutSize.y : 0.0f;
                return true;
            }

            void Paint(FUIPainter& Painter) override
            {
                if (const FUIPicture Picture = Resolve(); Picture.IsReady())
                {
                    FVector2 Position;
                    FVector2 Size;
                    Painter.FindArea(EUIBoxArea::Content, Position, Size);
                    Painter.Image(*Picture.Image, Position, Size, Picture.UV(), Picture.UVSize(), Element.Style.Paint.ImageColor);
                }
            }

        private:

            FUIPicture Resolve() const
            {
                const FUINames& Names = Element.Context.Resources.Names;
                FUIPicture Picture;
                const FString* Sprite = Element.FindAttribute(Names.Sprite);
                const FStringView Source = Sprite ? Sprite->View() : Element.Attribute(Names.Src);
                if (Source.IsEmpty())
                {
                    return Picture;
                }
                Picture.Find(Element, Source, Element.Document->Path);
                float Rect[4] = {};
                int32 Count = 0;
                StringUtils::ForEachPart(Element.Attribute(Names.Rect), ' ', [&](FStringView Part)
                {
                    Count += Count < 4 && UIStyle::ParseFloat(Part, Rect[Count]) > 0 ? 1 : 0;
                    return true;
                });
                if (Count == 4 && !Sprite)
                {
                    Picture.Corner = FVector2(Rect[0], Rect[1]);
                    Picture.Size = FVector2(Rect[2], Rect[3]);
                }
                return Picture;
            }
        };

        // A bar whose fill covers as much of it as value is of max.
        class FProgress final : public FUIControl
        {
        public:

            using FUIControl::FUIControl;

            void Begin() override { Fill = Element.Context.CreateChild(Element, Element.Context.Resources.Names.Fill, true); }

            void OnAttribute(FName Name) override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                if (Fill && (Name == Names.Value || Name == Names.Max || Name == Names.Direction))
                {
                    ArrangeFill();
                    Element.DirtyPaint();
                }
            }

            bool Measure(FVector2& OutSize, float& OutRatio) override
            {
                OutSize = FVector2(kProgressLength * Element.Context.DpRatio, Element.Style.Font.LineHeight);
                return true;
            }

            void OnLayout() override { ArrangeFill(); }

            void Paint(FUIPainter& Painter) override
            {
                if (Element.Style.Paint.FillImage.IsNone())
                {
                    return;
                }
                FUIPicture Picture;
                Picture.Find(Element, *Element.Style.Paint.FillImage, Element.Document->Path);
                if (Picture.IsReady())
                {
                    const FVector2 From = Start();
                    Painter.Image(*Picture.Image, Fill->Offset, Fill->Box.Content, Picture.UV() + From * Picture.UVSize(), Picture.UVSize() * Extent(), Element.Style.Paint.ImageColor);
                }
            }

        private:

            float Share() const
            {
                const FUINames& Names = Element.Context.Resources.Names;
                const float Given = Element.NumberAttribute(Names.Max, 1.0f);
                const float Most = Given > 0.0f ? Given : 1.0f;
                return Math::Clamp(Element.NumberAttribute(Names.Value, 0.0f), 0.0f, Most) / Most;
            }

            FStringView Direction() const { return Element.Attribute(Element.Context.Resources.Names.Direction, "right"); }

            // How much of the bar is filled along each side, and where that begins.
            FVector2 Extent() const { return Direction() == "top" || Direction() == "bottom" ? FVector2(1.0f, Share()) : FVector2(Share(), 1.0f); }
            FVector2 Start() const { return Direction() == "top" ? FVector2(0.0f, 1.0f - Share()) : Direction() == "left" ? FVector2(1.0f - Share(), 0.0f) : FVector2(0.0f, 0.0f); }

            void ArrangeFill()
            {
                const FVector2 Whole = Element.Box.Content;
                FUIBox Box = UILayout::MakeBox(*Fill, Whole);
                const FVector2 Room = Whole - FVector2(Box.FrameX() + Box.MarginX(), Box.FrameY() + Box.MarginY());
                Box.Content = Room * Extent();
                UILayout::SetBox(*Fill, Box);
                UILayout::SetOffset(*Fill, Element.Box.ContentOffset() + FVector2(Box.Margin[UILeft], Box.Margin[UITop]) + Room * Start(), &Element);
            }

            FUIElement* Fill = nullptr;
        };

        // Shows one of several panels, picked by the tab with the same number.
        class FTabSet final : public FUIControl
        {
        public:

            using FUIControl::FUIControl;

            FUIElement* ParentOf(const FUIMarkupNode& Node) override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                return Node.Tag == Names.Tab ? &Group(Names.Tabs) : Node.Tag == Names.Panel ? &Group(Names.Panels) : &Element;
            }

            void Finish() override { Select(); }
            // Lists filled from a model can add tabs at any time.
            void Tick() override { Select(); }

            void OnEvent(FUIElementEvent& Event) override
            {
                if (Event.Id != EUIEvent::Click)
                {
                    return;
                }
                int32 Index = 0;
                for (const FUIElement* Tab = Group(Element.Context.Resources.Names.Tabs).FirstElement(); Tab; Tab = Tab->NextElement(), ++Index)
                {
                    if (Event.Target->IsInside(Tab))
                    {
                        if (Index != Active)
                        {
                            Active = Index;
                            Select();
                            FUIElementEvent Change;
                            Change.Id = EUIEvent::TabChange;
                            Change.Text = Format("{}", Index);
                            Element.Context.Dispatch(Element, Change);
                        }
                        return;
                    }
                }
            }

        private:

            FUIElement& Group(FName Tag)
            {
                for (FUIElement* Child = Element.FirstElement(); Child; Child = Child->NextElement())
                {
                    if (Child->Is(Tag))
                    {
                        return *Child;
                    }
                }
                return *Element.Context.CreateChild(Element, Tag);
            }

            void Select()
            {
                const FUINames& Names = Element.Context.Resources.Names;
                for (const FName Tag : { Names.Tabs, Names.Panels })
                {
                    int32 Index = 0;
                    for (FUIElement* Child = Group(Tag).FirstElement(); Child; Child = Child->NextElement(), ++Index)
                    {
                        Child->SetPseudo(EUIPseudo::Selected, Index == Active);
                        if (Tag == Names.Panels)
                        {
                            Index == Active ? Child->RemoveProperty(EUIProp::Display) : Child->SetProperty(EUIProp::Display, FUIValue::MakeKeyword(int32(EUIDisplay::None)));
                        }
                    }
                }
            }

            int32 Active = 0;
        };

        // Passes clicks on to the control it describes.
        class FLabel final : public FUIControl
        {
        public:

            using FUIControl::FUIControl;

            void OnEvent(FUIElementEvent& Event) override
            {
                FUIElement* Target = Described();
                if (!Target || Event.Target->IsInside(Target))
                {
                    return;
                }
                if (Event.Id == EUIEvent::Click)
                {
                    Event.Stop();
                    Element.Context.Focus(*Target);
                    Element.Context.Click(*Target);
                }
                else if (Event.Target == &Element && (Event.Id == EUIEvent::MouseOver || Event.Id == EUIEvent::MouseOut))
                {
                    Target->SetPseudo(EUIPseudo::Hover, Event.Id == EUIEvent::MouseOver);
                }
            }

        private:

            FUIElement* Described() const
            {
                const FUINames& Names = Element.Context.Resources.Names;
                if (const FString* For = Element.FindAttribute(Names.For))
                {
                    return Element.Document->Root->FindById(FName(*For));
                }
                FUIElement* Found = nullptr;
                for (FUIElement* Child = Element.FirstElement(); Child && !Found; Child = Child->NextElement())
                {
                    Child->ForEachBelow([&](FUIElement& Below)
                    {
                        const bool bControl = Below.Is(Names.Input) || Below.Is(Names.Button) || Below.Is(Names.Select) || Below.Is(Names.TextArea) || Below.Is(Names.Progress);
                        Found = !Found && bControl ? &Below : Found;
                    });
                }
                return Found;
            }
        };
    }

    TUniquePtr<FUIControl> FUIControl::Make(FUIElement& Element)
    {
        const FUINames& Names = Element.Context.Resources.Names;
        if (Element.Is(Names.ScrollbarVertical) || Element.Is(Names.ScrollbarHorizontal))
        {
            return MakeUnique<FScrollbar>(Element, Element.Is(Names.ScrollbarVertical));
        }
        if (Element.Is(Names.Image))
        {
            return MakeUnique<FImage>(Element);
        }
        if (Element.Is(Names.Input) || Element.Is(Names.Button))
        {
            return Element.Is(Names.Input) ? UIFormControls::MakeInput(Element) : UIFormControls::MakeButton(Element);
        }
        if (Element.Is(Names.TextArea))
        {
            return UIFormControls::MakeTextField(Element);
        }
        if (Element.Is(Names.Select))
        {
            return UIFormControls::MakeSelect(Element);
        }
        if (Element.Is(Names.Progress))
        {
            return MakeUnique<FProgress>(Element);
        }
        if (Element.Is(Names.TabSet))
        {
            return MakeUnique<FTabSet>(Element);
        }
        if (Element.Is(Names.Label))
        {
            return MakeUnique<FLabel>(Element);
        }
        return nullptr;
    }

    float UIScrollbars::Thickness(FUIElement& Element, bool bVertical, float PaddingWidth)
    {
        const FUINames& Names = Element.Context.Resources.Names;
        FUIElement& Bar = EnsureBar(Element, bVertical ? Names.ScrollbarVertical : Names.ScrollbarHorizontal);
        const FUIBox Box = UILayout::MakeBox(Bar, FVector2(PaddingWidth, PaddingWidth));
        if (bVertical)
        {
            return Box.MarginSize().x;
        }
        return Box.Content.y >= 0.0f ? Box.MarginSize().y : Box.FrameX() + Box.MarginX() + Bar.Style.Box.Height.Resolve(PaddingWidth);
    }

    void UIScrollbars::Arrange(FUIElement& Element)
    {
        const FUINames& Names = Element.Context.Resources.Names;
        const auto ArrangeOne = [&](FName Tag, bool bNeeded)
        {
            FUIElement* Bar = FindBar(Element, Tag);
            if (Bar)
            {
                Show(*Bar, bNeeded);
                if (bNeeded)
                {
                    static_cast<FScrollbar&>(*Bar->Control).Arrange();
                }
            }
        };
        ArrangeOne(Names.ScrollbarVertical, Element.ScrollbarSize.x > 0.0f);
        ArrangeOne(Names.ScrollbarHorizontal, Element.ScrollbarSize.y > 0.0f);
        const bool bCorner = Element.ScrollbarSize.x > 0.0f && Element.ScrollbarSize.y > 0.0f;
        FUIElement* Corner = bCorner ? &EnsureBar(Element, Names.ScrollbarCorner) : FindBar(Element, Names.ScrollbarCorner);
        if (Corner)
        {
            Show(*Corner, bCorner);
            const FVector2 Containing = Element.Box.PaddingSize();
            FUIBox Box = UILayout::MakeBox(*Corner, FVector2(Containing.x, Containing.x));
            Box.Content = Element.ScrollbarSize;
            UILayout::SetBox(*Corner, Box);
            Corner->bPinned = true;
            UILayout::SetOffset(*Corner, Containing + Element.Box.PaddingOffset() - Element.ScrollbarSize, &Element);
        }
    }

    void UIScrollbars::Follow(FUIElement& Element)
    {
        const FUINames& Names = Element.Context.Resources.Names;
        for (const FName Tag : { Names.ScrollbarVertical, Names.ScrollbarHorizontal })
        {
            if (FUIElement* Bar = FindBar(Element, Tag))
            {
                static_cast<FScrollbar&>(*Bar->Control).Follow();
            }
        }
    }
}
