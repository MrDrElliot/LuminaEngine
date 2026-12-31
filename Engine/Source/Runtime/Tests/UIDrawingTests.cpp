#include <gtest/gtest.h>

#include "UI/Core/UIDrawing.h"

using namespace Lumina;

namespace
{
    // One drawing in pixels, whose colors are read as red, green, blue and alpha.
    struct FDrawnShapes
    {
        TVector<FUIDiagnostic> Problems;
        TVector<uint8>         Pixels;
        FVector2               Size{ 0.0f, 0.0f };
        int32                  Width = 0;

        explicit FDrawnShapes(FStringView Shapes, uint32 Side = 16, FStringView Attributes = "viewBox='0 0 16 16'", bool bCropped = false)
        {
            const TSharedPtr<const FUIDrawing> Drawing = FUIDrawing::Parse(Format("<svg {}>{}</svg>", Attributes, Shapes), "Test.svg", Problems);
            if (Drawing)
            {
                Width = int32(Side);
                Size = Drawing->GetSize(bCropped);
                Drawing->Draw(FUIntVector2(Side, Side), bCropped, Pixels);
            }
        }

        uint32 At(int32 X, int32 Y) const
        {
            const uint8* Pixel = Pixels.GetData() + (Y * Width + X) * 4;
            return uint32(Pixel[0]) << 24 | uint32(Pixel[1]) << 16 | uint32(Pixel[2]) << 8 | uint32(Pixel[3]);
        }

        // How much of the picture is painted, in pixels.
        float Covered() const
        {
            float Sum = 0.0f;
            for (int32 Index = 3; Index < Pixels.Num(); Index += 4)
            {
                Sum += float(Pixels[Index]) / 255.0f;
            }
            return Sum;
        }
    };

    constexpr uint32 kRed = 0xFF0000FF;
    constexpr uint32 kBlue = 0x0000FFFF;
}

TEST(UIDrawing, ShapesFillTheirArea)
{
    const FDrawnShapes Rect("<rect x='2' y='3' width='10' height='4' fill='red'/>");
    EXPECT_EQ(Rect.At(2, 3), kRed);
    EXPECT_EQ(Rect.At(11, 6), kRed);
    EXPECT_EQ(Rect.At(1, 3), 0u);
    EXPECT_EQ(Rect.At(12, 6), 0u);
    EXPECT_EQ(Rect.At(2, 7), 0u);

    const FDrawnShapes Circle("<circle cx='8' cy='8' r='6'/>", 64);
    EXPECT_NEAR(Circle.Covered(), 3.14159f * 24.0f * 24.0f, 2.0f);
    EXPECT_NEAR(FDrawnShapes("<rect width='16' height='16' rx='8'/>", 64).Covered(), 3.14159f * 32.0f * 32.0f, 3.0f);
    EXPECT_NEAR(FDrawnShapes("<polygon points='0,0 16,0 0,16'/>").Covered(), 128.0f, 1.0f);
}

TEST(UIDrawing, PathsKnowEveryCommand)
{
    // The same square of eight written in different ways.
    for (const FStringView Path : { "M4 4H12V12H4Z", "m4,4h8v8h-8z", "M4 4 12 4 12 12 4 12", "M4,4l8,0 0,8-8,0z", "M4 4S8 4 12 4Q12 8 12 12H12T4 12C4 10 4 6 4 4z" })
    {
        EXPECT_NEAR(FDrawnShapes(Format("<path d='{}'/>", Path)).Covered(), 64.0f, 0.1f) << Path.GetData();
    }
    // The short forms go on from the control point before them.
    EXPECT_NEAR(FDrawnShapes("<path d='M0 8Q4 0 8 8T16 8'/>", 64).Covered() / 16.0f, 128.0f / 3.0f, 0.1f);
    EXPECT_NEAR(FDrawnShapes("<path d='M0 8C0 4 8 4 8 8S16 12 16 8'/>", 64).Covered() / 16.0f, 38.4f, 0.1f);
    // Flags of an arc may be written without anything between them.
    EXPECT_NEAR(FDrawnShapes("<path d='M2 8a6 6 0 1112 0 6 6 0 11-12 0'/>", 64).Covered(), 3.14159f * 24.0f * 24.0f, 2.0f);
    // The hole of the inner square only shows with the rule for it.
    constexpr FStringView kFrame = "M0 0H16V16H0ZM4 4H12V12H4Z";
    EXPECT_NEAR(FDrawnShapes(Format("<path d='{}'/>", kFrame)).Covered(), 256.0f, 0.1f);
    EXPECT_NEAR(FDrawnShapes(Format("<path fill-rule='evenodd' d='{}'/>", kFrame)).Covered(), 192.0f, 0.1f);
    // What cannot be read ends the path and keeps what came before.
    EXPECT_NEAR(FDrawnShapes("<path d='M4 4H12V12H4Z oops'/>").Covered(), 64.0f, 0.1f);
}

