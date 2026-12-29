#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Serialization/Archiver.h"
#include "World/ECS/Registry.h"

namespace Lumina::SaveGame
{
    // Remembers which entities came from the level, the ones a save can find again by id and record as destroyed.
    RUNTIME_API void RecordLevelEntities(ECS::FRegistry& Registry);

    RUNTIME_API bool IsLevelEntity(ECS::FRegistry& Registry, ECS::FEntity Entity);

    // Writes the registry's save game state, or reads one into the live registry, by the archive's direction.
    RUNTIME_API bool SerializeRegistry(FArchive& Ar, ECS::FRegistry& Registry);

    // One streamed level's state, found again by each entity's id in the level file, so it outlives an unload and an edit to the level.
    RUNTIME_API void WriteStreamedLevel(TVector<uint8>& Out, ECS::FRegistry& Registry, TSpan<const ECS::FEntity> Entities, TSpan<const FName> Ids);

    // False when the level is damaged or misses an entity the save has alive, which only streaming it in again brings back.
    RUNTIME_API bool ReadStreamedLevel(const TVector<uint8>& In, ECS::FRegistry& Registry, TSpan<const ECS::FEntity> Entities, TSpan<const FName> Ids);
}
