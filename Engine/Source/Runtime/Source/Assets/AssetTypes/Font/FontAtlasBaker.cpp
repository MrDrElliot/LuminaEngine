#include "RuntimePCH.h"
#include "FontAtlasBaker.h"

#include "Containers/Algorithm.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Font.h"
#include "GlyphField.h"
#include "GlyphOutline.h"
#include "TaskSystem/TaskSystem.h"

#include <ft2build.h>
#include FT_FREETYPE_H

namespace Lumina
{
    namespace
    {
        constexpr float kTexelsPerEm = 48.0f;

        // Texels from fully outside to fully inside, which a tile also keeps free on every side so that its field never clips.
        constexpr int32 kRange       = 4;

        // Texels between two tiles, so that sampling one never picks up another.
        constexpr int32 kGutter      = 1;
        constexpr int32 kAtlasWidth  = 1024;

        struct FCodepointRange
        {
            uint32 First;
            uint32 Last;
        };

        constexpr FCodepointRange kPrintable[] = { { 0x20, 0x7E }, { 0xA0, 0xFF } };

        // One glyph of the face, which several characters may share.
        struct FTile
        {
            uint32        GlyphIndex = 0;
            FGlyphOutline Outline;
            FGlyphField   Field;
            FVector2      Origin = FVector2(0.0f);
            int32         X      = 0;
            int32         Y      = 0;
            int32         Width  = 0;
            int32         Height = 0;
        };

        bool ReadTiles(CFont* Font, TVector<FTile>& Tiles, TVector<int32>& TileOf)
        {
            FT_Library Library = nullptr;
            if (FT_Init_FreeType(&Library) != 0)
            {
                return false;
            }

            FT_Face Face = nullptr;
            if (FT_New_Memory_Face(Library, Font->FontData.GetData(), static_cast<FT_Long>(Font->FontData.Num()), 0, &Face) == 0)
            {
                for (const FCodepointRange& Range : kPrintable)
                {
                    for (uint32 Codepoint = Range.First; Codepoint <= Range.Last; ++Codepoint)
                    {
                        const uint32 GlyphIndex = FT_Get_Char_Index(Face, Codepoint);
                        const auto   Known      = Algo::FindIf(Tiles, [&](const FTile& Tile) { return Tile.GlyphIndex == GlyphIndex; });
                        const int32  Index      = static_cast<int32>(Known - Tiles.begin());
                        if (Known == Tiles.end())
                        {
                            FTile Tile;
                            Tile.GlyphIndex = GlyphIndex;
                            if (!Tile.Outline.Read(Face, GlyphIndex, kTexelsPerEm))
                            {
                                continue;
                            }
                            Tiles.Add(Move(Tile));
                        }

                        Font->Glyphs.Add({ .Codepoint = Codepoint });
                        TileOf.Add(Index);
                    }
                }

                const float UnitsPerEm = static_cast<float>(Math::Max<int32>(Face->units_per_EM, 1));
                Font->LineHeight = static_cast<float>(Face->height) / UnitsPerEm;
                Font->Ascender   = static_cast<float>(Face->ascender) / UnitsPerEm;
                Font->Descender  = static_cast<float>(Face->descender) / UnitsPerEm;
                FT_Done_Face(Face);
            }
            FT_Done_FreeType(Library);
            return !Tiles.IsEmpty();
        }

