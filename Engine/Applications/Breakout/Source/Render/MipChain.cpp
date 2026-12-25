#include "MipChain.h"

namespace Breakout
{
    void FMipChain::Initialize(const FUIntVector2& BaseExtent, uint32 LevelCount, EFormat Format,
        const char* DebugName)
    {
        Shutdown();

        Count = Math::Min(LevelCount, kMaxLevels);

        for (uint32 Level = 0; Level < Count; ++Level)
        {
            Extents[Level] =
            {
                Math::Max(1u, BaseExtent.x >> (Level + 1u)),
                Math::Max(1u, BaseExtent.y >> (Level + 1u)),
            };

            Levels[Level] = RHI::Textures::Create(RHI::FManagedTextureDesc
            {
                .Width         = Extents[Level].x,
                .Height        = Extents[Level].y,
                .Format        = Format,
                .bRenderTarget = true,
                .DebugName     = DebugName,
            });
        }
    }

    void FMipChain::Shutdown()
    {
        for (uint32 Level = 0; Level < Count; ++Level)
        {
            if (Levels[Level].IsValid())
            {
                RHI::Textures::Release(Levels[Level]);
            }
        }
        Count = 0;
    }
}
