#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"

namespace Lumina
{
    // An image read as heights from 0 to 1 off its red channel, with no flip and no sRGB curve.
    struct RUNTIME_API FTerrainHeightImage
    {
        int32          Width  = 0;
        int32          Height = 0;
        TVector<float> Heights;

        // Leaves the image empty and fills OutError when the file cannot be read as heights.
        bool Load(FStringView FilePath, FString& OutError);
        bool IsEmpty() const { return Heights.IsEmpty(); }

        // Bilinear, with U and V from 0 to 1 across the image and clamped at its edges.
        float Sample(float U, float V) const;
    };
}