        // Places the tiles on shelves, the tallest first so that little is left above them, and returns the height that takes.
        int32 PlaceTiles(TVector<FTile>& Tiles)
        {
            TVector<FTile*> Tallest;
            for (FTile& Tile : Tiles)
            {
                const FVector2 Size = Tile.Outline.Max - Tile.Outline.Min;
                // Only a damaged font has a glyph that does not fit across the atlas.
                if (!(Size.x > 0.0f && Size.y > 0.0f && Math::Max(Size.x, Size.y) < static_cast<float>(kAtlasWidth - 2 * (kRange + kGutter))))
                {
                    continue;
                }
                Tile.Origin = Tile.Outline.Min - FVector2(static_cast<float>(kRange));
                Tile.Width  = static_cast<int32>(Math::Ceil(Size.x)) + 2 * kRange;
                Tile.Height = static_cast<int32>(Math::Ceil(Size.y)) + 2 * kRange;
                Tallest.Add(&Tile);
            }
            Algo::StableSort(Tallest, [](const FTile* A, const FTile* B) { return A->Height > B->Height; });

            int32 X      = kGutter;
            int32 Y      = kGutter;
            int32 Bottom = kGutter;
            for (FTile* Tile : Tallest)
            {
                if (X + Tile->Width + kGutter > kAtlasWidth)
                {
                    X = kGutter;
                    Y = Bottom;
                }
                Tile->X = X;
                Tile->Y = Y;
                X      += Tile->Width + kGutter;
                Bottom  = Math::Max(Bottom, Y + Tile->Height + kGutter);
            }
            return Math::AlignUp(Bottom, 4);
        }
    }

    bool BakeFontAtlas(CFont* Font)
    {
        if (Font == nullptr || Font->FontData.IsEmpty())
        {
            return false;
        }

        TVector<FTile> Tiles;
        TVector<int32> TileOf;
        Font->Glyphs.Reset();
        if (!ReadTiles(Font, Tiles, TileOf))
        {
            return false;
        }

        Font->DistanceRange = static_cast<float>(kRange);
        Font->AtlasWidth    = kAtlasWidth;
        Font->AtlasHeight   = static_cast<uint32>(PlaceTiles(Tiles));

        // Zeroed, so that the gutters read as fully outside.
        Font->AtlasPixels.Reset();
        Font->AtlasPixels.SetNum(static_cast<int32>(Font->AtlasWidth * Font->AtlasHeight * 4), 0);

        // A cook or a test may bake a font before there are any workers.
        Jobs::ParallelForOrSerial(static_cast<uint32>(Tiles.Num()), Jobs::IsRuntimeRunning() ? 1 : UINT32_MAX, [&](uint32 Index)
        {
            FTile& Tile = Tiles[static_cast<int32>(Index)];
            if (Tile.Width == 0)
            {
                return;
            }

            Tile.Outline.FindBoundary();
            Tile.Field.Generate(Tile.Outline, Tile.Origin, Tile.Width, Tile.Height, static_cast<float>(kRange));
            for (int32 Row = 0; Row < Tile.Height; ++Row)
            {
                uint8* To = &Font->AtlasPixels[((Tile.Y + Row) * kAtlasWidth + Tile.X) * 4];
                Memory::Memcpy(To, &Tile.Field.Texels[Row * Tile.Width * 4], static_cast<size_t>(Tile.Width) * 4);
            }
        }, 1);

        const FVector2 PerTexel(1.0f / static_cast<float>(Font->AtlasWidth), 1.0f / static_cast<float>(Font->AtlasHeight));
        for (int32 i = 0; i < Font->Glyphs.Num(); ++i)
        {
            const FTile& Tile  = Tiles[TileOf[i]];
            FFontGlyph&  Glyph = Font->Glyphs[i];
            Glyph.Advance = Tile.Outline.Advance;
            if (Tile.Width != 0)
            {
                const FVector2 Size(static_cast<float>(Tile.Width), static_cast<float>(Tile.Height));
                const FVector2 TopLeft     = FVector2(static_cast<float>(Tile.X), static_cast<float>(Tile.Y)) * PerTexel;
                const FVector2 BottomRight = TopLeft + Size * PerTexel;
                const FVector2 PlaneMin    = Tile.Origin / kTexelsPerEm;
                const FVector2 PlaneMax    = (Tile.Origin + Size) / kTexelsPerEm;
                Glyph.AtlasUV = FVector4(TopLeft.x, TopLeft.y, BottomRight.x, BottomRight.y);
                Glyph.Plane   = FVector4(PlaneMin.x, PlaneMin.y, PlaneMax.x, PlaneMax.y);
            }
        }

        // PostLoad never runs for a font made in memory, so nothing else would build this.
        Font->BuildGlyphLookup();
        return true;
    }
}
