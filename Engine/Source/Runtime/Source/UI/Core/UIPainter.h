#pragma once

#include "UI/Core/UIPaint.h"

namespace Lumina
{
    struct FUIImage;

    // Part of an image file, either a named sprite or all of it.
    struct FUIPicture
    {
        // Null while the file is not loaded.
        const FUIImage* Image = nullptr;
        // In image pixels.
        FVector2        Corner{ 0.0f, 0.0f };
        FVector2        Size{ 0.0f, 0.0f };
        // Display pixels per image pixel before the density of the screen.
        float           Scale = 1.0f;
        bool            bSprite = false;

        // Takes a path relative to File when no sprite goes by that name.
        void Find(FUIElement& Element, FStringView Name, FName File);

        NODISCARD bool IsReady() const;
        NODISCARD FVector2 UV() const;
        NODISCARD FVector2 UVSize() const;
        NODISCARD FVector2 NaturalSize(float DpRatio) const;
    };

    // Turns what one element shows into quads, with every position measured from its border corner.
    class FUIPainter
    {
    public:

        FUIPainter(FUIElement& InElement, FUIPaintCache& InOut);

        // Everything the element draws, back to front.
        void PaintElement();

        void Fill(FVector2 Position, FVector2 Size, FUIColor Color);
        // UV and UVSize are shares of the image, where a negative size mirrors it and one above one repeats it.
        void Image(const FUIImage& Image, FVector2 Position, FVector2 Size, FVector2 UV, FVector2 UVSize, FUIColor Color);
        // Cuts the pictures added since First where they reach a rounded corner of the area.
        void RoundPictures(int32 First, FVector2 Position, FVector2 Size, const float (&Radius)[4]);
        NODISCARD int32 NumQuads() const { return Out.Quads.Num(); }
        // Draws a run from the pen on its baseline and returns how far the pen moved. Before is the character it continues from.
        float Text(FStringView Text, FVector2 Pen, FUIColor Color, uint32 Before = 0);
        // Where an area of the element is once aligned with whole pixels.
        void FindArea(EUIBoxArea Area, FVector2& OutPosition, FVector2& OutSize) const;

        FUIElement& Element;

    private:

        // One box of the element, which has several when it runs over more than one line.
        struct FPlate
        {
            const FUIBox* Box = nullptr;
            FVector2      Corner{ 0.0f, 0.0f };
            FVector2      Padding{ 0.0f, 0.0f };
        };

        FUIQuad& Add(EUIQuad Kind, FVector2 Position, FVector2 Size, uint32 Color, uint32 Picture = 0);
        void PaintShadows(const FPlate& Plate, bool bInset);
        void PaintBackground(const FPlate& Plate);
        void PaintDecorators(const FUIDecoratorList& List, EUIBoxArea DefaultArea);
        void PaintOutline(const FPlate& Plate);
        void PaintDecorator(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size, const float (&Radius)[4]);
        void PaintGradient(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size, const float (&Radius)[4]);
        void PaintNinePatch(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size);
        void PaintStrip(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size);
        void PaintTiledBox(const FUIDecorator& Decorator, FVector2 Position, FVector2 Size);
        void PaintTile(const FUIPicture& Picture, const FUIImageTile& Tile, EUIImageFlip Flip, FVector2 Position, FVector2 Size, FVector2 TileSize);
        void PaintText();
        void PaintCutLine(const FUITextLine& Line, float Room);

        FUIPaintCache& Out;
        // The corner of the element on the page in whole pixels, which is where pictures and glyphs stay sharp.
        FVector2       Snap{ 0.0f, 0.0f };
        float          Opacity = 1.0f;
    };
}
