#include <gtest/gtest.h>

#include "Platform/Filesystem/FileHelper.h"
#include "Paths/Paths.h"
#include "UI/Core/UIText.h"

using namespace Lumina;

namespace
{
    // Fonts read straight from the disk, since tests mount nothing.
    class UIText : public testing::Test
    {
    protected:

        void SetUp() override
        {
            Paths::InitializePaths();
            Fonts.Reader = [](FStringView Path, TVector<uint8>& Out) { return FileHelper::LoadFileToArray(Out, FString(Path)); };
            ASSERT_TRUE(Load(Paths::GetEngineFontDirectory() + "/Lexend/Lexend-Regular.ttf", "lexend"));
            Style.Family = "lexend";
        }

        bool Load(FStringView Path, FName Family, bool bFallback = false)
        {
            TVector<FUIDiagnostic> Problems;
            FUIFontFace Face;
            Face.Path = FString(Path);
            Face.Family = Family;
            Face.bFallback = bFallback;
            return Fonts.Load(Face, Problems);
        }

        const FUIFont& FontOf(float Size)
        {
            Style.Size = Size;
            return *Fonts.Find(Style);
        }

        // The lines of a text in a column that is so many letters wide.
        TVector<FString> Break(FStringView Text, float Width)
        {
            TVector<FString> Out;
            const FUIFont& Font = FontOf(16.0f);
            const FUILineBreaker Breaker(Text, Style, Font);
            for (int32 At = 0; At < Text.Len();)
            {
                FUILineBreaker::FLine Line;
                std::ignore = Breaker.Build(At, Width, 0.0f, true, false, Line);
                At += Line.Length;
                Out.Add(FString(Line.Text.View().TrimStartAndEnd()));
            }
            return Out;
        }

        FUIFonts     Fonts;
        FUIFontStyle Style;
    };
}

TEST(UIUnicode, LettersChangeCaseInMoreThanEnglish)
{
    EXPECT_EQ(Unicode::ToUpper("abc \u00e9\u00e0\u00ff stra\u00dfe"), FString("ABC \u00c9\u00c0\u0178 STRASSE"));
    EXPECT_EQ(Unicode::ToUpper("\u0438\u0451\u0436 \u03c3\u03cc\u03c2 \u017c\u0142"), FString("\u0418\u0401\u0416 \u03a3\u038c\u03a3 \u017b\u0141"));
    EXPECT_EQ(Unicode::ToLower("\u0418\u0401\u0416 \u03a3\u038c \u017b\u0141 \u00d7"), FString("\u0438\u0451\u0436 \u03c3\u03cc \u017c\u0142 \u00d7"));
    // Every capital leads back to the letter it came from.
    for (uint32 Letter = 'a'; Letter < 0x1F00; ++Letter)
    {
        const uint32 Upper = Unicode::ToUpper(Letter);
        if (Upper != Letter && Letter != Unicode::kFinalSigma && Letter != Unicode::kDotlessI)
        {
            EXPECT_EQ(Unicode::ToLower(Upper), Letter) << Letter;
            EXPECT_EQ(Unicode::ToUpper(Upper), Upper) << Letter;
        }
    }
}

TEST_F(UIText, CapitalizingTouchesTheFirstLetterOfEachWord)
{
    Style.Transform = EUITextTransform::Capitalize;
    EXPECT_EQ(Break("hello (wide) \u00e9t\u00e9 don't 2nd", 1000.0f)[0], FString("Hello (Wide) \u00c9t\u00e9 Don't 2nd"));
    // A word that is cut in two does not start again.
    Style.WordBreak = EUIWordBreak::BreakAll;
    const TVector<FString> Lines = Break("wonderful", float(FontOf(16.0f).Measure("Wonde", Style)));
    ASSERT_EQ(Lines.Num(), 2);
    EXPECT_EQ(Lines[0], FString("Wonde"));
    EXPECT_EQ(Lines[1], FString("rful"));
}

TEST_F(UIText, ModernFontsAreKerned)
{
    const FUIFont& Font = FontOf(100.0f);
    EXPECT_LT(Font.Kerning('A', 'V'), 0);
    EXPECT_EQ(Font.Kerning('H', 'H'), 0);
    EXPECT_LT(Font.Measure("AVAV", Style), Font.Advance('A') * 2 + Font.Advance('V') * 2);
    Style.Kerning = EUIKerning::None;
    EXPECT_EQ(Font.Measure("AVAV", Style), Font.Advance('A') * 2 + Font.Advance('V') * 2);
}

