#pragma once
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Templates/Optional.h"
#include "Platform/GenericPlatform.h"

namespace Lumina::RectPacker
{
    struct FPackSettings
    {
        uint32 MaxSize = 4096;

        // Empty texels kept on every side of each rectangle.
        uint32 Padding = 0;

        // Rounding each padded slot to 4 keeps every compressed block inside one rectangle.
        uint32 Alignment = 1;

        bool bPowerOfTwo = true;
    };

    struct FPackResult
    {
        FUIntVector2 Size = FUIntVector2(0u);

        // Top-left corner of each rectangle's content, in the order the sizes were given.
        TVector<FUIntVector2> Positions;
    };

    // Grows the sheet until every size fits, and is unset when they cannot fit within MaxSize.
    RUNTIME_API TOptional<FPackResult> Pack(TSpan<const FUIntVector2> Sizes, const FPackSettings& Settings);
}
