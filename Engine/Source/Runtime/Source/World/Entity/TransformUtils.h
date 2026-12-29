#pragma once

#include "Core/Math/TransformFwd.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
	struct STransformComponent;
	struct SGlobalTransformComponent;
}

namespace Lumina::ECS
{
	class FRegistry;
}

namespace Lumina::ECS::Utils
{
	// Queries and plain links live on Registry.GetHierarchy() and Registry.AttachChild; these also keep the world transform.
	RUNTIME_API void ReparentEntity(ECS::FRegistry& Registry, ECS::FEntity Child, ECS::FEntity Parent, bool bPreserveWorld = true);

	// Moves every child of Entity to the world root where it stands.
	RUNTIME_API void DetachImmediateChildren(ECS::FRegistry& Registry, ECS::FEntity Entity);

	// The current world transform composed from the nearest ancestor that has not moved, writing nothing, so any thread may call it.
	RUNTIME_API FTransform ComputeWorldTransform(const ECS::FRegistry& Registry, ECS::FEntity Entity);

	// The local transform that places Entity at World under its parent's current world transform.
	RUNTIME_API FTransform WorldToLocal(const ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& World);

	// Bevy's TransformHelper, for a system whose query names both transform components.
	template<typename TQuery> requires requires (const TQuery& Q) { Q.template RegistryFor<>(); }
	FTransform ComputeWorldTransform(const TQuery& Query, ECS::FEntity Entity)
	{
		return ComputeWorldTransform(Query.template RegistryFor<STransformComponent, SGlobalTransformComponent>(), Entity);
	}

	template<typename TQuery> requires requires (const TQuery& Q) { Q.template RegistryFor<>(); }
	FTransform WorldToLocal(const TQuery& Query, ECS::FEntity Entity, const FTransform& World)
	{
		return WorldToLocal(Query.template RegistryFor<STransformComponent, SGlobalTransformComponent>(), Entity, World);
	}

	// Bevy's propagate step. Pulls every transform stamped since the last pass from the change ticks and recomposes the subtrees under them.
	RUNTIME_API void PropagateTransforms(ECS::FRegistry& Registry);

	// True when a transform was stamped since the last propagation, read from the pool's newest stamp, so a propagation point can skip.
	RUNTIME_API bool HasUnpropagatedTransforms(const ECS::FRegistry& Registry);

	// The single world to local conversion, since only propagation writes the global transform.
	RUNTIME_API void SetEntityWorldTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& WorldTransform);

	// The same, giving the entity a transform when it has none and doing nothing for one that is gone.
	RUNTIME_API void PlaceEntity(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& WorldTransform);

	// Bevy's set_if_neq for a transform. Writes, and so stamps, only when the value differs, and reports whether it did.
	RUNTIME_API bool SetEntityLocalTransformIfChanged(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& LocalTransform);

	// Bevy's transform interpolation, which CWorld runs around FixedUpdate. Restore before the steps, record after each, ease every frame.
	RUNTIME_API void RestoreInterpolatedTransforms(ECS::FRegistry& Registry);
	RUNTIME_API void RecordInterpolatedTransforms(ECS::FRegistry& Registry);
	RUNTIME_API void EaseInterpolatedTransforms(ECS::FRegistry& Registry, float Alpha);
}