TEST_F(UIText, LinesBreakBetweenIdeographs)
{
    // A font without them shows boxes that are all equally wide.
    const float Four = float(FontOf(16.0f).Advance(0x6F22)) * 4.0f;
    const TVector<FString> Lines = Break("\u6f22\u5b57\u6f22\u5b57\u6f22\u5b57", Four);
    ASSERT_EQ(Lines.Num(), 2);
    EXPECT_EQ(Lines[0], FString("\u6f22\u5b57\u6f22\u5b57"));
    // The full stop stays with what it ends, and the bracket with what it opens.
    EXPECT_EQ(Break("\u6f22\u5b57\u6f22\u5b57\u3002\u6f22", Four)[0], FString("\u6f22\u5b57\u6f22"));
    EXPECT_EQ(Break("\u6f22\u5b57\u6f22\u300c\u5b57\u300d", Four)[0], FString("\u6f22\u5b57\u6f22"));
    // Without blanks other scripts stay whole, unless something invisible says where to break.
    EXPECT_EQ(Break("wonderful", 40.0f).Num(), 1);
    EXPECT_EQ(Break("wonder\u200bful", 60.0f).Num(), 2);
}

TEST_F(UIText, InvisibleCharactersTakeNoRoom)
{
    const FUIFont& Font = FontOf(16.0f);
    EXPECT_EQ(Font.Measure("a\u200b\ufe0f\u00adb", Style), Font.Measure("ab", Style));
}

TEST_F(UIText, LettersThatAreGoneMakeRoom)
{
    FUIGlyph Glyph;
    int32 Repainted = 0;
    const auto Repaint = [&] { ++Repainted; EXPECT_TRUE(FontOf(20.0f).FindGlyph('a', {}, Glyph)); };
    EXPECT_TRUE(FontOf(20.0f).FindGlyph('a', {}, Glyph));
    Fonts.Trim(Repaint);
    EXPECT_EQ(Repainted, 0);
    for (int32 Size = 100; Fonts.Atlas.GetNumPages() <= 8; ++Size)
    {
        for (uint32 Letter = 'A'; Letter <= 'z'; ++Letter)
        {
            std::ignore = FontOf(float(Size)).FindGlyph(Letter, {}, Glyph);
        }
    }
    Fonts.Trim(Repaint);
    EXPECT_EQ(Repainted, 1);
    EXPECT_EQ(Fonts.Atlas.GetNumPages(), 1);
    Fonts.Trim(Repaint);
    EXPECT_EQ(Repainted, 1);
}

TEST_F(UIText, ScaledFontsMeasureAndDrawAlike)
{
    const FUIFont& Font = FontOf(20.0f);
    EXPECT_EQ(&Font.Scaled(1.0f), &Font);
    const FUIFont& Large = Font.Scaled(3.0f);
    EXPECT_EQ(Large.Size, 60);
    FUIGlyph Small;
    FUIGlyph Big;
    ASSERT_TRUE(Font.FindGlyph('H', {}, Small));
    ASSERT_TRUE(Large.FindGlyph('H', {}, Big));
    EXPECT_NEAR(float(Big.Height), float(Small.Height) * 3.0f, 3.0f);
}

TEST_F(UIText, FontsOfAListHelpEachOther)
{
    ASSERT_TRUE(Load(Paths::GetEngineResourceDirectory() + "/Fonts/materialdesignicons-webfont.ttf", "icons"));
    constexpr uint32 kIcon = 0xF0015;
    FUIGlyph Glyph;
    std::ignore = FontOf(24.0f).FindGlyph(kIcon, {}, Glyph);
    EXPECT_TRUE(Glyph.bMissing);
    Style.Family = "lexend,icons";
    const FUIFont& Both = FontOf(24.0f);
    ASSERT_TRUE(Both.FindGlyph(kIcon, {}, Glyph));
    EXPECT_FALSE(Glyph.bMissing);
    EXPECT_EQ(Both.Advance('a'), [&] { Style.Family = "lexend"; return FontOf(24.0f).Advance('a'); }());
    // Whoever lacked a character looks again once a font arrives that has it.
    ASSERT_TRUE(Load(Paths::GetEngineResourceDirectory() + "/Fonts/materialdesignicons-webfont.ttf", "icons", true));
    ASSERT_TRUE(FontOf(24.0f).FindGlyph(kIcon, {}, Glyph));
    EXPECT_FALSE(Glyph.bMissing);
}

TEST_F(UIText, EmojiKeepTheirColors)
{
    if (!Load("C:/Windows/Fonts/seguiemj.ttf", "emoji", true))
    {
        GTEST_SKIP() << "There is no emoji font here.";
    }
    constexpr uint32 kGrin = 0x1F600;
    FUIGlyph Glyph;
    ASSERT_TRUE(FontOf(32.0f).FindGlyph(kGrin, {}, Glyph));
    ASSERT_TRUE(Glyph.bColored);
    FUIPixels Pixels;
    ASSERT_TRUE(Fonts.FindColored(Glyph.Page, Pixels));
    EXPECT_EQ(Pixels.Size.x, uint32(Glyph.Width));
    const uint8* Middle = Pixels.Colors.GetData() + ((Pixels.Size.y / 2) * Pixels.Size.x + Pixels.Size.x / 2) * 4;
    EXPECT_GT(Middle[0], Middle[2]) << "The face is yellow.";
    // An outline around it is made of its shape alone.
    ASSERT_TRUE(FontOf(32.0f).FindGlyph(kGrin, FUIGlyphLook{ .Outline = 2 }, Glyph));
    EXPECT_FALSE(Glyph.bColored);
}
