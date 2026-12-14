#pragma once
#include "Platform/GenericPlatform.h"
#include "MaterialSampleColorSpace.generated.h"

namespace Lumina
{
    // How a texture sample reads its texture, overriding the color space the texture was imported with.
    REFLECT()
    enum class EMaterialSampleColorSpace : uint8
    {
        FromTexture,
        SRGB,
        Linear,
        NormalMap,
    };
}
