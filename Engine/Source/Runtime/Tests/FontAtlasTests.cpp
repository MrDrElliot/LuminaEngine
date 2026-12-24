#include <gtest/gtest.h>

#include "Assets/AssetTypes/Font/Font.h"
#include "Assets/AssetTypes/Font/FontAtlasBaker.h"
#include "Assets/AssetTypes/Font/GlyphField.h"
#include "Assets/AssetTypes/Font/GlyphOutline.h"
#include "Core/Object/Package/Package.h"
#include "GUID/GUID.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"

#include <ft2build.h>
#include FT_FREETYPE_H

using namespace Lumina;

namespace
{
    constexpr float kRange = 4.0f;
    constexpr float kPad   = 4.0f;

    void AddLoop(FGlyphOutline& Outline, std::initializer_list<FVector2> Points)
    {
        const TVector<FVector2> Loop(Points);
        for (int32 i = 0; i < Loop.Num(); ++i)
        {
            const FVector2 Start = Loop[i];
            const FVector2 End   = Loop[(i + 1) % Loop.Num()];
            const FVector2 Along = Math::Normalize(End - Start);
            Outline.Contours.Add({ Start, End, Along, Along });
            Outline.Min = Math::Min(Outline.Min, Start);
            Outline.Max = Math::Max(Outline.Max, Start);
        }
        Outline.Loops.Add(Outline.Contours.Num());
    }

    void AddBox(FGlyphOutline& Outline, const FVector2& Min, const FVector2& Max)
    {
        AddLoop(Outline, { Min, FVector2(Max.x, Min.y), Max, FVector2(Min.x, Max.y) });
    }

    FGlyphField MakeField(FGlyphOutline& Outline)
    {
        Outline.FindBoundary();
        const FVector2 Size = Outline.Max - Outline.Min + FVector2(kPad * 2.0f);
        FGlyphField Field;
        Field.Generate(Outline, Outline.Min - FVector2(kPad), static_cast<int32>(Math::Ceil(Size.x)), static_cast<int32>(Math::Ceil(Size.y)), kRange);
        return Field;
    }

    // What the text shader reads at a point of the outline, in texels inside the edge.
    float Drawn(const FGlyphOutline& Outline, const FGlyphField& Field, const FVector2& Point)
    {
        const FVector2 At = Point - Outline.Min + FVector2(kPad - 0.5f);
        const int32 X = Math::Clamp(static_cast<int32>(At.x), 0, Field.Width - 2);
        const int32 Y = Math::Clamp(static_cast<int32>(At.y), 0, Field.Height - 2);
        float Channels[4];
        for (int32 c = 0; c < 4; ++c)
        {
            const auto Texel = [&](int32 Across, int32 Up) { return static_cast<float>(Field.Texels[((Field.Height - 1 - Y - Up) * Field.Width + X + Across) * 4 + c]); };
            const float Low  = Math::Lerp(Texel(0, 0), Texel(1, 0), At.x - static_cast<float>(X));
            const float High = Math::Lerp(Texel(0, 1), Texel(1, 1), At.x - static_cast<float>(X));
            Channels[c] = (Math::Lerp(Low, High, At.y - static_cast<float>(Y)) / 255.0f - 0.5f) * kRange;
        }
        const float Median = Math::Max(Math::Min(Channels[0], Channels[1]), Math::Min(Math::Max(Channels[0], Channels[1]), Channels[2]));
        return Math::Max(Median, Channels[3]);
    }

    bool IsFilled(const FGlyphOutline& Outline, const FVector2& Point)
    {
        int32 Winding = 0;
        for (const FGlyphOutline::FSegment& Segment : Outline.Contours)
        {
            if ((Segment.Start.y <= Point.y) != (Segment.End.y <= Point.y))
            {
                const float Along = (Point.y - Segment.Start.y) / (Segment.End.y - Segment.Start.y);
                if (Segment.Start.x + (Segment.End.x - Segment.Start.x) * Along < Point.x)
                {
                    Winding += Segment.End.y > Segment.Start.y ? 1 : -1;
                }
            }
        }
        return Winding != 0;
    }

    TVector<uint8> ReadLexend()
    {
        Paths::InitializePaths();
        TVector<uint8> Bytes;
        EXPECT_TRUE(FileHelper::LoadFileToArray(Bytes, Paths::GetEngineFontDirectory() + "/Lexend/Lexend-Regular.ttf"));
        return Bytes;
    }

    TStrongObjectPtr<CFont> MakeFont(const TVector<uint8>& Bytes)
    {
        TStrongObjectPtr<CFont> Font = NewObject<CFont>(CPackage::GetTransientPackage(), "FontAtlasTest", FGuid::New());
        Font->FontData = Bytes;
        return Font;
    }
}

