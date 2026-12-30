#pragma once

#include "Platform/GenericPlatform.h"
#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandle.h"

namespace Lumina
{
    // Server-only transient last-sent bytes of each Sync field, so an unchanged field is not resent. Flat, with two allocations per component.
    struct FRepFieldSnapshot
    {
        TVector<uint8>  Bytes;
        TVector<uint32> Offsets;   // NumFields + 1 entries
        TVector<uint32> Changed;   // the property change each field last took part in

        // The change the entity gained the component at.
        uint32 Added = 0;

        // Every value as it was then, kept only for a component gained after clients first held the entity.
        TVector<uint8> Whole;

        uint32 Num() const { return Offsets.IsEmpty() ? 0u : (uint32)Offsets.Num() - 1u; }
        uint32 FieldSize(uint32 Index) const { return Offsets[Index + 1] - Offsets[Index]; }
        const uint8* FieldData(uint32 Index) const { return Bytes.GetData() + Offsets[Index]; }

        bool HasNewsSince(uint32 Since) const
        {
            return Added > Since || Algo::AnyOf(Changed, [Since](uint32 At) { return At > Since; });
        }
    };

    struct FComponentRepState
    {
        THashMap<uint32, FRepFieldSnapshot> LastSent;

        struct FRemoved
        {
            uint32 WireIndex = 0;
            uint32 At        = 0;
        };

        // Replicated components this entity has lost and the change it lost each at, so a client that has not heard can still be told.
        TVector<FRemoved> Removed;

        // Keyed by script handle rather than index, since removing a script shifts the ones after it.
        THashMap<FObjectHandle, FRepFieldSnapshot> ScriptLastSent;

        // When each script field last went out, only kept for scripts with a rate-limited field.
        THashMap<FObjectHandle, TVector<double>> ScriptFieldSentTime;

        // The parent the clients were last told of, 0 for none.
        uint32 ParentGuid = 0;
    };
}
