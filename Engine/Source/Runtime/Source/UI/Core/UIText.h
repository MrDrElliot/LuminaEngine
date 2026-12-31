#pragma once

#include "Containers/Function.h"
#include "Containers/FunctionRef.h"
#include "Containers/HashTable.h"
#include "Containers/Unicode.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Sync.h"
#include "UI/Core/UIStyleSheet.h"

struct FT_FaceRec_;
struct FT_LibraryRec_;
struct FT_SizeRec_;

namespace Lumina
{
    class FUIFonts;

    // A picture that was made here instead of coming from an asset, its colors multiplied with the alpha.
    struct FUIPixels
    {
        FUIntVector2   Size{ 0u, 0u };
        TVector<uint8> Colors;
    };

    // Where the picture of one character sits in the atlas, and where it goes next to the pen.
    struct FUIGlyph
    {
        uint16 Page = 0;
        uint16 X = 0;
        uint16 Y = 0;
        uint16 Width = 0;
        uint16 Height = 0;
        // From the pen on the baseline to the top left corner.
        int16  OffsetX = 0;
        int16  OffsetY = 0;
        // Has colors of its own, like most emoji. The page is then the number of its picture.
        bool   bColored = false;
        // No font has the character, so this is a box.
        bool   bMissing = false;
    };

    // How a character is thickened and softened before it goes into the atlas, in pixels.
    struct FUIGlyphLook
    {
        uint8 Outline = 0;
        uint8 Blur = 0;

        bool operator==(const FUIGlyphLook&) const = default;
    };

    // Coverage pictures of every character drawn so far, packed into square pages.
    class FUIGlyphAtlas
    {
    public:

        static constexpr int32 kPageSize = 1024;

        // Returns false for a picture that does not fit on a page.
        bool Add(int32 Width, int32 Height, const uint8* Pixels, FUIGlyph& Out);
        NODISCARD RUNTIME_API int32 GetNumPages() const;
        void Reset();

        // Calls Function(Page, FirstRow, NumRows, Pixels of the whole page) for each page that changed since the last call.
        template<typename F>
        void TakeChanges(F&& Function)
        {
            FScopeLock Guard(Lock);
            for (int32 Index = 0; Index < Pages.Num(); ++Index)
            {
                FPage& Page = *Pages[Index];
                if (Page.DirtyTop < Page.DirtyBottom)
                {
                    Function(Index, Page.DirtyTop, Page.DirtyBottom - Page.DirtyTop, Page.Pixels.GetData());
                    Page.DirtyTop = kPageSize;
                    Page.DirtyBottom = 0;
                }
            }
        }

    private:

        struct FPage
        {
            TVector<uint8> Pixels;
            int32          ShelfTop = 0;
            int32          ShelfHeight = 0;
            int32          ShelfEnd = 0;
            // All of a new page goes out once, since the texture may still hold what was there before.
            int32          DirtyTop = 0;
            int32          DirtyBottom = kPageSize;
        };

        mutable FMutex                     Lock;
        TVector<TUniquePtr<FPage>> Pages;
    };

    struct FUIFace;

    // One face at one size, usable from any thread. All distances are in pixels.
    class RUNTIME_API FUIFont
    {
    public:

        FUIFont(FUIFonts& InFonts, FUIFace& InFace, int32 InSize, FName InFamilies);
        ~FUIFont();
        FUIFont(const FUIFont&) = delete;
        FUIFont& operator=(const FUIFont&) = delete;

        int32 Size = 0;
        float Ascent = 0.0f;
        float Descent = 0.0f;
        float LineSpacing = 0.0f;
        float XHeight = 0.0f;
        // Below the baseline.
        float UnderlinePosition = 0.0f;
        float UnderlineThickness = 1.0f;
        bool  bHasEllipsis = false;

        // How far the pen moves for a character, taken from a fallback face when this one lacks it.
        NODISCARD int32 Advance(uint32 Codepoint) const;
        NODISCARD int32 Kerning(uint32 Left, uint32 Right) const;
        // Before is the character the text continues from.
        NODISCARD int32 Measure(FStringView Text, const FUIFontStyle& Style, uint32 Before = 0) const;
        // Calls Function(Codepoint, X) with where the pen stands for each character and returns where it ends.
        template<typename F>
        int32 ForEachCharacter(FStringView Text, const FUIFontStyle& Style, uint32 Before, F&& Function) const
        {
            const bool bKern = HasKerning() && Style.Kerning != EUIKerning::None;
            const int32 Spacing = int32(Math::Round(Style.LetterSpacing));
            int32 Pen = 0;
            for (int32 At = 0; At < Text.Len();)
            {
                const uint32 Codepoint = DecodeUTF8Codepoint(Text, At);
                if (Codepoint < kFirstPrintable || Unicode::IsInvisible(Codepoint))
                {
                    continue;
                }
                Pen += bKern ? Kerning(Before, Codepoint) : 0;
                Function(Codepoint, Pen);
                Pen += Advance(Codepoint) + Spacing;
                Before = Codepoint;
            }
            return Math::Max(Pen, 0);
        }
        // Returns false for characters that leave no mark.
        bool FindGlyph(uint32 Codepoint, FUIGlyphLook Look, FUIGlyph& Out) const;
        // The same face about this many times as large.
        NODISCARD const FUIFont& Scaled(float Factor) const;

