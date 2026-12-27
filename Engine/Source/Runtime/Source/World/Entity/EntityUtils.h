#pragma once

#include "World/ECS/Registry.h"

#include "Containers/Invoke.h"
#include "Containers/FunctionRef.h"
#include "Components/Component.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Containers/Name.h"
#include "Core/Serialization/Archiver.h"


namespace Lumina
{
	class CObject;
	class CStruct;
}

namespace Lumina::ECS::Utils
{
	// Parent links read before every entity of a batch exists, attached together once they all do.
	struct FParentLinks
	{
		struct FLink
		{
			ECS::FEntity Child;
			ECS::FEntity Parent;
			uint32       SiblingIndex = 0;
		};

		TVector<FLink> Links;

		// Each legacy child's next sibling, the only order a file older than REGISTRY_PARENT_LINKS kept. Goes with that format.
		THashMap<ECS::FEntity, ECS::FEntity> LegacyNextSibling;

		// Attaches every link whose parent is live, siblings in their saved order.
		RUNTIME_API void Apply(ECS::FRegistry& Registry);
	};

	// Whether a write leaves out one entity's component, by type id.
	using FOmitComponent = TFunction<bool(ECS::FEntity, uint32)>;

	// Without Links, a loaded parent link is attached at once, so its parent has to exist already.
	RUNTIME_API bool SerializeEntity(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity& Entity, FParentLinks* Links = nullptr, const FOmitComponent& Omit = {});
	// A write skips every entity ShouldWrite refuses.
	RUNTIME_API bool SerializeRegistry(FArchive& Ar, ECS::FRegistry& Registry, bool (*ShouldWrite)(const ECS::FRegistry&, ECS::FEntity) = nullptr,
		const FOmitComponent& Omit = {});

	RUNTIME_API void DestroyEntityHierarchy(ECS::FRegistry& Registry, ECS::FEntity Entity);

	// Editor state, derived data, level membership and the entity's own id, which belong to one entity and never travel with a copy of it.
	NODISCARD RUNTIME_API bool IsEntityLocalComponent(uint32 ID);

	// Marked by CWorld::SetEntityTransient, while a streamed entity carries the same tag only because its level brings it back.
	NODISCARD RUNTIME_API bool IsMarkedTransient(const ECS::FRegistry& Registry, ECS::FEntity Entity);

	// The subtree below Root without what a level instance in it streamed in, which that instance brings back on its own.
	RUNTIME_API void ForEachOwnedDescendant(const ECS::FRegistry& Registry, ECS::FEntity Root, TFunctionRef<void(ECS::FEntity)> Func);

	// Deep copy that remaps relationships and entity handles, clearing any that escape the copied set and AlreadyInDest.
	RUNTIME_API void CopyEntities(ECS::FRegistry& Source, ECS::FRegistry& Dest, THashMap<ECS::FEntity, ECS::FEntity>& OutMap,
		const TVector<ECS::FEntity>* SourceEntities = nullptr, bool (*ExtraSkipStorage)(uint32) = nullptr,
		const THashMap<ECS::FEntity, ECS::FEntity>* AlreadyInDest = nullptr);

	// A new id for a prefab node or an authored entity, the same every time for the same Seed.
	NODISCARD RUNTIME_API FName NewStableID(FStringView Seed = {});

	// Gives each saved entity without an SEntityGuidComponent one, derived from Seed and its index when Seed is set.
	RUNTIME_API void AssignMissingEntityGuids(ECS::FRegistry& Registry, FStringView Seed = {});

	NODISCARD RUNTIME_API bool EntityHasTag(const ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& Tag);

	// A tag lives only in its own per-tag storage, so this walks those and never the unnamed one.
	RUNTIME_API void ForEachEntityTag(const ECS::FRegistry& Registry, ECS::FEntity Entity, TFunctionRef<void(const FName&)> Func);

	// The first tag, for callers that treat an entity as carrying one, or None.
	NODISCARD RUNTIME_API FName GetEntityTag(const ECS::FRegistry& Registry, ECS::FEntity Entity);

	// Replaces every tag the entity carries with Tag, or clears them all for None.
	RUNTIME_API void SetEntityTag(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& Tag);

	// Moves tags a copy or a replicated spawn left in the unnamed storage into their per-tag storages.
	RUNTIME_API void RebuildTagStorages(ECS::FRegistry& Registry);

	RUNTIME_API bool HasComponent(ECS::FRegistry& Registry, ECS::FEntity Entity, const CStruct* Type);

	// Remaps every reflected entity field through Map, leaving hierarchy links alone. Unmapped ids stay unless bClearUnmapped.
	RUNTIME_API void RemapEntityReferences(ECS::FRegistry& Registry, ECS::FEntity Entity, const THashMap<ECS::FEntity, ECS::FEntity>& Map, bool bClearUnmapped);
	RUNTIME_API void RemapEntityReferences(CObject* Object, const THashMap<ECS::FEntity, ECS::FEntity>& Map, bool bClearUnmapped);
	RUNTIME_API void RemapEntityReferences(const CStruct* Struct, void* Value, const THashMap<ECS::FEntity, ECS::FEntity>& Map, bool bClearUnmapped);

	// Appends every non-null entity RemapEntityReferences would rewrite, duplicates included.
	RUNTIME_API void CollectEntityReferences(ECS::FRegistry& Registry, ECS::FEntity Entity, TVector<ECS::FEntity>& Out);

	template<typename TFunc>
	requires(std::is_invocable_v<TFunc, void*, ECS::FSparseSet&, CStruct*>)
	void ForEachComponent(ECS::FRegistry& Registry, ECS::FEntity Entity, TFunc&& Func)
	{
		for (ECS::FSparseSet* Storage : Registry.GetActiveStorages())
		{
			if (Storage->Contains(Entity))
			{
				if (CStruct* Struct = FindComponentStructByTypeId(Storage->GetTypeInfo().TypeID))
				{
					Invoke(Func, Storage->GetRaw(Entity), *Storage, Struct);
				}
			}
		}
	}
}
