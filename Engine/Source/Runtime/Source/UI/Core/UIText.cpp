#include "UIText.h"

#include "Containers/Algorithm.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_SIZES_H
#include FT_TRUETYPE_TABLES_H

namespace Lumina
{
    namespace
    {
        constexpr int16  kUnknownAdvance = -1;
        constexpr uint32 kReplacement = 0xFFFD;
        constexpr uint32 kEllipsis = 0x2026;
        constexpr uint8  kReplacementInk = 0xDD;
        constexpr uint32 kWeightAxis = FT_MAKE_TAG('w', 'g', 'h', 't');
        constexpr uint32 kWidthAxis = FT_MAKE_TAG('w', 'd', 't', 'h');
        constexpr int32  kNormalWidth = 100;

        NODISCARD constexpr bool IsTextBlank(char C) { return C == ' ' || C == '\t' || C == '\n' || C == '\r' || C == '\f'; }

        NODISCARD float FromFixed(FT_Pos Value) { return float(Value) / 64.0f; }

        NODISCARD uint64 GlyphKey(uint32 Codepoint, FUIGlyphLook Look) { return uint64(Codepoint) | uint64(Look.Outline) << 32 | uint64(Look.Blur) << 40; }

        struct FCoverage
        {
            TVector<uint8> Pixels;
            int32          Width = 0;
            int32          Height = 0;

            NODISCARD uint8 At(int32 X, int32 Y) const { return X >= 0 && Y >= 0 && X < Width && Y < Height ? Pixels[Y * Width + X] : uint8(0); }
        };

        // Grows every covered pixel into a disc whose rim fades over one pixel.
        FCoverage Thicken(const FCoverage& In, int32 Radius, int32 Margin)
        {
            struct FTap { int32 X, Y; float Weight; };
            TVector<FTap> Taps;
            for (int32 Y = -Radius; Y <= Radius; ++Y)
            {
                for (int32 X = -Radius; X <= Radius; ++X)
                {
                    const float Distance = Math::Sqrt(float(X * X + Y * Y));
                    const float Weight = Math::Clamp(float(Radius + 1) - Distance, 0.0f, 1.0f);
                    if (Weight > 0.0f)
                    {
                        Taps.Add({ X, Y, Weight });
                    }
                }
            }
            FCoverage Out;
            Out.Width = In.Width + Margin * 2;
            Out.Height = In.Height + Margin * 2;
            Out.Pixels.SetNum(Out.Width * Out.Height);
            for (int32 Y = 0; Y < Out.Height; ++Y)
            {
                for (int32 X = 0; X < Out.Width; ++X)
                {
                    float Most = 0.0f;
                    for (const FTap& Tap : Taps)
                    {
                        Most = Math::Max(Most, float(In.At(X - Margin + Tap.X, Y - Margin + Tap.Y)) * Tap.Weight);
                    }
                    Out.Pixels[Y * Out.Width + X] = uint8(Math::Min(Most, 255.0f));
                }
            }
            return Out;
        }

        FCoverage Soften(const FCoverage& In, int32 Radius, FIntVector2 Step)
        {
            const float Deviation = 0.4f * float(Radius);
            TVector<float> Weights;
            float Sum = 0.0f;
            for (int32 X = -Radius; X <= Radius; ++X)
            {
                Sum += Weights.AddGetRef(Math::Exp(-Math::Abs(float(X)) / (Deviation * Math::Sqrt(2.0f))));
            }
            FCoverage Out;
            Out.Width = In.Width;
            Out.Height = In.Height;
            Out.Pixels.SetNum(In.Pixels.Num());
            for (int32 Y = 0; Y < In.Height; ++Y)
            {
                for (int32 X = 0; X < In.Width; ++X)
                {
                    float Total = 0.0f;
                    for (int32 Tap = -Radius; Tap <= Radius; ++Tap)
                    {
                        Total += float(In.At(X + Step.x * Tap, Y + Step.y * Tap)) * Weights[Tap + Radius] / Sum;
                    }
                    Out.Pixels[Y * In.Width + X] = uint8(Math::Min(Total, 255.0f));
                }
            }
            return Out;
        }

