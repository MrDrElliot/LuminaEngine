#include "UIScrollbars.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIFormControl.h"
#include "UI/Core/UILayout.h"
#include "UI/Core/UIPainter.h"
#include "UI/Core/UIPlacement.h"
#include "UI/Core/UIPopup.h"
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
                UIStylePass::RunFor(*Bar);
            }
            return *Bar;
        }

        // A picture, or the part of one that a sprite or a rect attribute names.
        class FImage final : public FUIControl
        {
        public:

            using FUIControl::FUIControl;

            // Shapes written on the page are the picture rather than elements.
            FUIElement* ParentOf(const FUIMarkupNode& Node) override
            {
                if (!Element.Is(Element.Context.Resources.Names.Drawing))
                {
                    return &Element;
                }
                if (!Node.Tag.IsNone())
                {
                    Shapes.Children.Add(Node);
                }
                return nullptr;
            }

            void Finish() override
            {
                if (Shapes.Children.IsEmpty())
                {
                    return;
                }
                Shapes.Tag = Element.Tag;
                for (const FUIAttribute& Attribute : Element.Attributes)
                {
                    Shapes.Attributes.Add(Attribute);
                }
                Drawn = Element.Context.Resources.AddDrawing(Shapes, Element.Document->Path, Element.Context.Problems);
                Shapes = FUIMarkupNode();
                Element.DirtyLayout();
                Element.DirtyPaint();
            }

            void OnAttribute(FName Name) override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                if (Name == Names.Src || Name == Names.Sprite || Name == Names.Width || Name == Names.Height || Name == Names.Rect || Name == Names.Crop)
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
                    float Radius[4];
                    UIPlacement::FindRadii(Element, EUIBoxArea::Content, Size, Radius);
                    const int32 First = Painter.NumQuads();
                    Painter.Image(*Picture.Image, Position, Size, Picture.UV(), Picture.UVSize(), Element.Style.Paint.ImageColor);
                    Painter.RoundPictures(First, Position, Size, Radius);
                }
            }

        private:

            FUIPicture Resolve() const
            {
                const FUINames& Names = Element.Context.Resources.Names;
                FUIPicture Picture;
                const FString* Sprite = Element.FindAttribute(Names.Sprite);
                FString Source(Sprite ? Sprite->View() : Drawn.IsNone() ? Element.Attribute(Names.Src) : FStringView(*Drawn));
                if (Source.IsEmpty())
                {
                    return Picture;
                }
                if (Element.FindAttribute(Names.Crop) && Element.Is(Names.Drawing))
                {
                    Source.Append("#crop");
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

            FUIMarkupNode Shapes;
            // The path of what is written inside the element.
            FName         Drawn;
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
                if (Fill && (Name == Names.Value || Name == Names.Max || Name == Names.Direction || Name == Names.StartEdge))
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
                if (Element.Style.Paint.FillImage.IsNone() || IsRound())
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
            bool IsRound() const { return Direction() == "clockwise" || Direction() == "counter-clockwise"; }

            // Cuts a slice out of the fill, along with whatever is painted on it.
            void CutSlice()
            {
                constexpr FStringView kEdges[] = { "top", "right", "bottom", "left" };
                constexpr float kSoftEdge = 0.15f;
                const float Filled = 100.0f * Share();
                if (!IsRound() || Filled >= 100.0f)
                {
                    Fill->RemoveProperty(EUIProp::MaskImage);
                }
                else
                {
                    const int32 Edge = Math::Max(Algo::IndexOf(kEdges, Element.Attribute(Element.Context.Resources.Names.StartEdge, "top")), 0);
                    const float From = Direction() == "clockwise" ? 0.0f : 100.0f - Filled;
                    const float To = From + Filled;
                    Fill->SetProperty("mask-image", From > 0.0f ? Format("conic-gradient(from {}deg, transparent {}%, #fff {}%)", 90 * Edge, From - kSoftEdge, From)
                        : Format("conic-gradient(from {}deg, #fff {}%, transparent {}%)", 90 * Edge, To, To + kSoftEdge));
                }
                if (IsRound() && !Element.Style.Paint.FillImage.IsNone())
                {
                    Fill->SetProperty("decorator", Format("image({})", Element.Style.Paint.FillImage));
                }
            }

            // How much of the bar is filled along each side, and where that begins.
            FVector2 Extent() const { return IsRound() ? FVector2(1.0f, 1.0f) : Direction() == "top" || Direction() == "bottom" ? FVector2(1.0f, Share()) : FVector2(Share(), 1.0f); }
            FVector2 Start() const { return Direction() == "top" ? FVector2(0.0f, 1.0f - Share()) : Direction() == "left" ? FVector2(1.0f - Share(), 0.0f) : FVector2(0.0f, 0.0f); }

            void ArrangeFill()
            {
                const FVector2 Whole = Element.Box.Content;
                CutSlice();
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

            bool HasValue() const override { return true; }
            FString GetValue() const override { return Format("{}", Active); }
            void SetValue(FStringView Value) override
            {
                float Wanted = 0.0f;
                if (UIStyle::ParseFloat(Value, Wanted) > 0 && int32(Wanted) != Active)
                {
                    Activate(int32(Wanted));
                }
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
                            Activate(Index);
                        }
                        return;
                    }
                }
            }

        private:

            void Activate(int32 Index)
            {
                Active = Index;
                Select();
                FUIElementEvent Change;
                Change.Id = EUIEvent::TabChange;
                Change.Text = Format("{}", Index);
                Element.Context.Dispatch(Element, Change);
            }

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

        // Moves or resizes other elements when it is dragged.
        class FHandle final : public FUIControl
        {
        public:

            using FUIControl::FUIControl;

            void Begin() override { Element.SetProperty(EUIProp::Drag, FUIValue::MakeKeyword(int32(EUIDrag::Drag))); }

            void OnEvent(FUIElementEvent& Event) override
            {
                if (Event.Target != &Element || (Event.Id != EUIEvent::DragStart && Event.Id != EUIEvent::Drag))
                {
                    return;
                }
                const FUINames& Names = Element.Context.Resources.Names;
                FVector2 Mouse = Event.Mouse;
                std::ignore = Element.Project(Mouse);
                if (Event.Id == EUIEvent::DragStart)
                {
                    Start = Mouse;
                    Least = FVector2(-FLT_MAX, -FLT_MAX);
                    Most = FVector2(FLT_MAX, FLT_MAX);
                    Grab(Moved, Names.MoveTarget, false);
                    Grab(Sized, Names.SizeTarget, true);
                    Least = Math::Min(Least, FVector2(0.0f, 0.0f));
                    Most = Math::Max(Most, FVector2(0.0f, 0.0f));
                    return;
                }
                const FStringView Axis = Element.Attribute(Names.Axis);
                const FVector2 Way(Axis == "y" ? 0.0f : 1.0f, Axis == "x" ? 0.0f : 1.0f);
                const FVector2 Delta = Math::Clamp((Mouse - Start) * Way, Least, Most);
                Shift(Moved, Delta);
                Shift(Sized, Delta);
                FUIElementEvent Handled;
                Handled.Id = EUIEvent::HandleDrag;
                Handled.Values.Add({ Names.HandleX, Format("{}", Delta.x) });
                Handled.Values.Add({ Names.HandleY, Format("{}", Delta.y) });
                Element.Context.Dispatch(Element, Handled);
            }

        private:

            struct FGrabbed
            {
                uint64   Target = 0;
                // Which properties follow the pointer, one of each for both axes.
                bool     bNear[2] = {};
                bool     bFar[2] = {};
                bool     bSize[2] = {};
                FVector2 Near{ 0.0f, 0.0f };
                FVector2 Far{ 0.0f, 0.0f };
                FVector2 Size{ 0.0f, 0.0f };
            };

            FUIElement* FindTarget(FName Attribute) const
            {
                const FStringView Name = Element.Attribute(Attribute);
                return Name.IsEmpty() ? nullptr : Name == "#self" ? &Element : Name == "#parent" ? Element.Parent
                    : Name == "#document" ? Element.Document->Root : Element.Document->Root->FindById(FName(Name));
            }

            void Grab(FGrabbed& Out, FName Attribute, bool bResize)
            {
                Out = FGrabbed();
                FUIElement* Target = FindTarget(Attribute);
                if (!Target)
                {
                    return;
                }
                Out.Target = Target->Handle;
                const FUIBoxStyle& Style = Target->Style.Box;
                const FUIElement* Around = Target->OffsetParent;
                const FVector2 Edge = Around ? Around->Box.PaddingOffset() : FVector2(0.0f, 0.0f);
                const FVector2 Room = Around ? Around->Box.PaddingSize() : Element.Context.Size;
                const FVector2 Whole = Around ? Around->ScrollSize() : Room;
                const FVector2 Extent = Target->Box.BorderSize();
                const FVector2 Before = Target->Offset - Edge;
                const FVector2 After = Whole - Extent - Before;
                float Margins[4];
                ReadMargins(Extent, Margins);
                for (int32 Axis = 0; Axis < 2; ++Axis)
                {
                    const EUISide NearSide = Axis == 0 ? UILeft : UITop;
                    const EUISide FarSide = Axis == 0 ? UIRight : UIBottom;
                    const FUILength& NearInset = Style.Inset[NearSide];
                    const FUILength& FarInset = Style.Inset[FarSide];
                    // An automatic margin would go on centering the element while it moves.
                    for (const EUISide Side : { NearSide, FarSide })
                    {
                        if (Style.Margin[Side].IsAuto())
                        {
                            Target->SetProperty(EUIProp(uint32(EUIProp::MarginTop) + uint32(Side)), FUIValue::MakeNumber(Math::Round(Target->Box.Margin[Side]), EUIUnit::Px));
                        }
                    }
                    const bool bRelative = Style.Position == EUIPosition::Relative;
                    Out.Near[Axis] = !NearInset.IsAuto() ? NearInset.Resolve(Room[Axis]) : bRelative ? 0.0f : Before[Axis] - Target->Box.Margin[NearSide];
                    Out.Far[Axis] = !FarInset.IsAuto() ? FarInset.Resolve(Room[Axis]) : bRelative ? 0.0f : Room[Axis] - Before[Axis] - Extent[Axis] - Target->Box.Margin[FarSide];
                    Out.bFar[Axis] = !FarInset.IsAuto();
                    if (bResize)
                    {
                        const FUILength& Length = Axis == 0 ? Style.Width : Style.Height;
                        const FVector2 Bounds((Axis == 0 ? Style.MinWidth : Style.MinHeight).Resolve(Room[Axis]), (Axis == 0 ? Style.MaxWidth : Style.MaxHeight).ResolveOr(Room[Axis], FLT_MAX));
                        Out.Size[Axis] = (Style.BoxSizing == EUIBoxSizing::BorderBox ? Extent : Target->Box.Content)[Axis];
                        Out.bSize[Axis] = NearInset.IsAuto() || FarInset.IsAuto() || !Length.IsAuto();
                        Least[Axis] = Math::Max(Least[Axis], Bounds.x - Out.Size[Axis]);
                        Most[Axis] = Math::Min(Most[Axis], Bounds.y - Out.Size[Axis]);
                    }
                    else
                    {
                        Out.bNear[Axis] = !Out.bFar[Axis] || !NearInset.IsAuto();
                        Least[Axis] = Math::Max(Least[Axis], Margins[NearSide] - Before[Axis]);
                    }
                    Most[Axis] = Math::Min(Most[Axis], After[Axis] - Margins[FarSide]);
                }
            }

            // How far from each edge around it the target has to stay, one to four of them like a margin.
            void ReadMargins(FVector2 Extent, float (&Out)[4]) const
            {
                const FStringView Text = Element.Attribute(Element.Context.Resources.Names.EdgeMargin, "0px");
                TVector<FUIPropertyDecl> Decls;
                const bool bNone = Text == "none" || !UIStyle::ParseDeclaration("padding", Text, Decls) || Decls.Num() != 4;
                const FUIUnits Units = Element.Units();
                for (int32 Side = 0; Side < 4; ++Side)
                {
                    const float Base = Side == UILeft || Side == UIRight ? Extent.x : Extent.y;
                    const FUIValue Value = bNone ? FUIValue() : Decls[Side].Value;
                    Out[Side] = bNone ? -FLT_MAX : Math::Round(Value.Unit == EUIUnit::Percent ? Value.Number * 0.01f * Base : Units.Length(Value.Number, Value.Unit));
                }
            }

            void Shift(const FGrabbed& Grabbed, FVector2 Delta)
            {
                FUIElement* Target = Element.Context.Resolve(Grabbed.Target);
                if (!Target)
                {
                    return;
                }
                for (int32 Axis = 0; Axis < 2; ++Axis)
                {
                    const auto Set = [&](bool bSet, EUIProp Prop, float Value)
                    {
                        if (bSet)
                        {
                            Target->SetProperty(Prop, FUIValue::MakeNumber(Math::Round(Value), EUIUnit::Px));
                        }
                    };
                    Set(Grabbed.bNear[Axis], Axis == 0 ? EUIProp::Left : EUIProp::Top, Grabbed.Near[Axis] + Delta[Axis]);
                    Set(Grabbed.bFar[Axis], Axis == 0 ? EUIProp::Right : EUIProp::Bottom, Grabbed.Far[Axis] - Delta[Axis]);
                    Set(Grabbed.bSize[Axis], Axis == 0 ? EUIProp::Width : EUIProp::Height, Math::Max(Grabbed.Size[Axis] + Delta[Axis], 0.0f));
                }
            }

            FGrabbed Moved;
            FGrabbed Sized;
            FVector2 Start{ 0.0f, 0.0f };
            FVector2 Least{ 0.0f, 0.0f };
            FVector2 Most{ 0.0f, 0.0f };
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
        if (Element.Is(Names.Image) || Element.Is(Names.Drawing))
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
        if (Element.Is(Names.Handle))
        {
            return MakeUnique<FHandle>(Element);
        }
        if (Element.Is(Names.Label))
        {
            return MakeUnique<FLabel>(Element);
        }
        if (Element.Is(Names.Popup) || Element.Is(Names.Tooltip))
        {
            return MakeUnique<FUIPopup>(Element, Element.Is(Names.Tooltip));
        }
        if (Element.Is(Names.Prompt))
        {
            return UIFormControls::MakePrompt(Element);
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
