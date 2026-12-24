#pragma once

#include "Containers/Vector.h"
#include "Format.h"

namespace Lumina::BlockCompression
{
    // How hard the encoder searches. Every level writes the same format at the same size.
    enum class EEffort : uint8
    {
        Fast,
        Normal,
        High,
        Highest,
    };

    constexpr uint32 kBlockSide = 4;
    constexpr uint32 kTexelsPerBlock = kBlockSide * kBlockSide;

    // Texels are sixteen RGBA8 values, row by row. An opaque block always decodes to an alpha of exactly 255.
    RUNTIME_API void EncodeBC7Block(const uint8* Texels, EEffort Effort, uint8* OutBlock);
    // Alpha is ignored and always decodes as opaque.
    RUNTIME_API void EncodeBC1Block(const uint8* Texels, EEffort Effort, uint8* OutBlock);
    // Values are 0 to 255 and may be fractional, so linearized color keeps its precision.
    RUNTIME_API void EncodeBC4Block(const float* Values, EEffort Effort, uint8* OutBlock);

    // A whole RGBA8 image to BC1 or BC7 across the workers, repeating the last row and column into partial blocks.
    RUNTIME_API TVector<uint8> Encode(EFormat Format, const uint8* Texels, uint32 Width, uint32 Height, EEffort Effort);

    // One BC1, BC4, BC5 or BC7 block to sixteen RGBA8 texels, or false for any other format.
    RUNTIME_API bool DecodeBlock(EFormat Format, const uint8* Block, uint8* OutTexels);
}
