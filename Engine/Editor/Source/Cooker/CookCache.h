#pragma once

#include "Containers/Vector.h"
#include "Core/DerivedData/DerivedDataStore.h"
#include "Lumina.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    // Packages from earlier cooks, so an asset whose inputs have not changed ships again without being loaded and saved.
    class EDITOR_API FCookCache
    {
    public:
        // Bump for a cook logic change that does not come with a new LUMINA_VERSION_NUM.
        static constexpr uint32 kCookStamp = 3;

        explicit FCookCache(FString Directory) : Packages(Move(Directory)) {}

        // Mixes in the engine version, so a build never ships what another one cooked. Zero is never cached.
        static uint64 MakeKey(uint64 SourceContentHash, uint32 EngineVersion = LUMINA_VERSION_NUM);

        bool Load(uint64 Key, TVector<uint8>& OutBytes);
        void Store(uint64 Key, const TVector<uint8>& Bytes);

        NODISCARD uint32 GetHits() const { return Hits; }
        NODISCARD uint32 GetMisses() const { return Misses; }

    private:
        FDerivedDataStore Packages;
        uint32            Hits   = 0;
        uint32            Misses = 0;
    };
}
