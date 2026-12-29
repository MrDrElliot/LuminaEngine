#pragma once

#include "Containers/String.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    class FNetArchive;

    // Digests of everything two peers must agree on to read each other's bytes, C++ and C# alike, so a build that differs is refused instead of going out of sync.
    struct RUNTIME_API FNetSchema
    {
        // The netcode's own version, for the bytes it writes by hand.
        uint32 Format     = 0;
        // The fields of every component.
        uint32 Components = 0;
        // The Sync fields and RPC arguments of every entity script.
        uint32 Scripts    = 0;
        // The fields of every C++ net message. A C# one carries its layout in the id it is sent under.
        uint32 Messages   = 0;

        // Walks every reflected type, so once per session rather than per peer.
        static FNetSchema Build(uint32 Format);

        void Serialize(FNetArchive& Ar);
        uint32 GetHash() const;

        // Which parts differ, in words for a log.
        FString Difference(const FNetSchema& Other) const;

        bool operator==(const FNetSchema& Other) const = default;
    };
}
