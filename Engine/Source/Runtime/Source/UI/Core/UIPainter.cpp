#include "UIPainter.h"

#include <bit>

#include "UI/Core/UIContext.h"
#include "UI/Core/UIControl.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        // Past three deviations nothing is left of a blur, and one deviation is half of its radius.
        constexpr float kShadowReach = 1.5f;
        constexpr float kOverlineHeight = 1.1f;
        constexpr float kLineThroughHeight = 0.65f;

        FVector2 RoundPixels(FVector2 Value) { return FVector2(Math::Round(Value.x), Math::Round(Value.y)); }

        float SpreadRadius(float Radius, float Spread, bool bInset)
        {
            float Share = bInset ? -1.0f : 1.0f;
            if (Radius < Spread)
            {
                // Sharp corners stay sharp, and small ones round off slowly as the shadow grows.
                const float Missing = Radius / Spread - 1.0f;
                Share *= 1.0f + Missing * Missing * Missing;
            }
            return Math::Max(Radius + Share * Spread, 0.0f);
        }

        FVector4 ToVector(const float (&Values)[4]) { return FVector4(Values[0], Values[1], Values[2], Values[3]); }

        // Turns every position into a share of the line and fills in the ones left out.
        void ResolveStops(const TVector<FUIColorStop>& Stops, const FUIUnits& Units, float Length, float Soft, TVector<float, 16>& Out)
        {
            const int32 Num = Stops.Num();
            Out.SetNum(Num);
            const auto IsAuto = [&](int32 Index) { return Stops[Index].At.Unit == EUIUnit::None; };
            for (int32 Index = 0; Index < Num; ++Index)
            {
                const FUINumeric& At = Stops[Index].At;
                switch (At.Unit)
                {
                case EUIUnit::None:    Out[Index] = Index == 0 ? 0.0f : 1.0f; break;
                case EUIUnit::Percent: Out[Index] = At.Number * 0.01f; break;
                case EUIUnit::Rad:     Out[Index] = At.Number / Math::TwoPi<float>(); break;
                case EUIUnit::Deg:     Out[Index] = At.Number / 360.0f; break;
                default:               Out[Index] = Units.Length(At) / Length; break;
                }
            }
            for (int32 Index = 1; Index < Num; ++Index)
            {
                int32 End = Index;
                while (End < Num - 1 && IsAuto(End))
                {
                    ++End;
                }
                const float From = Out[Index - 1];
                const float To = Math::Max(Out[End], From);
                for (int32 Between = Index; Between <= End; ++Between)
                {
                    Out[Between] = From + (To - From) * float(Between - Index + 1) / float(End - Index + 1);
                }
                Index = End;
            }
            // Two stops in one place would alias, so the change is spread over a pixel.
            for (int32 Index = 1; Index < Num - 1; ++Index)
            {
                const float Before = Out[Index - 1];
                const float After = Out[Index + 1];
                if (Out[Index] - Before < Soft)
                {
                    Out[Index] = After - Before < 2.0f * Soft ? 0.5f * (After + Before) : Before + Soft;
                }
            }
        }

        // Where a gradient towards some sides or at an angle begins, and what brings a point onto its line.
        FVector4 LinearShape(const FUIDecorator& Decorator, FVector2 Size, float& OutLength)
        {
            float Angle = Decorator.Angle;
            FVector2 Line(0.0f, 0.0f);
            switch (Decorator.ToSides)
            {
            case 0: Line = FVector2(Math::Sin(Angle), -Math::Cos(Angle)); break;
            case 1: Line = FVector2(0.0f, -1.0f); break;
            case 2: Line = FVector2(1.0f, 0.0f); break;
            case 4: Line = FVector2(0.0f, 1.0f); break;
            case 8: Line = FVector2(-1.0f, 0.0f); break;
            default:
            {
                // The middle color runs through the two corners next to the one it goes to.
                Line = FVector2((Decorator.ToSides & 2) != 0 ? Size.y : -Size.y, (Decorator.ToSides & 4) != 0 ? Size.x : -Size.x);
                Line *= 1.0f / Math::Max(Math::Length(Line), FLT_EPSILON);
                break;
            }
            }
            OutLength = Math::Max(Math::Abs(Size.x * Line.x) + Math::Abs(Size.y * Line.y), FLT_EPSILON);
            const FVector2 Start = Size * 0.5f - Line * (0.5f * OutLength);
            return FVector4(Start.x, Start.y, Line.x / OutLength, Line.y / OutLength);
        }

        FVector2 RadialRadius(const FUIDecorator& Decorator, const FUIUnits& Units, FVector2 Size, FVector2 Center)
        {
            const FVector2 Rest = Size - Center;
            const FVector2 Near(Math::Abs(Math::Min(Center.x, Rest.x)), Math::Abs(Math::Min(Center.y, Rest.y)));
            const FVector2 Far(Math::Abs(Math::Max(Center.x, Rest.x)), Math::Abs(Math::Max(Center.y, Rest.y)));
            const auto Side = [&](FVector2 Reach, float Chosen) { return Decorator.bCircle ? FVector2(Chosen, Chosen) : Reach; };
            const auto Corner = [&](FVector2 Reach)
            {
                const float Whole = Math::Length(Reach);
                return Decorator.bCircle ? FVector2(Whole, Whole) : FVector2(Math::Max(Reach.x, 1.0f), Math::Max(Reach.y, 1.0f)) * Math::Sqrt(2.0f);
            };
            FVector2 Radius(0.0f, 0.0f);
            switch (Decorator.RadialSize)
            {
            case EUIRadialSize::ClosestSide:    Radius = Side(Near, Math::Min(Near.x, Near.y)); break;
            case EUIRadialSize::FarthestSide:   Radius = Side(Far, Math::Max(Far.x, Far.y)); break;
            case EUIRadialSize::ClosestCorner:  Radius = Corner(Near); break;
            case EUIRadialSize::FarthestCorner: Radius = Corner(Far); break;
            case EUIRadialSize::Explicit:
                Radius.x = Math::Abs(Units.Resolve(Decorator.Size[0], Size.x));
                Radius.y = Decorator.bCircle ? Radius.x : Math::Abs(Units.Resolve(Decorator.Size[1], Size.y));
                break;
            }
            return FVector2(Math::Max(Radius.x, 1.0f), Math::Max(Radius.y, 1.0f));
        }

        // Shares the room between two parts that do not both fit.
        void FitPair(float& First, float& Second, float Room)
        {
            const float Both = First + Second;
            if (Both > Room && Both > 0.0f)
            {
                First = Room * (First / Both);
                Second = Room - First;
            }
        }
    }

    // FUIPicture

    void FUIPicture::Find(FUIElement& Element, FStringView Name, FName File)
    {
        const FUISprite* Sprite = Element.Document->Styles ? Element.Document->Styles->FindSprite(FName(Name)) : nullptr;
        bSprite = Sprite != nullptr;
        Image = Element.Context.FindImage(Element, Sprite ? Sprite->Image : UIStyle::JoinPath(File, Name));
        Corner = Sprite ? FVector2(Sprite->X, Sprite->Y) : FVector2(0.0f, 0.0f);
        Size = Sprite ? FVector2(Sprite->Width, Sprite->Height) : Image ? Image->Size : FVector2(0.0f, 0.0f);
        Scale = Sprite ? Sprite->Scale : 1.0f;
    }

    bool FUIPicture::IsReady() const { return Image && Image->Size.x > 0.0f && Image->Size.y > 0.0f; }
    FVector2 FUIPicture::UV() const { return IsReady() ? Corner / Image->Size : FVector2(0.0f, 0.0f); }
    FVector2 FUIPicture::UVSize() const { return IsReady() ? Size / Image->Size : FVector2(1.0f, 1.0f); }
    FVector2 FUIPicture::NaturalSize(float DpRatio) const { return FVector2(Math::Abs(Size.x), Math::Abs(Size.y)) * (Scale * DpRatio); }

    // FUIPainter

    FUIPainter::FUIPainter(FUIElement& InElement, FUIPaintCache& InOut)
        : Element(InElement)
        , Out(InOut)
        , Snap(RoundPixels(InElement.Absolute))
        , Opacity((InElement.bText ? *InElement.Parent : InElement).Style.Ink.Opacity)
    {}

    FUIQuad& FUIPainter::Add(EUIQuad Kind, FVector2 Position, FVector2 Size, uint32 Color, uint32 Picture)
    {
        FUIQuad& Quad = Out.Quads.AddDefaultedGetRef();
        Quad.Position = Position;
        Quad.Size = Size;
        Quad.Color = Color;
        Quad.Source = FUIQuad::MakeSource(Kind, Picture);
        return Quad;
    }

    void FUIPainter::PaintElement()
    {
        Out.Quads.Reset();
        Out.Extras.Reset();
        Out.NumMasks = 0;
        if (Element.bText)
        {
            PaintText();
        }
        else
        {
            const FUIPaintStyle& Style = Element.Style.Paint;
            TVector<FPlate, 4> Plates;
            FPlate& Main = Plates.AddDefaultedGetRef();
            Main.Box = &Element.Box;
            FindArea(EUIBoxArea::Border, Main.Corner, Main.Padding);
            FindArea(EUIBoxArea::Padding, Main.Corner, Main.Padding);
            Main.Corner -= Element.Box.PaddingOffset();
            for (const FUIPlacedBox& Placed : Element.ExtraBoxes)
            {
                Plates.Add({ &Placed.Box, RoundPixels(Placed.Offset), Placed.Box.PaddingSize() });
            }
            for (const FPlate& Plate : Plates)
            {
                PaintShadows(Plate, false);
                PaintBackground(Plate);
                PaintShadows(Plate, true);
            }
            if (Style.Decorators)
            {
                PaintDecorators(*Style.Decorators, EUIBoxArea::Padding);
            }
            if (Element.Control)
            {
                Element.Control->Paint(*this);
            }
            for (int32 Index = 0; Style.OutlineWidth > 0.0f && Index < Plates.Num(); ++Index)
            {
                PaintOutline(Plates[Index]);
            }
        }
        const int32 NumShown = Out.Quads.Num();
        Out.Bounds = NumShown > 0 ? FVector4(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX) : FVector4(0.0f, 0.0f, 0.0f, 0.0f);
        for (const FUIQuad& Quad : Out.Quads)
        {
            Out.Bounds.x = Math::Min(Out.Bounds.x, Quad.Position.x);
            Out.Bounds.y = Math::Min(Out.Bounds.y, Quad.Position.y);
            Out.Bounds.z = Math::Max(Out.Bounds.z, Quad.Position.x + Quad.Size.x);
            Out.Bounds.w = Math::Max(Out.Bounds.w, Quad.Position.y + Quad.Size.y);
        }
        if (!Element.bText && Element.Style.Paint.MaskImage)
        {
            PaintDecorators(*Element.Style.Paint.MaskImage, EUIBoxArea::Border);
            Out.NumMasks = Out.Quads.Num() - NumShown;
        }
    }

    void FUIPainter::FindArea(EUIBoxArea Area, FVector2& OutPosition, FVector2& OutSize) const
    {
        UIPlacement::SnapArea(Element, Area, OutPosition, OutSize);
        OutPosition -= Snap;
    }

    void FUIPainter::Fill(FVector2 Position, FVector2 Size, FUIColor Color)
    {
        const FVector2 From = RoundPixels(Position);
        const FVector2 To = RoundPixels(Position + Size);
        if (Color.A > 0 && To.x > From.x && To.y > From.y)
        {
            Add(EUIQuad::Fill, From, To - From, Color.Premultiplied(Opacity).Packed());
        }
    }

    void FUIPainter::Image(const FUIImage& Image, FVector2 Position, FVector2 Size, FVector2 UV, FVector2 UVSize, FUIColor Color)
    {
        const FVector2 From = RoundPixels(Position);
        const FVector2 To = RoundPixels(Position + Size);
        if (Image.Size.x <= 0.0f || Color.A == 0 || To.x <= From.x || To.y <= From.y)
        {
            return;
        }
        const FUIImage* Shown = &Image;
        if (Image.bDrawing)
        {
            const FVector2 Share(Math::Max(Math::Abs(UVSize.x), FLT_EPSILON), Math::Max(Math::Abs(UVSize.y), FLT_EPSILON));
            Shown = Element.Context.FindImage(Element, FUIResources::SizedPath(Image.Path, (To - From) * Out.Detail / Share));
            if (!Shown || Shown->Size.x <= 0.0f)
            {
                return;
            }
        }
        FUIQuad& Quad = Add(EUIQuad::Image, From, To - From, Color.Premultiplied(Opacity).Packed(), Shown->Index);
        Quad.UV = UV;
        Quad.UVSize = UVSize;
    }

    void FUIPainter::RoundPictures(int32 First, FVector2 Position, FVector2 Size, const float (&Radius)[4])
    {
        constexpr FVector2 kCorners[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
        for (int32 Index = First; Index < Out.Quads.Num(); ++Index)
        {
            FUIQuad& Quad = Out.Quads[Index];
            for (int32 Corner = 0; Corner < 4; ++Corner)
            {
                const FVector2 Away = Math::Abs(Quad.Position + Quad.Size * kCorners[Corner] - Position - Size * kCorners[Corner]);
                if (Away.x < 1.0f && Away.y < 1.0f)
                {
                    Quad.SetRadius(Corner, Math::Min(Radius[Corner], 0.5f * Math::Min(Quad.Size.x, Quad.Size.y)));
                }
            }
        }
    }

    // Boxes

    void FUIPainter::PaintShadows(const FPlate& Plate, bool bInset)
    {
        const FUIBoxShadowList* List = Element.Style.Paint.BoxShadow.Get();
        if (!List)
        {
            return;
        }
        const FUIUnits Units = Element.Units();
        const FUIBox& Box = *Plate.Box;
        const FVector2 Whole = Plate.Padding + FVector2(Box.Border[UILeft] + Box.Border[UIRight], Box.Border[UITop] + Box.Border[UIBottom]);
        float Radii[4];
        UIPlacement::WantedRadii(Element, Radii);
        float Corners[4];
        UIPlacement::FitRadii(Radii, Whole, Corners);
        if (bInset)
        {
            UIPlacement::ShrinkRadii(Corners, Box.Border);
        }
        const FVector2 Corner = bInset ? Plate.Corner + Box.PaddingOffset() : Plate.Corner;
        const FVector2 Size = bInset ? Plate.Padding : Whole;
        // The first one written is the frontmost.
        for (int32 Index = List->Shadows.Num() - 1; Index >= 0; --Index)
        {
            const FUIBoxShadow& Shadow = List->Shadows[Index];
            if (Shadow.bInset != bInset || Shadow.Color.A == 0)
            {
                continue;
            }
            const float Blur = Units.Length(Shadow.Blur);
            const float Spread = Units.Length(Shadow.Spread);
            const float Grown = bInset ? -Spread : Spread;
            const FVector2 Offset(Units.Length(Shadow.OffsetX), Units.Length(Shadow.OffsetY));
            const FVector2 ShapeCorner = Corner + Offset - FVector2(Grown, Grown);
            const FVector2 ShapeSize(Math::Max(Size.x + 2.0f * Grown, 0.001f), Math::Max(Size.y + 2.0f * Grown, 0.001f));
            float Wanted[4];
            for (int32 Side = 0; Side < 4; ++Side)
            {
                Wanted[Side] = SpreadRadius(Radii[Side], Spread, bInset);
            }
            float Rounding[4];
            UIPlacement::FitRadii(Wanted, ShapeSize, Rounding);

            const float Reach = kShadowReach * Blur;
            const FVector2 From = bInset ? Corner : FVector2(std::floor(ShapeCorner.x - Reach), std::floor(ShapeCorner.y - Reach));
            const FVector2 To = bInset ? Corner + Size : FVector2(std::ceil(ShapeCorner.x + ShapeSize.x + Reach), std::ceil(ShapeCorner.y + ShapeSize.y + Reach));
            FUIQuad& Quad = Add(EUIQuad::Shadow, From, To - From, Shadow.Color.Premultiplied(Opacity).Packed());
            Quad.Extra = uint32(Out.Extras.Num()) + 1;
            Out.Extras.Add(FVector4(ShapeCorner.x - From.x, ShapeCorner.y - From.y, ShapeSize.x, ShapeSize.y));
            Out.Extras.Add(ToVector(Rounding));
            Out.Extras.Add(FVector4(0.5f * Blur, bInset ? 1.0f : 0.0f, 0.0f, 0.0f));
            // Nothing shows beneath the element itself, so that a see-through box has no dark middle.
            Out.Extras.Add(FVector4(Corner.x - From.x, Corner.y - From.y, Size.x, Size.y));
            Out.Extras.Add(ToVector(Corners));
        }
    }

    void FUIPainter::PaintBackground(const FPlate& Plate)
    {
        const FUIPaintStyle& Style = Element.Style.Paint;
        const FUIBox& Box = *Plate.Box;
        const FVector2 Whole = Plate.Padding + FVector2(Box.Border[UILeft] + Box.Border[UIRight], Box.Border[UITop] + Box.Border[UIBottom]);
        bool bBorder = false;
        for (int32 Side = 0; Side < 4; ++Side)
        {
            bBorder |= Box.Border[Side] > 0.0f && Style.BorderColor[Side].A > 0;
        }
        float Radii[4];
        UIPlacement::WantedRadii(Element, Radii);
        float Corners[4];
        UIPlacement::FitRadii(Radii, Whole, Corners);
        const uint32 Background = Style.Background.Premultiplied(Opacity).Packed();
        FUIQuad* Quad = nullptr;
        if (bBorder)
        {
            // One quad draws both, so that no seam shows between them.
            Quad = &Add(EUIQuad::Border, Plate.Corner, Whole, Background);
            Quad->Extra = uint32(Out.Extras.Num()) + 1;
            Out.Extras.Add(ToVector(Box.Border));
            float Colors[4];
            for (int32 Side = 0; Side < 4; ++Side)
            {
                Colors[Side] = std::bit_cast<float>(Style.BorderColor[Side].Premultiplied(Opacity).Packed());
            }
            Out.Extras.Add(ToVector(Colors));
        }
        else if (Style.Background.A > 0 && Plate.Padding.x > 0.0f && Plate.Padding.y > 0.0f)
        {
            UIPlacement::ShrinkRadii(Corners, Box.Border);
            Quad = &Add(EUIQuad::Fill, Plate.Corner + Box.PaddingOffset(), Plate.Padding, Background);
        }
        for (int32 Corner = 0; Quad && Corner < 4; ++Corner)
        {
            Quad->SetRadius(Corner, Corners[Corner]);
        }
    }

    void FUIPainter::PaintOutline(const FPlate& Plate)
    {
        const FUIPaintStyle& Style = Element.Style.Paint;
        const FUIColor Color = Style.bOutlineInColor ? Element.Style.Ink.Color : Style.OutlineColor;
        const FUIBox& Box = *Plate.Box;
        const float Grown = Style.OutlineWidth + Style.OutlineOffset;
        const FVector2 Size = Plate.Padding + FVector2(Box.Border[UILeft] + Box.Border[UIRight] + 2.0f * Grown, Box.Border[UITop] + Box.Border[UIBottom] + 2.0f * Grown);
        if (Color.A == 0 || Size.x <= 0.0f || Size.y <= 0.0f)
        {
            return;
        }
        float Radii[4];
        UIPlacement::WantedRadii(Element, Radii);
        for (float& Radius : Radii)
        {
            Radius = SpreadRadius(Radius, Grown, false);
        }
        float Corners[4];
        UIPlacement::FitRadii(Radii, Size, Corners);
        FUIQuad& Quad = Add(EUIQuad::Border, Plate.Corner - FVector2(Grown, Grown), Size, 0);
        Quad.Extra = uint32(Out.Extras.Num()) + 1;
        const float Side = std::bit_cast<float>(Color.Premultiplied(Opacity).Packed());
        Out.Extras.Add(FVector4(Style.OutlineWidth, Style.OutlineWidth, Style.OutlineWidth, Style.OutlineWidth));
        Out.Extras.Add(FVector4(Side, Side, Side, Side));
        for (int32 Corner = 0; Corner < 4; ++Corner)
        {
            Quad.SetRadius(Corner, Corners[Corner]);
        }
    }

    // Decorators

    void FUIPainter::PaintDecorators(const FUIDecoratorList& List, EUIBoxArea DefaultArea)
    {
        // The first one written is the frontmost.
        for (int32 Index = List.Decorators.Num() - 1; Index >= 0; --Index)
        {
            const FUIDecorator& Written = List.Decorators[Index];
            const FUIDecorator* Decorator = &Written;
            if (Written.Kind == EUIDecorator::Named)
            {
                Decorator = Element.Document->Styles ? Element.Document->Styles->FindDecorator(Written.Name) : nullptr;
                if (!Decorator || Decorator->Kind == EUIDecorator::Named)
                {
                    continue;
                }
            }
            const EUIBoxArea Area = Written.Area == EUIBoxArea::Auto ? DefaultArea : Written.Area;
            FVector2 Position;
            FVector2 Size;
            FindArea(Area, Position, Size);
            if (Size.x <= 0.0f || Size.y <= 0.0f)
            {
                continue;
            }
            float Corners[4];
            UIPlacement::FindRadii(Element, Area, Size, Corners);
            PaintDecorator(*Decorator, Position, Size, Corners);
        }
    }

    void FUIPainter::PaintDecorator(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size, const float (&Radius)[4])
    {
        switch (Decorator.Kind)
        {
        case EUIDecorator::Image:
        {
            const FUIImageTile& Tile = Decorator.Tiles[0];
            FUIPicture Picture;
            Picture.Find(Element, *Tile.Source, Decorator.File);
            const int32 First = NumQuads();
            PaintTile(Picture, Tile, Tile.Flip, Position, Size, Picture.NaturalSize(Element.Context.DpRatio));
            RoundPictures(First, Position, Size, Radius);
            break;
        }
        case EUIDecorator::NinePatch: PaintNinePatch(Decorator, Position, Size); break;
        case EUIDecorator::TiledHorizontal:
        case EUIDecorator::TiledVertical: PaintStrip(Decorator, Position, Size); break;
        case EUIDecorator::TiledBox: PaintTiledBox(Decorator, Position, Size); break;
        case EUIDecorator::StraightGradient:
        case EUIDecorator::LinearGradient:
        case EUIDecorator::RadialGradient:
        case EUIDecorator::ConicGradient: PaintGradient(Decorator, Position, Size, Radius); break;
        case EUIDecorator::Text:
            if (const FUIFont* Font = Element.Font)
            {
                const FUIUnits Units = Element.Units();
                const FVector2 Room = Size - FVector2(float(Font->Measure(Decorator.Text, Element.Style.Font)), Font->Ascent + Font->Descent);
                const FVector2 Pen = Position + FVector2(Units.Resolve(Decorator.Center[0], Room.x), Font->Ascent + Units.Resolve(Decorator.Center[1], Room.y));
                Text(Decorator.Text, Pen, Decorator.bInheritColor ? Element.Style.Ink.Color : Decorator.Color);
            }
            break;
        case EUIDecorator::Named: break;
        }
    }

    void FUIPainter::PaintGradient(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size, const float (&Radius)[4])
    {
        if (Decorator.Stops.IsEmpty())
        {
            return;
        }
        const FUIUnits Units = Element.Units();
        const FVector2 Center(Units.Resolve(Decorator.Center[0], Size.x), Units.Resolve(Decorator.Center[1], Size.y));
        EUIQuad Kind = EUIQuad::Linear;
        FVector4 Shape;
        float Length = 1.0f;
        float Soft = 0.0f;
        switch (Decorator.Kind)
        {
        case EUIDecorator::StraightGradient:
            Shape = Decorator.bVertical ? FVector4(0.0f, 0.0f, 0.0f, 1.0f / Size.y) : FVector4(0.0f, 0.0f, 1.0f / Size.x, 0.0f);
            break;
        case EUIDecorator::RadialGradient:
        {
            Kind = EUIQuad::Radial;
            const FVector2 Reach = RadialRadius(Decorator, Units, Size, Center);
            Shape = FVector4(Center.x, Center.y, 1.0f / Reach.x, 1.0f / Reach.y);
            Length = Reach.x;
            Soft = 1.0f / Math::Min(Reach.x, Reach.y);
            break;
        }
        case EUIDecorator::ConicGradient:
            Kind = EUIQuad::Conic;
            Shape = FVector4(Math::Round(Center.x), Math::Round(Center.y), Math::Sin(Decorator.Angle), -Math::Cos(Decorator.Angle));
            break;
        default:
            Shape = LinearShape(Decorator, Size, Length);
            Soft = 1.0f / Length;
            break;
        }
        TVector<float, 16> Stops;
        ResolveStops(Decorator.Stops, Units, Length, Soft, Stops);

        FUIQuad& Quad = Add(Kind, Position, Size, UIColors::White.Premultiplied(Opacity).Packed());
        for (int32 Corner = 0; Corner < 4; ++Corner)
        {
            Quad.SetRadius(Corner, Radius[Corner]);
        }
        Quad.Extra = uint32(Out.Extras.Num()) + 1;
        Out.Extras.Add(Shape);
        Out.Extras.Add(FVector4(float(Stops.Num()), Decorator.bRepeating ? 1.0f : 0.0f, Stops[0], Stops.Last()));
        // Two stops share one value, each as its packed color and its place.
        for (int32 Index = 0; Index < Stops.Num(); Index += 2)
        {
            const int32 Other = Math::Min(Index + 1, Stops.Num() - 1);
            const auto Color = [&](int32 Stop) { return std::bit_cast<float>(Decorator.Stops[Stop].Color.Premultiplied(1.0f).Packed()); };
            Out.Extras.Add(FVector4(Color(Index), Stops[Index], Color(Other), Stops[Other]));
        }
    }

    void FUIPainter::PaintTile(const FUIPicture& Picture, const FUIImageTile& Tile, EUIImageFlip Flip, FVector2 Position, FVector2 Size, FVector2 TileSize)
    {
        if (!Picture.IsReady() || Size.x <= 0.0f || Size.y <= 0.0f || TileSize.x <= 0.0f || TileSize.y <= 0.0f)
        {
            return;
        }
        FVector2 From = Picture.UV();
        FVector2 To = From + Picture.UVSize();
        if (Flip == EUIImageFlip::Horizontal || Flip == EUIImageFlip::Both)
        {
            std::swap(From.x, To.x);
        }
        if (Flip == EUIImageFlip::Vertical || Flip == EUIImageFlip::Both)
        {
            std::swap(From.y, To.y);
        }

        const FVector2 Share = Size / TileSize;
        FVector2 Shown = Size;
        FVector2 Repeats(1.0f, 1.0f);
        bool bAligned = true;
        switch (Tile.Fit)
        {
        case EUIImageFit::Fill:      bAligned = false; break;
        case EUIImageFit::Contain:   Shown = TileSize * Math::Min(Share.x, Share.y); break;
        case EUIImageFit::Cover:     Shown = TileSize * Math::Max(Share.x, Share.y); break;
        case EUIImageFit::ScaleNone: Shown = TileSize; break;
        case EUIImageFit::ScaleDown: Shown = TileSize * Math::Min(1.0f, Math::Min(Share.x, Share.y)); break;
        case EUIImageFit::Repeat:    Repeats = Share; bAligned = false; break;
        case EUIImageFit::RepeatX:   Shown.y = TileSize.y; Repeats.x = Share.x; break;
        case EUIImageFit::RepeatY:   Shown.x = TileSize.x; Repeats.y = Share.y; break;
        }

        FVector2 Offset(0.0f, 0.0f);
        if (bAligned)
        {
            const FUIUnits Units = Element.Units();
            for (int32 Axis = 0; Axis < 2; ++Axis)
            {
                float& Start = Offset[Axis];
                float& Extent = Shown[Axis];
                Start = Math::Round(Units.Resolve(Tile.Align[Axis], Size[Axis] - Extent));
                // Whatever sticks out of the surface is cut from the image instead.
                const float Before = Math::Max(-Start, 0.0f);
                const float After = Math::Max(Start + Extent - Size[Axis], 0.0f);
                const float Span = (To[Axis] - From[Axis]) / Extent;
                From[Axis] += Before * Span;
                To[Axis] -= After * Span;
                Extent -= Before + After;
                Start += Before;
            }
        }
        Image(*Picture.Image, Position + Offset, Shown, From * Repeats, (To - From) * Repeats, Element.Style.Paint.ImageColor);
    }

    void FUIPainter::PaintNinePatch(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size)
    {
        FUIPicture Outer;
        FUIPicture Inner;
        Outer.Find(Element, *Decorator.Tiles[0].Source, Decorator.File);
        Inner.Find(Element, *Decorator.Inner, Decorator.File);
        if (!Outer.IsReady() || !Outer.bSprite || !Inner.bSprite || Inner.Image != Outer.Image)
        {
            return;
        }
        const FUIUnits Units = Element.Units();
        const FVector2 InnerEnd = Inner.Corner + Inner.Size;
        const FVector2 OuterEnd = Outer.Corner + Outer.Size;
        // Sizes of the edges in image pixels, then on the page.
        const float Cut[4] = { Inner.Corner.y - Outer.Corner.y, OuterEnd.x - InnerEnd.x, OuterEnd.y - InnerEnd.y, Inner.Corner.x - Outer.Corner.x };
        const bool bSized = Decorator.Edges[0].Number != 0.0f || Decorator.Edges[1].Number != 0.0f || Decorator.Edges[2].Number != 0.0f || Decorator.Edges[3].Number != 0.0f;
        float Edge[4];
        for (int32 Side = 0; Side < 4; ++Side)
        {
            const float Natural = Cut[Side] * Outer.Scale * Units.DpRatio;
            const FUINumeric& Given = Decorator.Edges[Side];
            Edge[Side] = !bSized ? Natural : Given.Unit == EUIUnit::Number ? Given.Number * Natural : Units.Resolve(Given, Natural);
        }
        FVector2 At[4] = { FVector2(0.0f, 0.0f), FVector2(Edge[UILeft], Edge[UITop]), Size - FVector2(Edge[UIRight], Edge[UIBottom]), Size };
        const float CutStart[2] = { Cut[UILeft], Cut[UITop] };
        const float CutEnd[2] = { Cut[UIRight], Cut[UIBottom] };
        for (int32 Axis = 0; Axis < 2; ++Axis)
        {
            if (At[2][Axis] < At[1][Axis])
            {
                At[1][Axis] = At[2][Axis] = Size[Axis] * CutStart[Axis] / Math::Max(CutStart[Axis] + CutEnd[Axis], FLT_EPSILON);
            }
        }
        const FVector2 Place[4] = { Outer.Corner / Outer.Image->Size, Inner.Corner / Outer.Image->Size, InnerEnd / Outer.Image->Size, OuterEnd / Outer.Image->Size };
        for (int32 Row = 0; Row < 3; ++Row)
        {
            for (int32 Column = 0; Column < 3; ++Column)
            {
                const FVector2 From(At[Column].x, At[Row].y);
                const FVector2 To(At[Column + 1].x, At[Row + 1].y);
                const FVector2 UV(Place[Column].x, Place[Row].y);
                Image(*Outer.Image, Position + From, To - From, UV, FVector2(Place[Column + 1].x, Place[Row + 1].y) - UV, Element.Style.Paint.ImageColor);
            }
        }
    }

    void FUIPainter::PaintStrip(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size)
    {
        const bool bVertical = Decorator.Kind == EUIDecorator::TiledVertical;
        const int32 Along = bVertical ? 1 : 0;
        const int32 Across = 1 - Along;
        const EUIImageFlip Mirrored = bVertical ? EUIImageFlip::Vertical : EUIImageFlip::Horizontal;
        const FUIImageTile* Tiles[3] = { &Decorator.Tiles[0], &Decorator.Tiles[1], &Decorator.Tiles[2] };
        EUIImageFlip Flips[3] = { Tiles[0]->Flip, Tiles[1]->Flip, Tiles[2]->Flip };
        // An end that was left out mirrors the other one.
        for (const int32 End : { 0, 2 })
        {
            if (Tiles[End]->Source.IsNone())
            {
                Tiles[End] = Tiles[2 - End];
                Flips[End] = Mirrored;
            }
        }
        FUIPicture Pictures[3];
        FVector2 Sizes[3];
        for (int32 Index = 0; Index < 3; ++Index)
        {
            if (Tiles[Index]->Source.IsNone())
            {
                return;
            }
            Pictures[Index].Find(Element, *Tiles[Index]->Source, Decorator.File);
            Sizes[Index] = Pictures[Index].NaturalSize(Element.Context.DpRatio);
            if (Sizes[Index][Across] > 0.0f)
            {
                Sizes[Index][Along] *= Size[Across] / Sizes[Index][Across];
                Sizes[Index][Across] = Size[Across];
            }
        }
        float First = Math::Round(Sizes[0][Along]);
        float Last = Math::Round(Sizes[2][Along]);
        FitPair(First, Last, Size[Along]);
        const float Starts[3] = { 0.0f, First, Size[Along] - Last };
        const float Extents[3] = { First, Size[Along] - First - Last, Last };
        for (int32 Index = 0; Index < 3; ++Index)
        {
            FVector2 Corner = Position;
            FVector2 Surface = Size;
            Corner[Along] += Starts[Index];
            Surface[Along] = Extents[Index];
            PaintTile(Pictures[Index], *Tiles[Index], Flips[Index], Corner, Surface, Sizes[Index]);
        }
    }

    void FUIPainter::PaintTiledBox(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size)
    {
        constexpr int32 kTop = 1, kLeft = 3, kRight = 5, kBottom = 7;
        const FUIImageTile* Tiles[9];
        EUIImageFlip Flips[9];
        for (int32 Index = 0; Index < 9; ++Index)
        {
            Tiles[Index] = &Decorator.Tiles[Index];
            Flips[Index] = Tiles[Index]->Flip;
        }
        // An edge that was left out mirrors the one across from it.
        for (const int32 Edge : { kTop, kLeft, kRight, kBottom })
        {
            if (Tiles[Edge]->Source.IsNone())
            {
                Tiles[Edge] = Tiles[8 - Edge];
                Flips[Edge] = Edge == kTop || Edge == kBottom ? EUIImageFlip::Vertical : EUIImageFlip::Horizontal;
            }
        }
        FUIPicture Pictures[9];
        FVector2 Natural[9];
        FVector2 Sizes[9];
        for (int32 Index = 0; Index < 9; ++Index)
        {
            if (Tiles[Index]->Source.IsNone())
            {
                return;
            }
            Pictures[Index].Find(Element, *Tiles[Index]->Source, Decorator.File);
            Sizes[Index] = Natural[Index] = Pictures[Index].NaturalSize(Element.Context.DpRatio);
        }
        // Corners that do not fit shrink, and the edges they line up with shrink along.
        const auto Fit = [&](int32 Axis, int32 First, int32 FirstEdge, int32 Second, int32 SecondEdge)
        {
            FitPair(Sizes[First][Axis], Sizes[Second][Axis], Size[Axis]);
            Sizes[FirstEdge][Axis] = Natural[First][Axis] == Natural[FirstEdge][Axis] ? Sizes[First][Axis] : Sizes[FirstEdge][Axis];
            Sizes[SecondEdge][Axis] = Natural[Second][Axis] == Natural[SecondEdge][Axis] ? Sizes[Second][Axis] : Sizes[SecondEdge][Axis];
        };
        Fit(0, 0, kLeft, 2, kRight);
        Fit(0, 6, kLeft, 8, kRight);
        Fit(1, 0, kTop, 6, kBottom);
        Fit(1, 2, kTop, 8, kBottom);

        const auto Paint = [&](int32 Index, FVector2 From, FVector2 To) { PaintTile(Pictures[Index], *Tiles[Index], Flips[Index], Position + From, To - From, Sizes[Index]); };
        Paint(0, FVector2(0.0f, 0.0f), Sizes[0]);
        Paint(kTop, FVector2(Sizes[0].x, 0.0f), FVector2(Size.x - Sizes[2].x, Sizes[kTop].y));
        Paint(2, FVector2(Size.x - Sizes[2].x, 0.0f), FVector2(Size.x, Sizes[2].y));
        Paint(kLeft, FVector2(0.0f, Sizes[0].y), FVector2(Sizes[kLeft].x, Size.y - Sizes[6].y));
        Paint(4, FVector2(Sizes[kLeft].x, Sizes[kTop].y), FVector2(Size.x - Sizes[kRight].x, Size.y - Sizes[kBottom].y));
        Paint(kRight, FVector2(Size.x - Sizes[kRight].x, Sizes[2].y), FVector2(Size.x, Size.y - Sizes[8].y));
        Paint(6, FVector2(0.0f, Size.y - Sizes[6].y), FVector2(Sizes[6].x, Size.y));
        Paint(kBottom, FVector2(Sizes[6].x, Size.y - Sizes[kBottom].y), FVector2(Size.x - Sizes[8].x, Size.y));
        Paint(8, Size - Sizes[8], Size);
    }

    // Text

    float FUIPainter::Text(FStringView Text, FVector2 Pen, FUIColor Color, uint32 Before)
    {
        const FUIElement& Styled = Element.bText ? *Element.Parent : Element;
        const FUIFont* Font = Styled.Font;
        if (!Font)
        {
            return 0.0f;
        }
        struct FPlaced
        {
            uint32 Codepoint = 0;
            float  X = 0.0f;
        };
        TVector<FPlaced, 64> Placed;
        const int32 Width = Font->ForEachCharacter(Text, Styled.Style.Font, Before, [&](uint32 Codepoint, int32 X) { Placed.Add({ Codepoint, float(X) }); });

        constexpr float kTexel = 1.0f / float(FUIGlyphAtlas::kPageSize);
        // Letters are made as large as they show, and laid out as if they were not.
        const FUIFont& Drawn = Font->Scaled(Out.Detail);
        const float Ratio = float(Drawn.Size) / float(Font->Size);
        const auto Draw = [&](FUIGlyphLook Look, FVector2 Offset, FUIColor Ink, bool bOwnColors)
        {
            if (Ink.A == 0)
            {
                return;
            }
            const uint32 Packed = Ink.Premultiplied(Opacity).Packed();
            for (const FPlaced& Character : Placed)
            {
                FUIGlyph Glyph;
                if (!Drawn.FindGlyph(Character.Codepoint, Look, Glyph))
                {
                    continue;
                }
                const FVector2 Pixels(float(Glyph.Width), float(Glyph.Height));
                const FVector2 Corner = RoundPixels((Pen + Offset + FVector2(Character.X, 0.0f)) * Ratio + FVector2(float(Glyph.OffsetX), float(Glyph.OffsetY))) / Ratio;
                if (Glyph.bColored)
                {
                    if (const FUIImage* Picture = Element.Context.FindImage(Element, FUIResources::GlyphPath(Glyph.Page)); Picture && Picture->Size.x > 0.0f)
                    {
                        const uint32 Tint = bOwnColors ? FUIColor{ 255, 255, 255, Ink.A }.Premultiplied(Opacity).Packed() : Packed;
                        Add(EUIQuad::Image, Corner, Pixels / Ratio, Tint, Picture->Index);
                    }
                    continue;
                }
                FUIQuad& Quad = Add(EUIQuad::Glyph, Corner, Pixels / Ratio, Packed, Glyph.Page);
                Quad.UV = FVector2(float(Glyph.X), float(Glyph.Y)) * kTexel;
                Quad.UVSize = Pixels * kTexel;
            }
        };

        if (const FUIFontEffectList* Effects = Styled.Style.Ink.FontEffects.Get())
        {
            const FUIUnits Units = Styled.Units();
            const auto Pixels = [&](const FUINumeric& Length) { return uint8(Math::Clamp(Units.Length(Length) * Ratio + 0.5f, 0.0f, 255.0f)); };
            for (const FUIFontEffect& Effect : Effects->Effects)
            {
                FUIGlyphLook Look;
                Look.Outline = Effect.Kind == EUIFontEffect::Outline || Effect.Kind == EUIFontEffect::Glow ? Pixels(Effect.Width) : uint8(0);
                Look.Blur = Effect.Kind == EUIFontEffect::Glow ? Pixels(Effect.Blur) : Effect.Kind == EUIFontEffect::Blur ? Pixels(Effect.Width) : uint8(0);
                Draw(Look, FVector2(Units.Length(Effect.OffsetX), Units.Length(Effect.OffsetY)), Effect.Color, false);
            }
        }
        Draw(FUIGlyphLook(), FVector2(0.0f, 0.0f), Color, true);
        return float(Width);
    }

    void FUIPainter::PaintText()
    {
        const FUIElement& Around = *Element.Parent;
        const FUIFont* Font = Around.Font;
        if (!Font)
        {
            return;
        }
        const FUIInkStyle& Ink = Around.Style.Ink;
        const FUIPaintStyle& Style = Around.Style.Paint;
        float Limit = FLT_MAX;
        if ((Style.bEllipsis || !Style.OverflowText.IsNone()) && Around.Style.Box.IsScrollContainer())
        {
            FVector2 Corner;
            FVector2 Size;
            UIPlacement::SnapArea(Around, EUIBoxArea::Padding, Corner, Size);
            Limit = Corner.x + Size.x - Element.Absolute.x;
        }
        for (const FUITextLine& Line : Element.Lines)
        {
            if (Line.Position.x + Line.Width > Limit)
            {
                PaintCutLine(Line, Limit - Line.Position.x);
                continue;
            }
            Text(Line.Text, Line.Position, Ink.Color);
            float Offset = 0.0f;
            switch (Ink.Decoration)
            {
            case EUITextDecoration::Underline:   Offset = Font->UnderlinePosition; break;
            case EUITextDecoration::Overline:    Offset = -kOverlineHeight * Font->Ascent; break;
            case EUITextDecoration::LineThrough: Offset = -kLineThroughHeight * Font->XHeight; break;
            case EUITextDecoration::None:        continue;
            }
            Fill(RoundPixels(Line.Position + FVector2(0.0f, Offset)), FVector2(Line.Width, Math::Max(1.0f, Math::Round(Font->UnderlineThickness))), Ink.Color);
        }
    }

    void FUIPainter::PaintCutLine(const FUITextLine& Line, float Room)
    {
        const FUIElement& Around = *Element.Parent;
        const FName Written = Around.Style.Paint.OverflowText;
        const FStringView Mark = !Written.IsNone() ? FStringView(*Written) : Around.Font->bHasEllipsis ? FStringView("\xE2\x80\xA6") : FStringView("...");
        const FUIFontStyle& Style = Around.Style.Font;
        const float Kept = Room - float(Around.Font->Measure(Mark, Style));
        const FStringView Whole(Line.Text);
        FStringView Shown;
        for (int32 At = 0; At < Whole.Len();)
        {
            std::ignore = DecodeUTF8Codepoint(Whole, At);
            const FStringView Longer = Whole.Left(At);
            // The first character always stays, however narrow the room is.
            if (!Shown.IsEmpty() && float(Around.Font->Measure(Longer, Style)) > Kept)
            {
                break;
            }
            Shown = Longer;
        }
        FString Cut(Shown);
        Cut.Append(Mark);
        Text(Cut, Line.Position, Around.Style.Ink.Color);
    }
}
