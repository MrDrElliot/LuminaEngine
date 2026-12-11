#pragma once

#include "World/Entity/Components/EntityTags.h"

#include "EntitySystem.h"
#include "StampedEntityCache.h"
#include "Core/Object/ObjectMacros.h"
#include "World/Entity/Components/ModelComponent.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "ModelSystem.generated.h"

namespace Lumina
{
    // Stamped so a recycled entity slot never reads as already queued by a stale pass.
    struct FModelDirtyMark
    {
        ECS::FEntity Owner = ECS::NullEntity;
        uint32       Stamp = 0;
    };

    /** Meshes every SModelComponent whose mesh or settings moved, and every one a load left unbuilt. */
    REFLECT()
    class RUNTIME_API CModelSystem : public CEntitySystem
    {
        GENERATED_BODY()

        friend struct FModelSystemTestAccess;

    public:

        void Configure() override;
        void OnUpdate(const SSystemContext& Context) override;

        /** Restages the model's mesh and queues its commit, for callers that cannot wait for this system's next pass. A collider gets the same triangles. */
        static bool Rebuild(SModelComponent& Model, SDynamicMeshComponent& Mesh, SDynamicMeshColliderComponent* Collider);

        /** Rebuilds and publishes on the calling thread with the fast build profile, for a tool dragging the geometry. */
        static bool RebuildImmediate(SModelComponent& Model, SDynamicMeshComponent& Mesh, SDynamicMeshColliderComponent* Collider);

    private:

        // A model only needs a look when it was written, added or loaded, or when a collider arrived after its build.
        using FChangedModels = ECS::TQuery<ECS::Read<SModelComponent>, ECS::Read<SDynamicMeshComponent>, ECS::Changed<SModelComponent>, ECS::Allow<SInheritedDisabledTag>>;
        using FNewColliders  = ECS::TQuery<ECS::Read<SModelComponent>, ECS::Read<SDynamicMeshComponent>, ECS::Added<SDynamicMeshColliderComponent>, ECS::Allow<SInheritedDisabledTag>>;

        // Fills DirtyScratch, ColliderScratch and MaterialScratch from ChangedModels and NewColliders, with no rebuild side effects.
        void GatherDirty();

        // A collider that arrived after its model's build gets the model's triangles, and the mesh is left alone.
        static void CommitCollision(const SModelComponent& Model, SDynamicMeshColliderComponent& Collider);

        FChangedModels ChangedModels;
        FNewColliders  NewColliders;
        ECS::TQuery<ECS::Write<SModelComponent>, ECS::Write<SDynamicMeshComponent>, ECS::Allow<SInheritedDisabledTag>> Builds;
        ECS::TQuery<ECS::Write<SDynamicMeshColliderComponent>, ECS::Allow<SInheritedDisabledTag>> Colliders;
        TVector<ECS::FEntity> DirtyScratch;
        TVector<ECS::FEntity> ColliderScratch;
        TVector<ECS::FEntity> MaterialScratch;

        // O(1) membership test for DirtyScratch, so NewColliders never rescans it per entity.
        TStampedEntityCache<FModelDirtyMark> DirtyLookup;
    };
}