        void ReadBitmap(const FT_Bitmap& Bitmap, FCoverage& Out)
        {
            Out.Width = int32(Bitmap.width);
            Out.Height = int32(Bitmap.rows);
            Out.Pixels.SetNum(Out.Width * Out.Height);
            for (int32 Y = 0; Y < Out.Height; ++Y)
            {
                const uint8* Row = Bitmap.buffer + Y * Bitmap.pitch;
                for (int32 X = 0; X < Out.Width; ++X)
                {
                    const bool bMono = Bitmap.pixel_mode == FT_PIXEL_MODE_MONO;
                    Out.Pixels[Y * Out.Width + X] = !bMono ? Row[X] : (Row[X >> 3] & (0x80 >> (X & 7))) ? uint8(255) : uint8(0);
                }
            }
        }
    }

    bool FUIGlyphAtlas::Add(int32 Width, int32 Height, const uint8* Pixels, FUIGlyph& Out)
    {
        // The gap keeps filtering from reaching into a neighbor.
        const int32 PaddedWidth = Width + 1;
        const int32 PaddedHeight = Height + 1;
        if (PaddedWidth > kPageSize || PaddedHeight > kPageSize)
        {
            return false;
        }
        FScopeLock Guard(Lock);
        const auto Fits = [&](const FPage& Page, bool bNewShelf)
        {
            return bNewShelf ? Page.ShelfTop + Page.ShelfHeight + PaddedHeight <= kPageSize
                : Page.ShelfEnd + PaddedWidth <= kPageSize && Page.ShelfTop + PaddedHeight <= kPageSize;
        };
        int32 Index = Pages.IndexOfByPredicate([&](const TUniquePtr<FPage>& Page) { return Fits(*Page, false) || Fits(*Page, true); });
        if (Index < 0)
        {
            Index = Pages.Num();
            Pages.Add(MakeUnique<FPage>());
            Pages.Last()->Pixels.SetNum(kPageSize * kPageSize);
        }
        FPage& Page = *Pages[Index];
        if (!Fits(Page, false))
        {
            Page.ShelfTop += Page.ShelfHeight;
            Page.ShelfHeight = 0;
            Page.ShelfEnd = 0;
        }
        Out.Page = uint16(Index);
        Out.X = uint16(Page.ShelfEnd);
        Out.Y = uint16(Page.ShelfTop);
        Out.Width = uint16(Width);
        Out.Height = uint16(Height);
        for (int32 Row = 0; Row < Height; ++Row)
        {
            Memory::Memcpy(Page.Pixels.GetData() + (Page.ShelfTop + Row) * kPageSize + Page.ShelfEnd, Pixels + Row * Width, Width);
        }
        Page.DirtyTop = Math::Min(Page.DirtyTop, Page.ShelfTop);
        Page.DirtyBottom = Math::Max(Page.DirtyBottom, Page.ShelfTop + Height);
        Page.ShelfHeight = Math::Max(Page.ShelfHeight, PaddedHeight);
        Page.ShelfEnd += PaddedWidth;
        return true;
    }