TEST(FontAtlas, BothSidesOfEveryEdgeAreDrawnWhereTheFontPutsThem)
{
    const TVector<uint8> Bytes = ReadLexend();
    FT_Library Library = nullptr;
    FT_Face    Face    = nullptr;
    ASSERT_EQ(FT_Init_FreeType(&Library), 0);
    ASSERT_EQ(FT_New_Memory_Face(Library, Bytes.GetData(), static_cast<FT_Long>(Bytes.Num()), 0, &Face), 0);
    for (uint32 Codepoint = 0x21; Codepoint <= 0x7E; ++Codepoint)
    {
        FGlyphOutline Outline;
        ASSERT_TRUE(Outline.Read(Face, FT_Get_Char_Index(Face, Codepoint), 48.0f));
        const FGlyphField Field = MakeField(Outline);

        int32 Points     = 0;
        int32 Wrong      = 0;
        int32 FarFromAny = 0;
        for (float Y = Outline.Min.y - 2.9f; Y < Outline.Max.y + 3.0f; Y += 0.23f)
        {
            for (float X = Outline.Min.x - 2.9f; X < Outline.Max.x + 3.0f; X += 0.23f)
            {
                const float Distance = Drawn(Outline, Field, FVector2(X, Y));
                ++Points;
                if ((Distance > 0.0f) != IsFilled(Outline, FVector2(X, Y)))
                {
                    ++Wrong;
                    FarFromAny += Math::Abs(Distance) > 0.75f;
                }
            }
        }
        EXPECT_LT(Wrong, Points / 150) << "character " << Codepoint;
        EXPECT_EQ(FarFromAny, 0) << "character " << Codepoint;
    }
    FT_Done_Face(Face);
    FT_Done_FreeType(Library);
}

TEST(FontAtlas, CornersStaySharp)
{
    FGlyphOutline Outline;
    AddBox(Outline, FVector2(0.0f), FVector2(12.3f, 15.6f));
    const FGlyphField Field = MakeField(Outline);
    for (const FVector2& Corner : { FVector2(0.0f), FVector2(12.3f, 0.0f), FVector2(12.3f, 15.6f), FVector2(0.0f, 15.6f) })
    {
        const FVector2 Inward = FVector2(Corner.x > 0.0f ? -1.0f : 1.0f, Corner.y > 0.0f ? -1.0f : 1.0f);
        EXPECT_NEAR(Drawn(Outline, Field, Corner + Inward * 0.2f), 0.2f, 0.05f);
        EXPECT_NEAR(Drawn(Outline, Field, Corner - Inward * 0.2f), -0.2f, 0.05f);
    }
}

TEST(FontAtlas, InkThinnerThanATexelKeepsItsWidth)
{
    for (const FVector2& Offset : { FVector2(0.0f), FVector2(0.3f), FVector2(0.5f), FVector2(0.8f) })
    {
        FGlyphOutline Outline;
        AddBox(Outline, FVector2(0.0f), FVector2(20.0f, 0.8f));
        AddBox(Outline, FVector2(-1.0f, 10.0f) - Offset, FVector2(0.0f, 10.0f) - Offset);
        const FGlyphField Field = MakeField(Outline);
        for (float X = 3.0f; X < 17.0f; X += 0.25f)
        {
            ASSERT_NEAR(Drawn(Outline, Field, FVector2(X, 0.4f)), 0.4f, 0.03f) << X;
            ASSERT_NEAR(Drawn(Outline, Field, FVector2(X, 0.0f)), 0.0f, 0.03f) << X;
            ASSERT_NEAR(Drawn(Outline, Field, FVector2(X, 0.8f)), 0.0f, 0.03f) << X;
        }
    }
}

