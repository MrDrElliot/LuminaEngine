#pragma once

#include "World/ECS/Registry.h"

#include "Containers/Invoke.h"
#include "Containers/FunctionRef.h"
#include <atomic>
#include "Components/Component.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Containers/Name.h"
#include "Core/Math/TransformFwd.h"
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

	// Without Links, a loaded parent link is attached at once, so its parent has to exist already.
	RUNTIME_API bool SerializeEntity(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity& Entity, FParentLinks* Links = nullptr);
	// A write skips every entity ShouldWrite refuses.
	RUNTIME_API bool SerializeRegistry(FArchive& Ar, ECS::FRegistry& Registry, bool (*ShouldWrite)(const ECS::FRegistry&, ECS::FEntity) = nullptr);

	// Queries and plain links live on Registry.GetHierarchy() and Registry.AttachChild; these also keep the world transform.
	RUNTIME_API void ReparentEntity(ECS::FRegistry& Registry, ECS::FEntity Child, ECS::FEntity Parent, bool bPreserveWorld = true);
	RUNTIME_API void RemoveFromParent(ECS::FRegistry& Registry, ECS::FEntity Child);

	RUNTIME_API void DestroyEntity(ECS::FRegistry& Registry, ECS::FEntity Entity);
	RUNTIME_API void DestroyEntityHierarchy(ECS::FRegistry& Registry, ECS::FEntity Entity);
	RUNTIME_API void DetachImmediateChildren(ECS::FRegistry& Registry, ECS::FEntity Entity);

	// A new id for a prefab node or an authored entity, the same every time for the same Seed.
	NODISCARD RUNTIME_API FName NewStableID(FStringView Seed = {});

	// Gives each entity without an SEntityGuidComponent one, derived from Seed and its index when Seed is set.
	RUNTIME_API void AssignMissingEntityGuids(ECS::FRegistry& Registry, FStringView Seed = {});

	// The current world transform composed from the nearest ancestor that has not moved, writing nothing, so any thread may call it.
	RUNTIME_API FTransform ComputeWorldTransform(const ECS::FRegistry& Registry, ECS::FEntity Entity);

	// Bevy's propagate step. Pulls every transform stamped since the last pass from the change ticks and recomposes the subtrees under them.
	RUNTIME_API void PropagateTransforms(ECS::FRegistry& Registry);

	// True when a transform was stamped since the last propagation, read from the pool's newest stamp, so a propagation point can skip.
	RUNTIME_API bool HasUnpropagatedTransforms(const ECS::FRegistry& Registry);

	// Every live entity of Pool stamped after Since, once each, gathered across workers for a large pool. A reader keeps its own Since, as a Bevy system keeps its last run.
	RUNTIME_API void CollectChangedSince(const ECS::FSparseSet& Pool, uint32 Since, TVector<ECS::FEntity>& Out);

	// Shared by every transform of a registry and read inline, so a world read knows without a lookup whether a propagation is owed.
	struct FTransformPropagation
	{
		// Stamps newer than this tick have not been carried down the hierarchy yet.
		std::atomic<uint32> PropagatedTick{ 0 };
	};

	RUNTIME_API FTransformPropagation* EnsureTransformPropagation(ECS::FRegistry& Registry);

	// The exact test the propagation uses for its flat path, so STransformComponent::bIsFlat never disagrees with it.
	RUNTIME_API bool IsEntityTransformFlat(ECS::FRegistry& Registry, ECS::FEntity Entity);

	// For a load, a raw store into LocalTransform or a bit-copied component, none of which went through mutable access. Game thread only.
	RUNTIME_API void MarkTransformDirty(ECS::FRegistry& Registry, ECS::FEntity Entity);

	RUNTIME_API FQuat    GetEntityRotation(ECS::FRegistry& Registry, ECS::FEntity Entity);
	RUNTIME_API FVector3 GetEntityScale(ECS::FRegistry& Registry, ECS::FEntity Entity);
	RUNTIME_API void     SetEntityScale(ECS::FRegistry& Registry, ECS::FEntity Entity, const FVector3& Scale);

	// The single world to local conversion, since writing WorldTransform directly is discarded at the next resolve.
	RUNTIME_API void SetEntityWorldTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& WorldTransform);

	// Rotates in world space against the parent's current world rotation, computed without a lock so parallel writers of disjoint entities may call it.
	RUNTIME_API void SetEntityWorldRotation(ECS::FRegistry& Registry, ECS::FEntity Entity, const FQuat& WorldRotation);

	// Bevy's set_if_neq for a transform. Writes, and so stamps, only when the value differs, and reports whether it did.
	RUNTIME_API bool SetEntityLocalTransformIfChanged(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& LocalTransform);

	RUNTIME_API bool EntityHasTag(const FName& Tag, ECS::FRegistry& Registry, ECS::FEntity Entity);

	// A tag lives only in its own per-tag storage, so this walks those and never the unnamed one.
	RUNTIME_API void ForEachEntityTag(const ECS::FRegistry& Registry, ECS::FEntity Entity, TFunctionRef<void(const FName&)> Func);

	// The first tag, for callers that treat an entity as carrying one, or None.
	NODISCARD RUNTIME_API FName GetEntityTag(const ECS::FRegistry& Registry, ECS::FEntity Entity);

	// Replaces every tag the entity carries with Tag, or clears them all for None.
	RUNTIME_API void SetEntityTag(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& Tag);

	RUNTIME_API void ClearEntityTag(ECS::FRegistry& Registry, ECS::FEntity Entity);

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
		for (Lumina::ECS::FSparseSet* StoragePtr : Registry.GetActiveStorages())
		{
		    const Lumina::ECS::FComponentTypeID ID = StoragePtr->GetTypeInfo().TypeID;
		    Lumina::ECS::FSparseSet& Storage = *StoragePtr;
			if (Storage.Contains(Entity))
			{
				if (CStruct* Struct = FindComponentStructByTypeId(ID))
				{
					Invoke(Func, Storage.GetRaw(Entity), Storage, Struct);
				}
			}
		}
	}

}