    FUIFont::FUIFont(FUIFonts& InFonts, FUIFace& InFace, int32 InSize) : Size(InSize), Fonts(InFonts), Face(InFace)
    {
        for (TAtomic<int16>& Entry : Advances)
        {
            Entry.store(kUnknownAdvance, Atomic::MemoryOrderRelaxed);
        }
        FScopeLock Guard(Face.Lock);
        FT_Face Handle = Face.Handle;
        if (FT_New_Size(Handle, &FaceSize) != 0 || FT_Activate_Size(FaceSize) != 0 || FT_Set_Char_Size(Handle, 0, FT_F26Dot6(Size) << 6, 0, 0) != 0)
        {
            LOG_ERROR("[UI] Font '{}' has no size of {} pixels.", *Face.Family, Size);
            return;
        }
        const FT_Size_Metrics& Metrics = Handle->size->metrics;
        Ascent = FromFixed(Metrics.ascender);
        Descent = -FromFixed(Metrics.descender);
        LineSpacing = FromFixed(Metrics.height);
        UnderlinePosition = FromFixed(FT_MulFix(-Handle->underline_position, Metrics.y_scale));
        UnderlineThickness = Math::Max(FromFixed(FT_MulFix(Handle->underline_thickness, Metrics.y_scale)), 1.0f);
        bHasEllipsis = FT_Get_Char_Index(Handle, kEllipsis) != 0;
        const FT_UInt SmallX = FT_Get_Char_Index(Handle, 'x');
        XHeight = SmallX != 0 && FT_Load_Glyph(Handle, SmallX, FT_LOAD_DEFAULT) == 0 ? FromFixed(Handle->glyph->metrics.height) : LineSpacing * 0.5f;

        if (Face.bKerning)
        {
            FT_UInt Indices[kNumKerned];
            for (uint32 Index = 0; Index < kNumKerned; ++Index)
            {
                Indices[Index] = FT_Get_Char_Index(Handle, kFirstPrintable + Index);
            }
            AsciiKerning.SetNum(int32(kNumKerned * kNumKerned));
            for (uint32 Left = 0; Left < kNumKerned; ++Left)
            {
                for (uint32 Right = 0; Right < kNumKerned; ++Right)
                {
                    FT_Vector Move{};
                    if (FT_Get_Kerning(Handle, Indices[Left], Indices[Right], FT_KERNING_DEFAULT, &Move) == 0)
                    {
                        AsciiKerning[int32(Left * kNumKerned + Right)] = int8(Move.x >> 6);
                    }
                }
            }
        }
    }

    FUIFont::~FUIFont()
    {
        if (FaceSize)
        {
            FT_Done_Size(FaceSize);
        }
    }

    const FUIFont* FUIFont::FindProvider(uint32 Codepoint) const
    {
        const auto Has = [&](FUIFace& Other)
        {
            FScopeLock Guard(Other.Lock);
            return FT_Get_Char_Index(Other.Handle, Codepoint) != 0;
        };
        if (Has(Face))
        {
            return this;
        }
        TVector<FUIFace*, 4> Fallbacks;
        {
            FReadScopeLock Guard(Fonts.Lock);
            for (const TUniquePtr<FUIFace>& Other : Fonts.Faces)
            {
                if (Other->bFallback && Other.Get() != &Face)
                {
                    Fallbacks.Add(Other.Get());
                }
            }
        }
        for (FUIFace* Other : Fallbacks)
        {
            if (Has(*Other))
            {
                return Fonts.FindSize(*Other, Size);
            }
        }
        return nullptr;
    }

    int32 FUIFont::MeasureAdvance(uint32 Codepoint) const
    {
        const FUIFont* Provider = FindProvider(Codepoint);
        if (!Provider)
        {
            return Size / 3 + 2;
        }
        FScopeLock Guard(Provider->Face.Lock);
        FT_Face Handle = Provider->Face.Handle;
        FT_Activate_Size(Provider->FaceSize);
        return FT_Load_Glyph(Handle, FT_Get_Char_Index(Handle, Codepoint), FT_LOAD_DEFAULT) == 0 ? int32(Handle->glyph->metrics.horiAdvance >> 6) : 0;
    }

