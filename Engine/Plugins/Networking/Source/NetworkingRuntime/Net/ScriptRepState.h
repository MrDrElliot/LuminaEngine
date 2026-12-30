#pragma once

#include "Platform/GenericPlatform.h"
#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectHandle.h"

namespace Lumina
{
    // Host, what the clients were last told of each followed field of a component or script, made once it first changes.
    struct FRepFieldSnapshot
    {
        TVector<uint8>  Bytes;
        TVector<uint32> Offsets;   // NumFields + 1 entries
        TVector<uint32> Changed;   // the property change each field last took part in

        // The change it had to be sent whole at, 0 when its fields have been enough.
        uint32 WholeAt = 0;

        // Every value as it was then.
        TVector<uint8> Whole;

        // The pool's tick for when the entity got the component, so taking it away and giving it back shows.
        uint32 AddedTick = 0;

        uint32 Num() const { return Offsets.IsEmpty() ? 0u : (uint32)Offsets.Num() - 1u; }
        uint32 FieldSize(uint32 Index) const { return Offsets[Index + 1] - Offsets[Index]; }
        const uint8* FieldData(uint32 Index) const { return Bytes.GetData() + Offsets[Index]; }

        bool IsNews(uint32 Index, const FNetField& Field, uint32 Since, ENetRecipient To) const
        {
            // What was sent whole left out the fields only some clients may have.
            const bool bInWhole = WholeAt > Since && Field.Audience == ENetAudience::Everyone;
            return Changed[Index] > (bInWhole ? WholeAt : Since) && Field.Reaches(To);
        }

        bool HasNewsSince(TSpan<const FNetField> Fields, uint32 Since, ENetRecipient To) const
        {
            bool bNews = WholeAt > Since;
            for (uint32 Index = 0; Index < Num() && !bNews; ++Index)
            {
                bNews = IsNews(Index, Fields[Index], Since, To);
            }
            return bNews;
        }
    };

    // Host, everything that changed about an entity since clients got it whole, from the map or in a spawn.
    struct FComponentRepState
    {
        static constexpr uint32 UnknownParent = Constants::kIndexNoneU32;

        // By wire index, only the components written since.
        THashMap<uint32, FRepFieldSnapshot> LastSent;

        // The change tick clients got it whole at, which tells a component added since from one it came with.
        uint32 ToldTick = 0;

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

        // The parent the clients were last told of, 0 for none, and the change it became that at.
        uint32 ParentGuid = UnknownParent;
        uint32 ParentAt   = 0;
    };
}
