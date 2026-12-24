#pragma once

#include "Containers/Vector.h"
#include "Core/Math/Math.h"

struct FT_FaceRec_;

namespace Lumina
{
    // The outline of a glyph in atlas texels, its curves cut into segments too short to tell from them.
    struct RUNTIME_API FGlyphOutline
    {
        struct FSegment
        {
            FVector2 Start;
            FVector2 End;
            // The direction of the curve itself at either end, which a chord only approximates.
            FVector2 StartDirection;
            FVector2 EndDirection;
        };

        // The part of the boundary between two corners, measured by the channels it is given.
        struct FStroke
        {
            int32    First    = 0;
            int32    Num      = 0;
            uint8    Channels = 0;
            bool     bHasEnds = false;
            // Halfway between the direction at either end and that of the stroke it meets there.
            FVector2 StartBisector;
            FVector2 EndBisector;
        };

        static constexpr uint8 kAllChannels = 0b111;

        // False when the face has nothing to show for the glyph. One without ink reads as having no contours.
        bool Read(FT_FaceRec_* Face, uint32 GlyphIndex, float TexelsPerEm);

        // Fills Boundary and Strokes from the contours, which needs no face and so can run on any thread.
        void FindBoundary();

        // As the font draws them, closed but free to overlap and to run either way, and where each one ends.
        TVector<FSegment> Contours;
        TVector<int32>    Loops;

        // What separates the inside from the outside, with the inside to its left.
        TVector<FSegment> Boundary;
        TVector<FStroke>  Strokes;

        FVector2 Min     = FVector2(0.0f);
        FVector2 Max     = FVector2(0.0f);
        // In ems, unlike everything else.
        float    Advance = 0.0f;
    };
}
