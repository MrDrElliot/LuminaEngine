#pragma once

#include "Containers/Vector.h"
#include "Core/Math/Math.h"

namespace Lumina
{
    struct FGlyphOutline;

    // The distance to the edge of a glyph around every texel, where the median of RGB keeps corners sharp and alpha rounds them.
    struct RUNTIME_API FGlyphField
    {
        // Range is how many texels lie between fully outside and fully inside, and Origin the bottom left corner of the field.
        void Generate(const FGlyphOutline& Outline, const FVector2& Origin, int32 InWidth, int32 InHeight, float Range);

        int32          Width  = 0;
        int32          Height = 0;
        // RGBA rows from the top down, half way up where the edge is.
        TVector<uint8> Texels;
    };
}
