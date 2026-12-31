#include "UIPlacement.h"

#include "Containers/Algorithm.h"
#include "Core/Math/Matrix/MatrixMath.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIPopup.h"
#include "UI/Core/UIScrollbars.h"

namespace Lumina
{
    namespace
    {
        constexpr float kHiddenTolerance = 0.5f;
        constexpr float kLeastRadiusSum = 1.0f;

        FVector2 RoundBoth(FVector2 Value) { return FVector2(Math::Round(Value.x), Math::Round(Value.y)); }

        FVector4 IntersectRects(const FVector4& A, const FVector4& B)
        {
            return FVector4(Math::Max(A.x, B.x), Math::Max(A.y, B.y), Math::Min(A.z, B.z), Math::Min(A.w, B.w));
        }

        bool IsInsideRect(const FVector4& Rect, FVector2 Point)
        {
            return Point.x >= Rect.x && Point.y >= Rect.y && Point.x <= Rect.z && Point.y <= Rect.w;
        }

        // Back to front within one stacking order.
        enum class EStackLayer : uint8 { Negative, Block, ColumnGroup, Column, RowGroup, Row, Cell, Floating, Inline, Positioned, Positive };

        struct FStacked
        {
            FUIElement* Element = nullptr;
            EStackLayer Layer = EStackLayer::Block;
            float       ZIndex = 0.0f;
        };

        bool IsBehind(const FStacked& A, const FStacked& B)
        {
            return A.Layer != B.Layer ? A.Layer < B.Layer : A.ZIndex < B.ZIndex;
        }

        void Classify(const FUIElement& Element, bool bFlexItem, EStackLayer& OutLayer, bool& bOutTogether)
        {
            const FUIBoxStyle& Style = Element.Style.Box;
            bOutTogether = true;
            OutLayer = EStackLayer::Inline;
            if (Element.bText)
            {
                return;
            }
            switch (Style.Display)
            {
            case EUIDisplay::TableRow:         OutLayer = EStackLayer::Row; bOutTogether = false; return;
            case EUIDisplay::TableRowGroup:    OutLayer = EStackLayer::RowGroup; bOutTogether = false; return;
            case EUIDisplay::TableColumn:      OutLayer = EStackLayer::Column; bOutTogether = false; return;
            case EUIDisplay::TableColumnGroup: OutLayer = EStackLayer::ColumnGroup; bOutTogether = false; return;
            default: break;
            }
            if (Style.Position != EUIPosition::Static)
            {
                OutLayer = EStackLayer::Positioned;
            }
            else if (Style.Float != EUIFloat::None)
            {
                OutLayer = EStackLayer::Floating;
            }
            else if (Style.Display == EUIDisplay::TableCell)
            {
                OutLayer = EStackLayer::Cell;
            }
            else if (Style.Display == EUIDisplay::Block || Style.Display == EUIDisplay::FlowRoot || Style.Display == EUIDisplay::Table || Style.Display == EUIDisplay::Flex || Style.Display == EUIDisplay::Grid)
            {
                OutLayer = EStackLayer::Block;
                bOutTogether = Style.Display == EUIDisplay::Table || bFlexItem;
            }
            else
            {
                bOutTogether = Style.Display != EUIDisplay::Inline || bFlexItem;
            }
        }