    private:

        friend class FUIFonts;

        // Everything up to the end of the Cyrillic block has a slot of its own.
        static constexpr uint32 kDirectAdvances = 0x500;
        static constexpr uint32 kFirstPrintable = 32;
        static constexpr uint32 kNumKerned = 95;
        static constexpr int8   kUnknownKerning = -128;

        // Null when no face has the character.
        const FUIFont* FindProvider(uint32 Codepoint) const;
        // For when a font arrives that may have what this one lacks.
        void ForgetMissing();
        int32 MeasureAdvance(uint32 Codepoint) const;
        bool HasKerning() const;
        int8 MeasureKerning(uint32 Left, uint32 Right) const;
        bool Render(uint32 Codepoint, FUIGlyphLook Look, FUIGlyph& Out) const;

        FUIFonts&                          Fonts;
        FUIFace&                           Face;
        // The list the text asked for, whose other fonts help out before the fallback faces do. None when it named a single one.
        FName                              Families;
        FT_SizeRec_*                       FaceSize = nullptr;
        mutable TAtomic<int16>             Advances[kDirectAdvances];
        mutable TAtomic<int8>              AsciiKerning[kNumKerned * kNumKerned];
        mutable FSharedMutex               Lock;
        mutable THashMap<uint32, int16>    FarAdvances;
        mutable THashMap<uint64, int8>     FarKerning;
        mutable THashMap<uint64, FUIGlyph> Glyphs;
    };

    // One loaded font file, or one weight of a file that has several.
    struct FUIFace
    {
        TSharedPtr<TVector<uint8>>   Data;
        FT_FaceRec_*                 Handle = nullptr;
        FName                        Family;
        uint16                       Weight = 400;
        bool                         bItalic = false;
        bool                         bFallback = false;
        bool                         bKerning = false;
        // FreeType works on one size of a face at a time.
        FMutex                       Lock;
        TVector<TUniquePtr<FUIFont>> Sizes;
    };

    class RUNTIME_API FUIFonts
    {
    public:

        using FReader = TFunction<bool(FStringView Path, TVector<uint8>& Out)>;

        FUIFonts();
        ~FUIFonts();
        FUIFonts(const FUIFonts&) = delete;
        FUIFonts& operator=(const FUIFonts&) = delete;

        // Loading the same face again does nothing. A weight of zero takes whatever the file says it is.
        bool Load(const FUIFontFace& Face, TVector<FUIDiagnostic>& Out);
        // The closest face of the family, or a fallback face when there is no such family, and null only without any font.
        NODISCARD const FUIFont* Find(const FUIFontStyle& Style);

        // Forgets characters that are no longer shown once they take up too much. Repaint has to paint everything on every page again, and nothing else may paint meanwhile.
        void Trim(TFunctionRef<void()> Repaint);
        bool FindColored(int32 Index, FUIPixels& Out) const;

        FReader       Reader;
        FUIGlyphAtlas Atlas;

    private:

        friend class FUIFont;

        const FUIFont* FindSize(FUIFace& Face, int32 Size, FName Families = FName());
        // The closest one of a family, or null. Expects the lock to be held.
        FUIFace* FindFace(FName Family, uint16 Weight, bool bItalic) const;
        bool AddFace(const TSharedPtr<TVector<uint8>>& Data, const FUIFontFace& Wanted, int32 Instance, uint16 Weight);

        FT_LibraryRec_*              Library = nullptr;
        mutable FSharedMutex         Lock;
        TVector<TUniquePtr<FUIFace>> Faces;
        // Characters with colors, which are few and stay.
        TVector<FUIPixels>           Colored;
        int32                        MostPages = 8;
        TVector<FString>             Loaded;
        TVector<FName>               Missing;
    };

    // Splits one run of text into lines, following the white-space and word-break rules of its style.
    struct RUNTIME_API FUILineBreaker
    {
        FUILineBreaker(FStringView InText, const FUIFontStyle& InStyle, const FUIFont& InFont);

        struct FLine
        {
            FString Text;
            // How many bytes of the run went into this line.
            int32   Length = 0;
            int32   Width = 0;
        };

        // Returns whether everything from Begin on fitted. RightSpacing is kept free after the end of the run.
        bool Build(int32 Begin, float MaxWidth, float RightSpacing, bool bTrimStart, bool bAllowEmpty, FLine& Out) const;

        NODISCARD static uint32 LastCodepoint(FStringView Text);

    private:

        // Appends the next word or stretch of blanks and returns whether a new line was asked for.
        bool AppendToken(FString& Line, int32& At, int32 End, bool bTrimStart) const;
        NODISCARD bool IsLastToken(int32 At, int32 End) const;

        FStringView         Text;
        const FUIFontStyle& Style;
        const FUIFont&      Font;
        bool                bCollapse = true;
        bool                bWrap = true;
        bool                bKeepNewlines = false;
    };
}