    int32 FUIFont::Advance(uint32 Codepoint) const
    {
        if (Codepoint < kFirstPrintable)
        {
            return 0;
        }
        if (Codepoint < kDirectAdvances)
        {
            int16 Known = Advances[Codepoint].load(Atomic::MemoryOrderRelaxed);
            if (Known == kUnknownAdvance)
            {
                Known = int16(MeasureAdvance(Codepoint));
                Advances[Codepoint].store(Known, Atomic::MemoryOrderRelaxed);
            }
            return Known;
        }
        {
            FReadScopeLock Guard(Lock);
            if (const int16* Known = FarAdvances.Find(Codepoint))
            {
                return *Known;
            }
        }
        const int32 Measured = MeasureAdvance(Codepoint);
        FWriteScopeLock Guard(Lock);
        FarAdvances.FindOrAdd(Codepoint) = int16(Measured);
        return Measured;
    }

    int32 FUIFont::Kerning(uint32 Left, uint32 Right) const
    {
        if (!Face.bKerning || Left < kFirstPrintable || Right < kFirstPrintable)
        {
            return 0;
        }
        const uint32 LeftIndex = Left - kFirstPrintable;
        const uint32 RightIndex = Right - kFirstPrintable;
        if (LeftIndex < kNumKerned && RightIndex < kNumKerned)
        {
            return AsciiKerning.IsEmpty() ? 0 : AsciiKerning[int32(LeftIndex * kNumKerned + RightIndex)];
        }
        const uint64 Pair = uint64(Left) << 32 | Right;
        {
            FReadScopeLock Guard(Lock);
            if (const int8* Known = FarKerning.Find(Pair))
            {
                return *Known;
            }
        }
        FT_Vector Move{};
        {
            FScopeLock Guard(Face.Lock);
            FT_Activate_Size(FaceSize);
            FT_Get_Kerning(Face.Handle, FT_Get_Char_Index(Face.Handle, Left), FT_Get_Char_Index(Face.Handle, Right), FT_KERNING_DEFAULT, &Move);
        }
        FWriteScopeLock Guard(Lock);
        return FarKerning.FindOrAdd(Pair) = int8(Move.x >> 6);
    }

    bool FUIFont::HasKerning() const { return Face.bKerning; }

    int32 FUIFont::Measure(FStringView Text, const FUIFontStyle& Style, uint32 Before) const
    {
        return ForEachCharacter(Text, Style, Before, [](uint32, int32) {});
    }

    bool FUIFont::FindGlyph(uint32 Codepoint, FUIGlyphLook Look, FUIGlyph& Out) const
    {
        if (Codepoint < kFirstPrintable)
        {
            return false;
        }
        const uint64 Key = GlyphKey(Codepoint, Look);
        {
            FReadScopeLock Guard(Lock);
            if (const FUIGlyph* Known = Glyphs.Find(Key))
            {
                Out = *Known;
                return Out.Width > 0;
            }
        }
        const FUIFont* Provider = FindProvider(Codepoint);
        if (Provider && Provider != this)
        {
            Provider->FindGlyph(Codepoint, Look, Out);
        }
        else
        {
            Render(Provider ? Codepoint : kReplacement, Look, Out);
        }
        // Two threads may both have rendered it, in which case either picture will do.
        FWriteScopeLock Guard(Lock);
        Glyphs.FindOrAdd(Key) = Out;
        return Out.Width > 0;
    }