TEST(UIDrawing, LinesHaveWidthCapsAndDashes)
{
    const FStringView Line = "<line x1='4' y1='8' x2='12' y2='8' stroke='black' stroke-width='2' {}/>";
    const auto Covered = [&](FStringView More) { return FDrawnShapes(Format(RuntimeFormat(Line), More), 64).Covered() / 16.0f; };
    EXPECT_NEAR(Covered(""), 16.0f, 0.1f);
    EXPECT_NEAR(Covered("stroke-linecap='square'"), 20.0f, 0.1f);
    EXPECT_NEAR(Covered("stroke-linecap='round'"), 16.0f + 3.14159f, 0.1f);
    EXPECT_NEAR(Covered("stroke-dasharray='1 1'"), 8.0f, 0.1f);
    EXPECT_NEAR(Covered("stroke-dasharray='2 1 1' stroke-dashoffset='2'"), 8.0f, 0.1f);
    // The corners of a closed outline are joined.
    EXPECT_NEAR(FDrawnShapes("<rect x='4' y='4' width='8' height='8' fill='none' stroke='black' stroke-width='2'/>").Covered(), 64.0f, 0.2f);
    // A stroke is made as wide as the transform makes it.
    EXPECT_NEAR(FDrawnShapes("<g transform='translate(4 7) scale(8 2)'><path d='M0 .5H1' stroke='black'/></g>", 64).Covered() / 16.0f, 16.0f, 0.1f);
}

TEST(UIDrawing, StylesComeFromAttributesRulesAndParents)
{
    const FDrawnShapes Drawn("<style>.warm { fill: red } #cold { fill: blue; } rect { stroke: none }</style>"
        "<g fill='blue'><rect width='4' height='4'/><rect class='tall warm' y='4' width='4' height='4'/><rect y='8' width='4' height='4' style='fill: red'/></g>"
        "<rect id='cold' y='12' width='4' height='4' fill='red'/><rect x='8' width='4' height='4' fill='red' display='none'/>");
    EXPECT_EQ(Drawn.At(1, 1), kBlue);
    EXPECT_EQ(Drawn.At(1, 5), kRed);
    EXPECT_EQ(Drawn.At(1, 9), kRed);
    EXPECT_EQ(Drawn.At(1, 13), kBlue);
    EXPECT_EQ(Drawn.At(9, 1), 0u);
}

TEST(UIDrawing, GroupsFadeAsOnePicture)
{
    const FDrawnShapes Drawn("<g opacity='.5'><rect width='8' height='8' fill='red'/><rect width='8' height='8' fill='blue'/></g><rect x='8' width='8' height='8' fill='red' fill-opacity='.5'/>");
    EXPECT_NEAR(float(Drawn.At(2, 2) >> 8 & 0xFF), 128.0f, 1.0f);
    EXPECT_EQ(Drawn.At(2, 2) >> 24, 0u);
    EXPECT_NEAR(float(Drawn.At(10, 2) >> 24), 128.0f, 1.0f);
    EXPECT_NEAR(float(Drawn.At(10, 2) & 0xFF), 128.0f, 1.0f);
}

