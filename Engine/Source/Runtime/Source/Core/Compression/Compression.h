#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"

namespace Lumina::Compression
{
    // The frame carries a checksum, so a damaged one fails to decompress instead of returning wrong bytes.
    RUNTIME_API bool CompressZstd(TSpan64<const uint8> Source, int32 Level, TVector<uint8>& Out);

    // Succeeds only when the frame is intact and fills Out exactly.
    RUNTIME_API bool DecompressZstd(TSpan64<const uint8> Source, TSpan64<uint8> Out);

    // How many bytes a frame decompresses to, or -1 when Source does not start with one that says.
    NODISCARD RUNTIME_API int64 GetZstdDecompressedSize(TSpan64<const uint8> Source);
}
