#pragma once

#include "Renderer/RHITexture.h"

namespace Breakout
{
    using namespace Lumina;

    // Half resolution color chain, which is the shape a bloom or blur pyramid needs.
    class FMipChain
    {
    public:

        static constexpr uint32 kMaxLevels = 12;

        void Initialize(const FUIntVector2& BaseExtent, uint32 LevelCount, EFormat Format, const char* DebugName);
        void Shutdown();

        NODISCARD RHI::FTextureH Texture(uint32 Level) const { return Levels[Level].Texture; }
        NODISCARD uint32 SampledSlot(uint32 Level) const { return Levels[Level].SampledSlot; }

        NODISCARD FVector2 TexelSize(uint32 Level) const
        {
            return { 1.0f / float(Extents[Level].x), 1.0f / float(Extents[Level].y) };
        }

    private:

        RHI::FManagedTexture Levels[kMaxLevels];
        FUIntVector2         Extents[kMaxLevels] {};
        uint32               Count = 0;
    };
}