    bool FUIFont::Render(uint32 Codepoint, FUIGlyphLook Look, FUIGlyph& Out) const
    {
        Out = FUIGlyph();
        FCoverage Coverage;
        FT_UInt Index = 0;
        {
            FScopeLock Guard(Face.Lock);
            FT_Face Handle = Face.Handle;
            FT_Activate_Size(FaceSize);
            Index = FT_Get_Char_Index(Handle, Codepoint);
            if (Index != 0)
            {
                if (FT_Load_Glyph(Handle, Index, FT_LOAD_DEFAULT) != 0 || FT_Render_Glyph(Handle->glyph, FT_RENDER_MODE_NORMAL) != 0)
                {
                    return false;
                }
                Out.OffsetX = int16(Handle->glyph->bitmap_left);
                Out.OffsetY = int16(-Handle->glyph->bitmap_top);
                ReadBitmap(Handle->glyph->bitmap, Coverage);
            }
        }
        if (Index == 0)
        {
            Coverage.Width = Size / 3;
            Coverage.Height = Size * 2 / 3;
            Out.OffsetX = 1;
            Out.OffsetY = int16(-Coverage.Height);
            Coverage.Pixels.SetNum(Coverage.Width * Coverage.Height);
            for (int32 Y = 0; Y < Coverage.Height; ++Y)
            {
                for (int32 X = 0; X < Coverage.Width; ++X)
                {
                    const bool bEdge = X == 0 || Y == 0 || X == Coverage.Width - 1 || Y == Coverage.Height - 1;
                    Coverage.Pixels[Y * Coverage.Width + X] = bEdge ? kReplacementInk : uint8(0);
                }
            }
        }
        if (Coverage.Pixels.IsEmpty())
        {
            return false;
        }
        if (const int32 Margin = int32(Look.Outline) + Look.Blur; Margin > 0)
        {
            Coverage = Thicken(Coverage, Look.Outline, Margin);
            Out.OffsetX = int16(Out.OffsetX - Margin);
            Out.OffsetY = int16(Out.OffsetY - Margin);
            if (Look.Blur > 0)
            {
                Coverage = Soften(Soften(Coverage, Look.Blur, FIntVector2(1, 0)), Look.Blur, FIntVector2(0, 1));
            }
        }
        return Fonts.Atlas.Add(Coverage.Width, Coverage.Height, Coverage.Pixels.GetData(), Out);
    }

    FUIFonts::FUIFonts()
    {
        if (FT_Init_FreeType(&Library) != 0)
        {
            LOG_ERROR("[UI] FreeType did not start, so pages will have no text.");
        }
    }

    FUIFonts::~FUIFonts()
    {
        for (const TUniquePtr<FUIFace>& Face : Faces)
        {
            Face->Sizes.Reset();
            FT_Done_Face(Face->Handle);
        }
        if (Library)
        {
            FT_Done_FreeType(Library);
        }
    }

    bool FUIFonts::Load(const FUIFontFace& Face, TVector<FUIDiagnostic>& Out)
    {
        const FString Key = Format("{}|{}|{}|{}|{}|{}", Face.Path, *Face.Family, Face.Weight, Face.bItalic, Face.bFallback, Face.Index);
        FWriteScopeLock Guard(Lock);
        if (Loaded.Contains(Key))
        {
            return true;
        }
        const auto Fail = [&](FStringView Why)
        {
            Out.Add({ true, Format("Could not load font '{}'. {}", Face.Path, Why) });
            return false;
        };
        TSharedPtr<TVector<uint8>> Data = MakeShared<TVector<uint8>>();
        if (!Library || !(Reader ? Reader(Face.Path, *Data) : VFS::ReadFile(*Data, Face.Path)) || Data->IsEmpty())
        {
            return Fail("The file cannot be read.");
        }
        FT_Face Handle = nullptr;
        if (FT_New_Memory_Face(Library, Data->GetData(), FT_Long(Data->Num()), Face.Index, &Handle) != 0)
        {
            return Fail("It is not a font this engine can read.");
        }

        struct FInstance { int32 Index; int32 Weight; int32 Width; };
        TVector<FInstance> Instances;
        FT_MM_Var* Variations = nullptr;
        if (FT_Get_MM_Var(Handle, &Variations) == 0)
        {
            for (FT_UInt Style = 0; Style < Variations->num_namedstyles; ++Style)
            {
                FInstance Instance{ int32(Style) + 1, 400, kNormalWidth };
                for (FT_UInt Axis = 0; Axis < Variations->num_axis; ++Axis)
                {
                    const int32 Value = int32(Variations->namedstyle[Style].coords[Axis] / 0x10000);
                    Instance.Weight = Variations->axis[Axis].tag == kWeightAxis ? Value : Instance.Weight;
                    Instance.Width = Variations->axis[Axis].tag == kWidthAxis ? Value : Instance.Width;
                }
                if (Face.Weight != 0 && Instance.Weight != Face.Weight)
                {
                    continue;
                }
                FInstance* Same = nullptr;
                for (FInstance& Other : Instances)
                {
                    Same = Other.Weight == Instance.Weight ? &Other : Same;
                }
                if (!Same)
                {
                    Instances.Add(Instance);
                }
                else if (Math::Abs(Instance.Width - kNormalWidth) < Math::Abs(Same->Width - kNormalWidth))
                {
                    *Same = Instance;
                }
            }
            FT_Done_MM_Var(Library, Variations);
        }
        uint16 OwnWeight = Face.Weight;
        if (OwnWeight == 0)
        {
            const TT_OS2* Table = static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(Handle, FT_SFNT_OS2));
            OwnWeight = Table && Table->usWeightClass != 0 ? Table->usWeightClass : (Handle->style_flags & FT_STYLE_FLAG_BOLD) ? uint16(700) : uint16(400);
        }
        FUIFontFace Wanted = Face;
        if (Wanted.Family.IsNone())
        {
            FString Family = Handle->family_name;
            Family.ToLower();
            Wanted.Family = FName(Family);
            Wanted.bItalic = (Handle->style_flags & FT_STYLE_FLAG_ITALIC) != 0;
        }
        FT_Done_Face(Handle);

