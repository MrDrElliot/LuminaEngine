#pragma once

#include "Containers/HashTable.h"
#include "Containers/Name.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "World/ECS/Registry.h"

namespace Lumina
{
    class CPrefab;
    class FNetArchive;
    struct FNetWorldState;

    // How a node of a prefab the host spawned comes to be on a client.
    enum class ENetPrefabNode : uint8
    {
        Shared, // made with the rest, unless the spawn says it is not there or comes by itself
        Local,  // made with the rest, and each peer's own from then on
        Apart,  // the host's alone, or streamed in with a level
    };

    // The nodes of one prefab depth first, the same on every peer that has the same version of it, so a spawn names a node by its place.
    struct FNetPrefabLayout
    {
        struct FNode
        {
            // In the prefab's own registry.
            ECS::FEntity    Entity = ECS::NullEntity;
            int32           Parent = Constants::kIndexNone;

            // One past the last node below it.
            int32           End    = 0;
            ENetPrefabNode  Kind   = ENetPrefabNode::Shared;

            // Something on it names an entity, which goes by another handle in a placed copy.
            bool            bNamesEntities = false;

            // Its replicated components, by wire index.
            TVector<uint32> Components;
        };

        TStrongObjectPtr<CPrefab> Prefab;
        uint32                    Revision = 0;
        uint16                    Hash     = 0;
        TVector<FNode>            Nodes;

        // By SPrefabInstanceComponent::StableID.
        THashMap<FName, int32>    PlaceOf;
    };

    // What one spawn message makes, an entity alone or a prefab's node with what still hangs from it as the prefab has it.
    struct FNetSpawnPart
    {
        // Null for an entity made from scratch.
        const FNetPrefabLayout* Layout = nullptr;

        // The first entity's place in the layout.
        int32                   Top = 0;

        // By place from Top on, null where the host has none.
        TVector<ECS::FEntity>   Entities;

        // Each entity the message is about with its index in Entities, parents first. The rest are the host's own, there for what refers to them.
        template<typename TFunc>
        void ForEachBrought(TFunc&& Func) const
        {
            for (int32 Index = 0; Index < Entities.Num(); ++Index)
            {
                if (Entities[Index] != ECS::NullEntity && (Index == 0 || Layout->Nodes[Top + Index].Kind == ENetPrefabNode::Shared)) { Func(Entities[Index], Index); }
            }
        }
    };

    // Client, an entity a spawn made and the id it goes by.
    struct FNetArrival
    {
        ECS::FEntity Entity = ECS::NullEntity;
        uint32       Guid   = 0;
    };

    // The entities a spawn message is about, in its order.
    struct FNetSpawnNodes
    {
        CPrefab*                Prefab = nullptr;

        // Null for an entity made from scratch, or when this peer has no prefab like the host's.
        const FNetPrefabLayout* Layout = nullptr;

        // Every node a copy gets, in the prefab's own registry, those that are each peer's own too.
        TVector<ECS::FEntity>   Nodes;

        // Those the host named, as nodes of the prefab, or null for an entity made from scratch.
        TVector<FNetArrival>    Named;
    };

    namespace Net
    {
        // Host, everything a client gets along with Entity.
        FNetSpawnPart GatherSpawnPart(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity);

        // Host, which prefab and which of its nodes, with the id of each.
        void WriteSpawnPart(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetSpawnPart& Part);

        // False when the message is malformed or this peer has another version of the prefab.
        NETWORKINGRUNTIME_API bool ReadSpawnPart(FNetArchive& Ar, FNetWorldState& State, uint32 Guid, FNetSpawnNodes& Out);

        // Client, makes the entities with parents first, or fails when this peer has another version of the prefab. OutMade holds what is this peer's own too.
        bool MakeSpawnPart(FNetArchive& Ar, ECS::FRegistry& Registry, FNetWorldState& State, uint32 Guid, TVector<FNetArrival>& OutNamed, TVector<ECS::FEntity>& OutMade);
    }
}
