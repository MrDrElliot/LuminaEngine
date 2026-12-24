#pragma once

#include "Containers/Span.h"

namespace Lumina::Compression
{
    // Decompresses a whole zlib stream, and succeeds only when it is intact and fills Out exactly.
    RUNTIME_API bool InflateZlib(TSpan64<const uint8> Source, TSpan64<uint8> Out);
}
