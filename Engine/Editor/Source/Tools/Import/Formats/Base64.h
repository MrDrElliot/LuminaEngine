#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"

namespace Lumina::Import
{
    // Appends the bytes Encoded stands for, up to its padding. Returns false at a character that is not part of the alphabet.
    bool AppendBase64(FStringView Encoded, TVector<uint8>& OutBytes);
}