TEST(UIDrawing, ClipsAndMasksCutShapes)
{
    const FDrawnShapes Clipped("<defs><clipPath id='half'><rect width='8' height='16'/></clipPath></defs><rect width='16' height='16' fill='red' clip-path='url(#half)'/>");
    EXPECT_EQ(Clipped.At(7, 8), kRed);
    EXPECT_EQ(Clipped.At(8, 8), 0u);
    const FDrawnShapes Masked("<mask id='half'><rect width='16' height='16' fill='black'/><rect width='8' height='16' fill='white'/></mask><rect width='16' height='16' fill='red' mask='url(#half)'/>");
    EXPECT_EQ(Masked.At(7, 8), kRed);
    EXPECT_EQ(Masked.At(8, 8), 0u);
}

TEST(UIDrawing, GradientsRunBetweenTheirStops)
{
    const FStringView Stops = "<stop offset='0' stop-color='red'/><stop offset='100%' stop-color='blue'/>";
    const FDrawnShapes Straight(Format("<linearGradient id='g'>{}</linearGradient><rect width='16' height='16' fill='url(#g)'/>", Stops), 64);
    EXPECT_GT(Straight.At(0, 8) >> 24, 250u);
    EXPECT_NEAR(float(Straight.At(32, 8) >> 24), 127.0f, 4.0f);
    EXPECT_GT(Straight.At(63, 8) >> 8 & 0xFF, 250u);
    const FDrawnShapes Round(Format("<radialGradient id='r' gradientUnits='userSpaceOnUse' cx='8' cy='8' r='8' href='#s'/><linearGradient id='s'>{}</linearGradient><rect width='16' height='16' fill='url(#r)'/>", Stops), 64);
    EXPECT_GT(Round.At(32, 32) >> 24, 245u);
    EXPECT_NEAR(float(Round.At(48, 32) >> 24), 127.0f, 6.0f);
    EXPECT_EQ(Round.At(0, 0), kBlue);
}

TEST(UIDrawing, ShapesAreReused)
{
    const FDrawnShapes Drawn("<defs><symbol id='box' viewBox='0 0 1 1'><rect width='1' height='1'/></symbol><rect id='bar' width='2' height='2'/></defs>"
        "<use href='#box' x='4' y='4' width='4' height='4' fill='red'/><use xlink:href='#bar' x='12' y='12' fill='blue'/><g id='loop'><use href='#loop'/></g>");
    EXPECT_EQ(Drawn.At(4, 4), kRed);
    EXPECT_EQ(Drawn.At(7, 7), kRed);
    EXPECT_EQ(Drawn.At(8, 8), 0u);
    EXPECT_EQ(Drawn.At(12, 12), kBlue);
    EXPECT_NEAR(Drawn.Covered(), 20.0f, 0.1f);
}

TEST(UIDrawing, SizesComeFromTheFileOrItsView)
{
    const auto SizeOf = [](FStringView Attributes) { return FDrawnShapes("<rect/>", 4, Attributes).Size; };
    EXPECT_EQ(SizeOf("viewBox='0 0 24 12'"), FVector2(24.0f, 12.0f));
    EXPECT_EQ(SizeOf("viewBox='0 0 24 12' width='48'"), FVector2(48.0f, 24.0f));
    EXPECT_EQ(SizeOf("width='1in' height='48'"), FVector2(96.0f, 48.0f));
    EXPECT_EQ(SizeOf("width='100%' height='100%' viewBox='0 0 5 6'"), FVector2(5.0f, 6.0f));

    const FDrawnShapes Cropped("<rect x='4' y='8' width='8' height='4' fill='red'/>", 8, "viewBox='0 0 16 16' width='32' height='32' preserveAspectRatio='none'", true);
    EXPECT_EQ(Cropped.Size, FVector2(16.0f, 8.0f));
    EXPECT_EQ(Cropped.At(0, 0), kRed);
    EXPECT_EQ(Cropped.At(7, 7), kRed);
}

TEST(UIDrawing, ProblemsAreReported)
{
    TVector<FUIDiagnostic> Problems;
    EXPECT_FALSE(FUIDrawing::Parse("<p>nothing</p>", "Test.svg", Problems));
    EXPECT_EQ(Problems.Num(), 1);
    EXPECT_EQ(FDrawnShapes("<text>Hello</text><text>again</text>").Problems.Num(), 1);
}