        void GatherStacked(FUIElement& Element, TVector<FStacked>& Out)
        {
            const bool bFlex = Element.Style.Box.Display == EUIDisplay::Flex || Element.Style.Box.IsGrid();
            for (FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
            {
                if (Child->bOnTop || (!Child->bText && (Child->Style.Box.Display == EUIDisplay::None || !Child->Style.Paint.bVisible)))
                {
                    continue;
                }
                if (Child->bOwnStack)
                {
                    const float ZIndex = Child->Style.Paint.ZIndex;
                    Out.Add({ Child, ZIndex > 0.0f ? EStackLayer::Positive : ZIndex < 0.0f ? EStackLayer::Negative : EStackLayer::Positioned, ZIndex });
                    continue;
                }
                EStackLayer Layer;
                bool bTogether;
                Classify(*Child, bFlex, Layer, bTogether);
                Out.Add({ Child, Layer, 0.0f });
                if (!Child->FirstChild)
                {
                    continue;
                }
                const int32 First = Out.Num();
                GatherStacked(*Child, Out);
                if (bTogether || Child->bInternal)
                {
                    const TSpan<FStacked> Inside(Out.GetData() + First, Out.Num() - First);
                    Algo::StableSort(Inside, IsBehind);
                    for (FStacked& Entry : Inside)
                    {
                        Entry.Layer = Entry.Layer == EStackLayer::Positioned || Entry.Layer == EStackLayer::Positive || Entry.Layer == EStackLayer::Negative ? Entry.Layer : Layer;
                    }
                }
            }
        }

        void OrderInsides(FUIElement& Element)
        {
            TVector<FStacked> Stacked;
            GatherStacked(Element, Stacked);
            Algo::StableSort(Stacked, IsBehind);
            Element.Stacking.Reset();
            Element.Stacking.Reserve(Stacked.Num());
            for (const FStacked& Entry : Stacked)
            {
                Element.Stacking.Add(Entry.Element);
            }
            for (FUIElement* OnTop : Element.Document->OnTop)
            {
                if (!Element.Parent && OnTop->Style.Paint.bVisible)
                {
                    Element.Stacking.Add(OnTop);
                }
            }
            Element.bStackDirty = false;
        }

        class FPlacer
        {
        public:

            explicit FPlacer(FUIDocument& InDocument) : Document(InDocument)
            {
                Document.Clips.Reset();
                Document.ClipMasks.Reset();
                Document.Clips.AddDefaultedGetRef();
            }

            void Visit(FUIElement& Element, const FUITransformState* Outer)
            {
                PlaceCorner(Element);
                if (!Element.bText)
                {
                    PlaceTransform(Element, Outer);
                }
                Element.Transform = Element.OwnTransform ? Element.OwnTransform.Get() : Outer;
                Element.Clip = FindClip(Element);
                Element.ClipInside = -1;
                if (Element.bStackDirty && (Element.bOwnStack || !Element.Parent))
                {
                    OrderInsides(Element);
                }
                if (Element.ScrollbarSize != FVector2(0.0f, 0.0f))
                {
                    UIScrollbars::Follow(Element);
                }
                for (FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
                {
                    if (!Child->bOnTop && (Child->bText || Child->Style.Box.Display != EUIDisplay::None))
                    {
                        Visit(*Child, Element.Transform);
                    }
                }
            }

        private:

            static void PlaceCorner(FUIElement& Element)
            {
                FVector2 At = Element.Offset + Element.RelativeOffset;
                if (const FUIElement* Around = Element.OffsetParent)
                {
                    At += Around->Absolute;
                    if (!Element.bPinned && Element.Style.Box.Position != EUIPosition::Fixed)
                    {
                        At -= Around->ScrollOffset;
                    }
                    for (const FUIElement* Between = Element.Parent; Between && Between != Around; Between = Between->Parent)
                    {
                        At += Between->RelativeOffset;
                    }
                }
                if (At != Element.Absolute)
                {
                    // Whole pixels leave the picture of the element as it is.
                    const FVector2 Moved = At - Element.Absolute;
                    Element.bPaintDirty |= Moved != RoundBoth(Moved);
                    Element.Absolute = At;
                }
            }

            void PlaceTransform(FUIElement& Element, const FUITransformState* Outer)
            {
                const FUIPaintStyle& Style = Element.Style.Paint;
                const bool bPerspective = Style.Perspective > 0.0f;
                if (!Style.Transform && !bPerspective && !(Outer && Outer->bPerspective))
                {
                    Element.OwnTransform.Reset();
                    return;
                }
                if (!Element.OwnTransform)
                {
                    Element.OwnTransform = MakeUnique<FUITransformState>();
                }
                FUITransformState& State = *Element.OwnTransform;
                const FVector2 Size = Element.Box.BorderSize();
                FMatrix4 Own = FMatrix4::Identity();
                if (Style.Transform)
                {
                    const FVector3 Origin(Element.Absolute.x + Style.TransformOrigin[0].Resolve(Size.x), Element.Absolute.y + Style.TransformOrigin[1].Resolve(Size.y), Style.TransformOriginZ);
                    const FUIUnits Units = Element.Units();
                    Own = Math::Translate(FMatrix4::Identity(), Origin);
                    for (const FUITransformOp& Op : Style.Transform->Ops)
                    {
                        Own = Own * UIStyle::MakeMatrix(Op, Units, Size);
                    }
                    Own = Math::Translate(Own, -Origin);
                }
                State.Matrix = Outer ? (Outer->bPerspective ? Outer->ForChildren : Outer->Matrix) * Own : Own;
                State.Inverse = Math::Inverse(State.Matrix);
                State.bInvertible = std::isfinite(State.Inverse[0][0]);
                State.bPerspective = bPerspective;
                if (bPerspective)
                {
                    const FVector2 Vanish = Element.Absolute + FVector2(Style.PerspectiveOrigin[0].Resolve(Size.x), Style.PerspectiveOrigin[1].Resolve(Size.y));
                    FMatrix4 Deep = FMatrix4::Identity();
                    Deep[2] = FVector4(-Vanish.x / Style.Perspective, -Vanish.y / Style.Perspective, 1.0f, -1.0f / Style.Perspective);
                    State.ForChildren = State.Matrix * Deep;
                }
            }

            int32 FindClip(FUIElement& Element)
            {
                const FUIElement& Styled = Element;
                if (Styled.Style.Paint.Clip == EUIClip::None && !Element.bText)
                {
                    return 0;
                }
                int32 Skipped = Element.bText ? 0 : Styled.Style.Paint.ClipNumber;
                if (Skipped == 0)
                {
                    return Element.OffsetParent ? ClipInsideOf(*Element.OffsetParent) : 0;
                }
                TVector<FUIElement*, 8> Clippers;
                for (FUIElement* Around = Element.OffsetParent; Around; Around = Around->OffsetParent)
                {
                    const FUIPaintStyle& Style = Around->Style.Paint;
                    const bool bClips = Around->Style.Box.IsScrollContainer();
                    if (Skipped == 0 && (bClips || Style.Clip == EUIClip::Always))
                    {
                        Clippers.Add(Around);
                    }
                    Skipped -= Skipped > 0 && bClips ? 1 : 0;
                    Skipped = Math::Max(Skipped, int32(Style.ClipNumber));
                    if (Style.Clip == EUIClip::None)
                    {
                        break;
                    }
                }
                int32 Clip = 0;
                for (int32 Index = Clippers.Num() - 1; Index >= 0; --Index)
                {
                    Clip = Narrow(*Clippers[Index], Clip);
                }
                return Clip;
            }

            // What limits everything inside of an element, which is worked out once for all of it.
            int32 ClipInsideOf(FUIElement& Element)
            {
                if (Element.ClipInside < 0)
                {
                    const bool bClips = Element.Style.Box.IsScrollContainer() || Element.Style.Paint.Clip == EUIClip::Always;
                    Element.ClipInside = bClips ? Narrow(Element, Element.Clip) : Element.Clip;
                }
                return Element.ClipInside;
            }

            int32 Narrow(const FUIElement& Element, int32 Outer)
            {
                const FUIPaintStyle& Style = Element.Style.Paint;
                const FVector2 Hidden = Element.ScrollSize() - Element.ClientSize();
                const bool bHides = Style.Clip == EUIClip::Always || Hidden.x > kHiddenTolerance || Hidden.y > kHiddenTolerance;
                float Radii[4];
                UIPlacement::WantedRadii(Element, Radii);
                const bool bRounded = Radii[0] > 0.0f || Radii[1] > 0.0f || Radii[2] > 0.0f || Radii[3] > 0.0f;
                if (!bHides && !bRounded)
                {
                    return Outer;
                }
                FUIClipArea Area = Document.Clips[Outer];
                FVector2 Corner;
                FVector2 Size;
                const EUIBoxArea Clipped = Element.bClipsToContent ? EUIBoxArea::Content : EUIBoxArea::Padding;
                UIPlacement::SnapArea(Element, Clipped, Corner, Size);
                const FVector4 Rect(Corner.x, Corner.y, Corner.x + Size.x, Corner.y + Size.y);
                if (bHides)
                {
                    Area.HitRect = IntersectRects(Area.HitRect, Rect);
                    if (!Element.Transform)
                    {
                        Area.Rect = IntersectRects(Area.Rect, Rect);
                    }
                }
                if (bRounded || (Element.Transform && bHides))
                {
                    // Masks of one area sit next to each other, so the outer ones are repeated.
                    const int32 First = Document.ClipMasks.Num();
                    for (int32 Index = 0; Index < Area.NumMasks; ++Index)
                    {
                        Document.ClipMasks.Add(FUIClipMask(Document.ClipMasks[Area.FirstMask + Index]));
                    }
                    FUIClipMask& Mask = Document.ClipMasks.AddDefaultedGetRef();
                    Mask.HalfSize = Size * 0.5f;
                    Mask.Center = Corner + Mask.HalfSize;
                    Mask.Transform = Element.Transform;
                    UIPlacement::FindRadii(Element, Clipped, Size, Mask.Radius);
                    Area.FirstMask = First;
                    Area.NumMasks = Document.ClipMasks.Num() - First;
                }
                Document.Clips.Add(Area);
                return Document.Clips.Num() - 1;
            }

            FUIDocument& Document;
        };
    }

    void UIPlacement::Run(FUIDocument& Document)
    {
        Document.bOffsetsDirty = false;
        Document.bPaintDirty = true;
        FPlacer Placer(Document);
        Placer.Visit(*Document.Root, nullptr);
        for (FUIElement* Element : Document.OnTop)
        {
            Element->OffsetParent = nullptr;
            Element->Offset = FUIPopup::Of(*Element).FindPlace();
            Placer.Visit(*Element, nullptr);
        }
    }

    FUIElement* UIPlacement::ElementAt(FUIElement& Root, FVector2 Point, TSpan<const FUIElement* const> Ignore)
    {
        for (int32 Index = Root.Stacking.Num() - 1; Index >= 0; --Index)
        {
            FUIElement& Element = *Root.Stacking[Index];
            if (Algo::AnyOf(Ignore, [&](const FUIElement* Each) { return Element.IsInside(Each); }))
            {
                continue;
            }
            if (Element.bOwnStack)
            {
                if (FUIElement* Found = ElementAt(Element, Point, Ignore))
                {
                    return Found;
                }
                continue;
            }
            FVector2 Projected = Point;
            if (!Element.bText && Element.Style.Ink.bPointerEvents && Element.Contains(Point) && Element.Project(Projected) && IsInsideRect(Element.Document->Clips[Element.Clip].HitRect, Projected))
            {
                return &Element;
            }
        }
        FVector2 Projected = Point;
        const bool bHit = !Algo::Contains(Ignore, &Root) && Root.Style.Ink.bPointerEvents && Root.Contains(Point) && Root.Project(Projected) && IsInsideRect(Root.Document->Clips[Root.Clip].HitRect, Projected);
        return bHit ? &Root : nullptr;
    }

    void UIPlacement::FitRadii(const float (&Wanted)[4], FVector2 Inside, float (&Out)[4])
    {
        const bool bRounded = Wanted[0] + Wanted[1] + Wanted[2] + Wanted[3] > kLeastRadiusSum;
        float Scale = 1.0f;
        for (int32 Corner = 0; Corner < 4 && bRounded; ++Corner)
        {
            const float Both = Wanted[Corner] + Wanted[(Corner + 1) % 4];
            const float Room = Corner % 2 == 0 ? Inside.x : Inside.y;
            Scale = Both > Room ? Math::Min(Scale, Math::Max(Room, 0.0f) / Both) : Scale;
        }
        for (int32 Corner = 0; Corner < 4; ++Corner)
        {
            Out[Corner] = bRounded ? Math::Round(Wanted[Corner] * Scale) : 0.0f;
        }
    }

    void UIPlacement::WantedRadii(const FUIElement& Element, float (&Out)[4])
    {
        const FVector2 Size = Element.Box.BorderSize();
        for (int32 Corner = 0; Corner < 4; ++Corner)
        {
            Out[Corner] = Element.Style.Paint.Radius[Corner].Resolve(Math::Min(Size.x, Size.y));
        }
    }

    void UIPlacement::ShrinkRadii(float (&Radius)[4], const float (&Edges)[4])
    {
        Radius[0] = Math::Max(0.0f, Radius[0] - Math::Max(Edges[UITop], Edges[UILeft]));
        Radius[1] = Math::Max(0.0f, Radius[1] - Math::Max(Edges[UITop], Edges[UIRight]));
        Radius[2] = Math::Max(0.0f, Radius[2] - Math::Max(Edges[UIBottom], Edges[UIRight]));
        Radius[3] = Math::Max(0.0f, Radius[3] - Math::Max(Edges[UIBottom], Edges[UILeft]));
    }

    void UIPlacement::FindRadii(const FUIElement& Element, EUIBoxArea Area, FVector2 Size, float (&Out)[4])
    {
        float Wanted[4];
        WantedRadii(Element, Wanted);
        if (Area == EUIBoxArea::Border || Area == EUIBoxArea::Margin)
        {
            FitRadii(Wanted, Size, Out);
            return;
        }
        float Outer[4];
        FitRadii(Wanted, Element.Box.BorderSize(), Outer);
        float Edges[4];
        for (int32 Side = 0; Side < 4; ++Side)
        {
            Edges[Side] = Element.Box.Border[Side] + (Area == EUIBoxArea::Content ? Element.Box.Padding[Side] : 0.0f);
        }
        ShrinkRadii(Outer, Edges);
        FitRadii(Outer, Size, Out);
    }

    void UIPlacement::SnapArea(const FUIElement& Element, EUIBoxArea Area, FVector2& OutCorner, FVector2& OutSize)
    {
        // The inner edges follow the padding, so that a border has the same width on both sides.
        const FVector2 Start = Element.Absolute + Element.Box.PaddingOffset();
        const FVector2 Corner = RoundBoth(Start);
        const FVector2 Padding = RoundBoth(Start + Element.Box.PaddingSize()) - Corner;
        const FUIBox& Box = Element.Box;
        switch (Area)
        {
        case EUIBoxArea::Border:
        case EUIBoxArea::Margin:
            OutCorner = Corner - Box.PaddingOffset();
            OutSize = Padding + Box.PaddingOffset() + FVector2(Box.Border[UIRight], Box.Border[UIBottom]);
            break;
        case EUIBoxArea::Content:
            OutCorner = Corner + FVector2(Box.Padding[UILeft], Box.Padding[UITop]);
            OutSize = Padding - FVector2(Box.Padding[UILeft] + Box.Padding[UIRight], Box.Padding[UITop] + Box.Padding[UIBottom]);
            break;
        default:
            OutCorner = Corner;
            OutSize = Padding;
            break;
        }
    }
}