        bool bAny = false;
        if (Instances.IsEmpty())
        {
            bAny = AddFace(Data, Wanted, 0, OwnWeight);
        }
        for (const FInstance& Instance : Instances)
        {
            bAny |= AddFace(Data, Wanted, Instance.Index, uint16(Instance.Weight));
        }
        if (!bAny)
        {
            return Fail("It has no characters to look up.");
        }
        Loaded.Add(Key);
        return true;
    }

    bool FUIFonts::AddFace(const TSharedPtr<TVector<uint8>>& Data, const FUIFontFace& Wanted, int32 Instance, uint16 Weight)
    {
        for (const TUniquePtr<FUIFace>& Face : Faces)
        {
            if (Face->Family == Wanted.Family && Face->Weight == Weight && Face->bItalic == Wanted.bItalic)
            {
                return true;
            }
        }
        FT_Face Handle = nullptr;
        if (FT_New_Memory_Face(Library, Data->GetData(), FT_Long(Data->Num()), FT_Long(Instance) << 16 | FT_Long(Wanted.Index), &Handle) != 0)
        {
            return false;
        }
        if (!Handle->charmap && FT_Select_Charmap(Handle, FT_ENCODING_APPLE_ROMAN) != 0)
        {
            FT_Done_Face(Handle);
            return false;
        }
        TUniquePtr<FUIFace> Face = MakeUnique<FUIFace>();
        Face->Data = Data;
        Face->Handle = Handle;
        Face->Family = Wanted.Family;
        Face->Weight = Weight;
        Face->bItalic = Wanted.bItalic;
        Face->bFallback = Wanted.bFallback;
        Face->bKerning = FT_HAS_KERNING(Handle);
        Faces.Add(std::move(Face));
        return true;
    }

    const FUIFont* FUIFonts::FindSize(FUIFace& Face, int32 Size)
    {
        {
            FReadScopeLock Guard(Lock);
            for (const TUniquePtr<FUIFont>& Font : Face.Sizes)
            {
                if (Font->Size == Size)
                {
                    return Font.Get();
                }
            }
        }
        FWriteScopeLock Guard(Lock);
        for (const TUniquePtr<FUIFont>& Font : Face.Sizes)
        {
            if (Font->Size == Size)
            {
                return Font.Get();
            }
        }
        Face.Sizes.Add(MakeUnique<FUIFont>(*this, Face, Size));
        return Face.Sizes.Last().Get();
    }

    const FUIFont* FUIFonts::Find(const FUIFontStyle& Style)
    {
        FUIFace* Best = nullptr;
        bool bKnownFamily = false;
        {
            FReadScopeLock Guard(Lock);
            int32 BestDistance = TNumericLimits<int32>::Max();
            const auto Consider = [&](FUIFace& Face)
            {
                constexpr int32 OtherSlant = 10000;
                const int32 Distance = Math::Abs(int32(Face.Weight) - int32(Style.Weight)) + (Face.bItalic != Style.bItalic ? OtherSlant : 0);
                if (Distance < BestDistance)
                {
                    BestDistance = Distance;
                    Best = &Face;
                }
            };
            const auto ConsiderFamily = [&](FName Family)
            {
                for (const TUniquePtr<FUIFace>& Face : Faces)
                {
                    if (Face->Family == Family)
                    {
                        bKnownFamily = true;
                        Consider(*Face);
                    }
                }
                return !bKnownFamily;
            };
            // The first family of a list that is there wins.
            if (ConsiderFamily(Style.Family) && FStringView(*Style.Family).Contains(','))
            {
                StringUtils::ForEachPart(*Style.Family, ',', [&](FStringView Part) { return ConsiderFamily(FName(Part)); });
            }
            for (const TUniquePtr<FUIFace>& Face : Faces)
            {
                if (!bKnownFamily && Face->bFallback && !Best)
                {
                    Best = Face.Get();
                }
            }
        }
        if (!bKnownFamily && !Style.Family.IsNone())
        {
            FWriteScopeLock Guard(Lock);
            if (!Missing.Contains(Style.Family))
            {
                Missing.Add(Style.Family);
                LOG_WARN("[UI] There is no font family '{}', so its text uses the default font.", *Style.Family);
            }
        }
        return Best ? FindSize(*Best, Math::Max(int32(Style.Size), 1)) : nullptr;
    }

    FUILineBreaker::FUILineBreaker(FStringView InText, const FUIFontStyle& InStyle, const FUIFont& InFont)
        : Text(InText)
        , Style(InStyle)
        , Font(InFont)
        , bCollapse(InStyle.WhiteSpace == EUIWhiteSpace::Normal || InStyle.WhiteSpace == EUIWhiteSpace::Nowrap || InStyle.WhiteSpace == EUIWhiteSpace::PreLine)
        , bWrap(InStyle.WhiteSpace == EUIWhiteSpace::Normal || InStyle.WhiteSpace == EUIWhiteSpace::PreWrap || InStyle.WhiteSpace == EUIWhiteSpace::PreLine)
        , bKeepNewlines(InStyle.WhiteSpace == EUIWhiteSpace::Pre || InStyle.WhiteSpace == EUIWhiteSpace::PreWrap || InStyle.WhiteSpace == EUIWhiteSpace::PreLine)
    {
    }

    uint32 FUILineBreaker::LastCodepoint(FStringView Text)
    {
        int32 At = Text.Len() - 1;
        while (At > 0 && (uint8(Text[At]) & 0xC0) == 0x80)
        {
            --At;
        }
        return At >= 0 ? DecodeUTF8Codepoint(Text, At) : 0;
    }

    bool FUILineBreaker::IsLastToken(int32 At, int32 End) const
    {
        if (!bCollapse || At == End)
        {
            return At == End;
        }
        for (; At < End; ++At)
        {
            if (!IsTextBlank(Text[At]) || (bKeepNewlines && Text[At] == '\n'))
            {
                return false;
            }
        }
        return true;
    }

    bool FUILineBreaker::AppendToken(FString& Line, int32& At, int32 End, bool bTrimStart) const
    {
        bool bInBlanks = IsTextBlank(Text[At]);
        for (; At < End; ++At)
        {
            const char C = Text[At];
            if (bKeepNewlines && C == '\n')
            {
                Line.AppendChar('\n');
                ++At;
                return true;
            }
            const bool bBlank = IsTextBlank(C);
            if (bBlank != bInBlanks)
            {
                if (!bCollapse)
                {
                    return false;
                }
                if (!bInBlanks)
                {
                    // Blanks after the last word stay as a single one.
                    if (IsLastToken(At, End))
                    {
                        Line.AppendChar(' ');
                    }
                    return false;
                }
                if (!bTrimStart)
                {
                    Line.AppendChar(' ');
                }
                bInBlanks = false;
            }
            if (bBlank)
            {
                if (!bCollapse)
                {
                    Line.AppendChar(' ');
                }
                continue;
            }
            const bool bUpper = Style.Transform == EUITextTransform::Uppercase && C >= 'a' && C <= 'z';
            const bool bLower = Style.Transform == EUITextTransform::Lowercase && C >= 'A' && C <= 'Z';
            Line.AppendChar(bUpper ? char(C - 'a' + 'A') : bLower ? char(C - 'A' + 'a') : C);
        }
        return false;
    }

    bool FUILineBreaker::Build(int32 Begin, float MaxWidth, float RightSpacing, bool bTrimStart, bool bAllowEmpty, FLine& Out) const
    {
        constexpr float kWidest = 16777216.0f;
        const auto RoundDown = [](float Value) { return int32(Math::Clamp(Value, -kWidest, kWidest)); };

        Out.Text.Reset();
        Out.Length = 0;
        Out.Width = 0;
        for (int32 At = Begin; At < Text.Len();)
        {
            const int32 LineLength = Out.Text.Len();
            const bool bTrim = LineLength == 0 && bTrimStart;
            const uint32 Before = LastCodepoint(Out.Text);
            int32 Next = At;
            const auto Append = [&](int32 End)
            {
                Out.Text.SetLen(LineLength);
                Next = At;
                return AppendToken(Out.Text, Next, End, bTrim);
            };
            const auto TokenWidth = [&] { return Font.Measure(FStringView(Out.Text).Mid(LineLength), Style, Before); };

            bool bBreak = Append(Text.Len());
            int32 Width = TokenWidth();
            if (bWrap && Width > RoundDown(MaxWidth - float(Out.Width) - (IsLastToken(Next, Text.Len()) ? RightSpacing : 0.0f)))
            {
                const bool bEmpty = LineLength == 0;
                if (Style.WordBreak == EUIWordBreak::BreakAll || (Style.WordBreak == EUIWordBreak::BreakWord && bEmpty))
                {
                    const int32 Room = RoundDown(MaxWidth - float(Out.Width));
                    const int32 TokenEnd = Next;
                    for (int32 End = TokenEnd;;)
                    {
                        --End;
                        while (End > At && (uint8(Text[End]) & 0xC0) == 0x80)
                        {
                            --End;
                        }
                        bool bForce = false;
                        if (End <= At)
                        {
                            if (bAllowEmpty || !bEmpty)
                            {
                                Out.Text.SetLen(LineLength);
                                return false;
                            }
                            End = At + 1;
                            while (End < TokenEnd && (uint8(Text[End]) & 0xC0) == 0x80)
                            {
                                ++End;
                            }
                            bForce = true;
                        }
                        Append(End);
                        Width = TokenWidth();
                        if (bForce || Width <= Room)
                        {
                            break;
                        }
                    }
                    bBreak = true;
                }
                else if (bAllowEmpty || !bEmpty)
                {
                    Out.Text.SetLen(LineLength);
                    return false;
                }
            }

            Out.Length += Next - At;
            Out.Width += Width;
            At = Next;
            if (bBreak && (bAllowEmpty || !Out.Text.IsEmpty()))
            {
                return false;
            }
        }
        return true;
    }
}