TEST(FontAtlas, ContoursThatOverlapLeaveNoSeam)
{
    FGlyphOutline Apart;
    AddBox(Apart, FVector2(0.0f), FVector2(20.0f, 8.0f));
    AddBox(Apart, FVector2(6.0f, -6.0f), FVector2(14.0f, 14.0f));
    // The third shares part of an edge with the first.
    AddBox(Apart, FVector2(0.0f), FVector2(4.0f, 14.0f));
    const FGlyphField Overlapping = MakeField(Apart);

    FGlyphOutline Whole;
    AddLoop(Whole, { FVector2(0.0f), FVector2(6.0f, 0.0f), FVector2(6.0f, -6.0f), FVector2(14.0f, -6.0f), FVector2(14.0f, 0.0f), FVector2(20.0f, 0.0f), FVector2(20.0f, 8.0f),
        FVector2(14.0f, 8.0f), FVector2(14.0f, 14.0f), FVector2(6.0f, 14.0f), FVector2(6.0f, 8.0f), FVector2(4.0f, 8.0f), FVector2(4.0f, 14.0f), FVector2(0.0f, 14.0f) });
    const FGlyphField United = MakeField(Whole);

    float Traced = 0.0f;
    for (const FGlyphOutline::FSegment& Segment : Apart.Boundary)
    {
        Traced += Math::Length(Segment.End - Segment.Start);
    }
    EXPECT_NEAR(Traced, 92.0f, 0.01f);
    ASSERT_EQ(Overlapping.Texels.Num(), United.Texels.Num());
    for (float Y = -5.5f; Y < 14.0f; Y += 0.5f)
    {
        for (float X = 0.5f; X < 20.0f; X += 0.5f)
        {
            ASSERT_NEAR(Drawn(Apart, Overlapping, FVector2(X, Y)), Drawn(Whole, United, FVector2(X, Y)), 0.2f) << X << ", " << Y;
        }
    }
}

TEST(FontAtlas, WhichWayAContourRunsDoesNotMatter)
{
    FGlyphOutline Forward;
    AddLoop(Forward, { FVector2(0.0f), FVector2(17.0f, 2.0f), FVector2(9.0f, 21.0f) });
    FGlyphOutline Backward;
    AddLoop(Backward, { FVector2(9.0f, 21.0f), FVector2(17.0f, 2.0f), FVector2(0.0f) });
    const FGlyphField First  = MakeField(Forward);
    const FGlyphField Second = MakeField(Backward);
    for (float Y = -2.0f; Y < 23.0f; Y += 0.5f)
    {
        for (float X = -2.0f; X < 19.0f; X += 0.5f)
        {
            ASSERT_NEAR(Drawn(Forward, First, FVector2(X, Y)), Drawn(Backward, Second, FVector2(X, Y)), 0.05f) << X << ", " << Y;
        }
    }
}

TEST(FontAtlas, EveryGlyphIsDrawnAtTheSizeOfItsTile)
{
    const TStrongObjectPtr<CFont> Font = MakeFont(ReadLexend());
    ASSERT_TRUE(BakeFontAtlas(Font.Get()));
    ASSERT_TRUE(Font->HasAtlas());
    EXPECT_EQ(Font->AtlasPixels.Num(), static_cast<int32>(Font->AtlasWidth * Font->AtlasHeight * 4));
    EXPECT_GT(Font->FindGlyph('i')->Advance, 0.0f);
    EXPECT_LT(Font->FindGlyph('i')->Advance, Font->FindGlyph('W')->Advance);
    EXPECT_EQ(Font->FindGlyph(' ')->Plane, FVector4(0.0f));
    for (const FFontGlyph& Glyph : Font->Glyphs)
    {
        EXPECT_NEAR((Glyph.AtlasUV.z - Glyph.AtlasUV.x) * static_cast<float>(Font->AtlasWidth), (Glyph.Plane.z - Glyph.Plane.x) * 48.0f, 0.01f);
        EXPECT_NEAR((Glyph.AtlasUV.w - Glyph.AtlasUV.y) * static_cast<float>(Font->AtlasHeight), (Glyph.Plane.w - Glyph.Plane.y) * 48.0f, 0.01f);
        EXPECT_GE(Glyph.AtlasUV.x, 0.0f);
        EXPECT_LE(Glyph.AtlasUV.w, 1.0f);
    }
}

TEST(FontAtlas, ADamagedFontDoesNoHarm)
{
    EXPECT_FALSE(BakeFontAtlas(MakeFont({}).Get()));
    EXPECT_FALSE(BakeFontAtlas(MakeFont({ 1, 2, 3, 4 }).Get()));

    const TVector<uint8> Whole = ReadLexend();
    ASSERT_FALSE(Whole.IsEmpty());
    uint32 Random = 12345;
    for (int32 Copy = 0; Copy < 40; ++Copy)
    {
        TVector<uint8> Bytes = Whole;
        for (int32 i = 0; i < 200; ++i)
        {
            Random = Random * 1664525u + 1013904223u;
            Bytes[static_cast<int32>(Random % static_cast<uint32>(Bytes.Num()))] = static_cast<uint8>(Random >> 24);
        }
        if (Copy % 4 == 0)
        {
            Bytes.SetNum(Bytes.Num() * (Copy + 1) / 41);
        }
        BakeFontAtlas(MakeFont(Bytes).Get());
    }
}
