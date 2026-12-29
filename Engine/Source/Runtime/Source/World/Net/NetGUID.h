#pragma once

#include "World/ECS/Registry.h"

#include "Platform/GenericPlatform.h"
#include "Containers/HashTable.h"
#include "Core/Object/ObjectMacros.h"
#include "NetGUID.generated.h"

namespace Lumina
{
    // Stable, peer-agnostic network identity for an entity. 0 == invalid.
    REFLECT()
    struct RUNTIME_API SNetGUID
    {
        GENERATED_BODY()

        PROPERTY(ReadOnly, NoSerialize)
        uint32 Value = 0;

        constexpr SNetGUID() = default;
        constexpr explicit SNetGUID(uint32 InValue) : Value(InValue) {}

        constexpr bool IsValid() const { return Value != 0; }
        constexpr bool operator==(const SNetGUID& Other) const { return Value == Other.Value; }
        constexpr bool operator!=(const SNetGUID& Other) const { return Value != Other.Value; }

        static constexpr SNetGUID Invalid() { return SNetGUID{}; }
    };

    // Stable pre-placed NetGUIDs occupy [1, NetGUID_DynamicStart) and server-spawned ones start there.
    inline constexpr uint32 NetGUID_DynamicStart = 0x80000000u;

    // Per-world NetGUID and entity map, with stable ids derived identically on every peer and dynamic ids allocated by the server.
    struct FNetGUIDTable
    {
        THashMap<uint32, ECS::FEntity> GuidToEntity;
        uint32                    NextDynamic = NetGUID_DynamicStart;

        void Register(SNetGUID Guid, ECS::FEntity Entity)
        {
            if (Guid.IsValid())
            {
                GuidToEntity[Guid.Value] = Entity;
            }
        }

        void Unregister(SNetGUID Guid)
        {
            if (Guid.IsValid())
            {
                GuidToEntity.Remove(Guid.Value);
            }
        }

        NODISCARD ECS::FEntity Find(SNetGUID Guid) const
        {
            auto It = GuidToEntity.Find(Guid.Value);
            return It != nullptr ? (*It) : ECS::NullEntity;
        }

        NODISCARD SNetGUID AllocateDynamic()
        {
            const uint32 Allocated = NextDynamic++;
            if (NextDynamic == 0)
            {
                NextDynamic = NetGUID_DynamicStart;
            }
            return SNetGUID{ Allocated };
        }
    };

    // Which entities' states name an id, so each can be asked for again when that id's entity arrives late or comes back.
    struct FNetReferences
    {
        THashMap<uint32, TVector<uint32>> HoldersOf;
        TVector<uint32>                   Named;

        void Name(uint32 NetId)
        {
            if (NetId != 0)
            {
                Named.Add(NetId);
            }
        }

        // Whatever was named since the last call was read out of Holder's state.
        void Assign(uint32 Holder)
        {
            for (const uint32 NetId : Named)
            {
                HoldersOf[NetId].AddUnique(Holder);
            }
            Named.Reset();
        }

        NODISCARD TVector<uint32> TakeHoldersOf(uint32 NetId)
        {
            TVector<uint32> Holders;
            HoldersOf.RemoveAndCopyValue(NetId, Holders);
            return Holders;
        }
    };
}
