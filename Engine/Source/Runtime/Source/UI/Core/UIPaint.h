#pragma once

#include "Core/Math/Matrix/Matrix.h"
#include "UI/Core/UIElement.h"

namespace Lumina
{
    enum class EUIQuad : uint32 { Fill, Glyph, Image, Border, Shadow, Linear, Radial, Conic };

    // One rectangle the GPU draws, laid out exactly like FUIQuad in UICommon.slang.
    struct alignas(32) FUIQuad
    {
        // In pixels, from the corner of the element while cached and from the corner of the page once recorded.
        FVector2 Position{ 0.0f, 0.0f };
        FVector2 Size{ 0.0f, 0.0f };
        FVector2 UV{ 0.0f, 0.0f };
        FVector2 UVSize{ 1.0f, 1.0f };
        // Rounded corners clockwise from the top left, in half pixels up to 32767 of them.
        uint16   Radius[4] = {};
        // Premultiplied.
        uint32   Color = 0;
        // The kind in the low four bits, then the picture or the page of the atlas.
        uint32   Source = 0;
        // Where the rest of it starts in the extra values, counted from one so that zero means nothing.
        uint32   Extra = 0;
        // The transform in the low half and the clip area in the high one.
        uint32   Place = 0;

        void SetRadius(int32 Corner, float Pixels) { Radius[Corner] = uint16(Math::Clamp(Pixels * 2.0f + 0.5f, 0.0f, 65535.0f)); }
        NODISCARD static uint32 MakeSource(EUIQuad Kind, uint32 Picture) { return uint32(Kind) | Picture << 4; }
    };
    static_assert(sizeof(FUIQuad) == 64);

    // What one element draws, kept until something about it changes.
    struct FUIPaintCache
    {
        TVector<FUIQuad>  Quads;
        TVector<FVector4> Extras;
        // Different every time the element is painted.
        uint64            Version = 0;
        // The last quads are what the mask image of the element looks like.
        int32             NumMasks = 0;
        // How many times as large as laid out it shows, which letters and drawings are made for.
        float             Detail = 1.0f;
        // Everything the other quads cover, as left, top, right and bottom.
        FVector4          Bounds{ 0.0f, 0.0f, 0.0f, 0.0f };

        NODISCARD int32 NumShown() const { return Quads.Num() - NumMasks; }
    };
}
