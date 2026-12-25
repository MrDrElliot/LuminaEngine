#include "CookCache.h"

#include "Core/Math/Hash/Hash.h"

namespace Lumina
{
    uint64 FCookCache::MakeKey(uint64 SourceContentHash, uint32 EngineVersion)
    {
        if (SourceContentHash == 0)
        {
            return 0;
        }
        const uint64 Parts[] = { SourceContentHash, kCookStamp, EngineVersion };
        return Hash::GetHash64(Parts, sizeof(Parts), 0x434F4F4B45445631ull);
    }

    bool FCookCache::Load(uint64 Key, TVector<uint8>& OutBytes)
    {
        const bool bHit = Packages.Load(Key, OutBytes);
        ++(bHit ? Hits : Misses);
        return bHit;
    }

    void FCookCache::Store(uint64 Key, const TVector<uint8>& Bytes)
    {
        Packages.Store(Key, Bytes);
    }
}
