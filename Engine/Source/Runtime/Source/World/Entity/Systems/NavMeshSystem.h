#pragma once

#include "World/Entity/Components/EntityTags.h"

#include "EntitySystem.h"
#include "DebugDrawSystem.h"
#include "SignificanceSystem.h"
#include "AI/Navigation/NavTypes.h"
#include "Containers/Vector.h"
#include "Core/Math/AABB.h"
#include "Core/Object/ObjectMacros.h"
#include "Memory/SmartPtr.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/FoliageComponent.h"
#include "World/Entity/Components/NavLinkComponent.h"
#include "World/Entity/Components/NavMeshComponent.h"
#include "World/Entity/Components/NavModifierComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "NavMeshSystem.generated.h"

namespace Lumina
{
    struct FNavSourceTracker;

    // Owns SNavMeshComponent lifecycle: rehydrate, drain bakes, rebuild on Tiles change.
    REFLECT()
    class RUNTIME_API CNavMeshSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        CNavMeshSystem();
        ~CNavMeshSystem() override;

        // Paused stage required so editor-mode ticks for bake button, debug draw, dirty detection.
        void Configure() override;

        // Source tracking runs every frame, so a volume added later finds it current.
        bool HasWork(const SSystemContext&) override { return true; }

        void OnStartup(const SExclusiveContext& Context) override;
        void OnUpdate(const SSystemContext& Context) override;
        void OnTeardown(const SExclusiveContext& Context) override;

        // The colliders and authored volumes that feed the navmesh, walked by the helpers in the .cpp.
        struct FSourceQueries
        {
            template<typename T, typename... TBeside>
            using TSource = ECS::TQuery<ECS::Read<T>, ECS::Read<SGlobalTransformComponent>, ECS::Optional<ECS::Read<TBeside>>...>;

            // Terrain collision lives in static body groups, which a disabled terrain keeps, so its source stays too.
            template<typename T, typename... TBeside>
            using TStaticGroupSource = ECS::TQuery<ECS::Read<T>, ECS::Read<SGlobalTransformComponent>, ECS::Allow<SInheritedDisabledTag>, ECS::Optional<ECS::Read<TBeside>>...>;

            TSource<SBoxColliderComponent>                                  Boxes;
            TSource<SSphereColliderComponent>                               Spheres;
            TSource<SMeshColliderComponent, SStaticMeshComponent>           MeshColliders;
            TSource<SDynamicMeshColliderComponent>                          DynamicMeshColliders;
            TSource<SCapsuleColliderComponent>                              Capsules;
            TSource<SCylinderColliderComponent>                             Cylinders;
            TSource<SCharacterPhysicsComponent>                             Characters;
            TSource<SCompoundColliderComponent>                             Compounds;
            TSource<SNavModifierComponent>                                  Modifiers;
            TSource<SNavLinkComponent>                                      Links;
            TStaticGroupSource<STerrainColliderComponent, STerrainComponent> TerrainColliders;

            ECS::TQuery<ECS::Read<SFoliageComponent>, ECS::Allow<SInheritedDisabledTag>>               Foliage;
            ECS::TQuery<ECS::Read<STerrainColliderComponent>, ECS::Allow<SInheritedDisabledTag>>       TerrainPool;

            // Lookups only, each strict to its one component, for what a source reads beside its collider.
            ECS::TQuery<ECS::Read<SRigidBodyComponent>, ECS::Allow<SInheritedDisabledTag>>             RigidBodies;
            ECS::TQuery<ECS::Read<STerrainComponent>, ECS::Allow<SInheritedDisabledTag>>               Terrains;

            // Declares the read; a source asks the pool's change ticks whether it moved.
            ECS::TQuery<ECS::Read<SGlobalTransformComponent>, ECS::Allow<SInheritedDisabledTag>>             Transforms;
        };

    private:

        ECS::TQuery<ECS::Write<SNavMeshComponent>, ECS::Optional<ECS::Read<SGlobalTransformComponent>>, ECS::Allow<SInheritedDisabledTag>> Volumes;
        FSourceQueries                             SourceQueries;
        TRes<FSignificanceState>                   SignificanceState;
        TRes<FDebugDrawState>                      DrawState;
        TUniquePtr<FNavSourceTracker>              Tracker;
    };

    class CWorld;
    class FNavMesh;

    // Navigation helpers, each asking the ready SNavMeshComponent that serves the place it is asked about.
    namespace Nav
    {
        using FNavMeshQuery = ECS::TQuery<ECS::Read<SNavMeshComponent>, ECS::Allow<SInheritedDisabledTag>>;

        struct FNavVolume
        {
            ECS::FEntity Entity;
            FName        Agent;
            FNavMesh*    Mesh = nullptr;
            SAABB        Bounds;
        };

        // The ready volumes of this moment, one for each level or kind of agent, gathered once for any number of lookups from any thread.
        class RUNTIME_API FNavVolumes
        {
        public:

            explicit FNavVolumes(const FNavMeshQuery& NavMeshes);
            explicit FNavVolumes(CWorld* World);

            bool IsEmpty() const { return Volumes.IsEmpty(); }

            // The volume nearest From, then nearest To. An unnamed agent prefers a volume with no agent name and settles for any, where a named one takes only its own.
            const FNavVolume* Find(FName Agent, const FVector3& From, const FVector3& To) const;
            FNavMesh* FindMesh(FName Agent, const FVector3& From, const FVector3& To) const;
            FNavMesh* FindMesh(FName Agent, const FVector3& At) const { return FindMesh(Agent, At, At); }

        private:

            template<typename TView>
            void Gather(TView&& View);

            TInlineVector<FNavVolume, 4> Volumes;
        };

        // Carries a volume baked in its level's own space to where the level is placed. Tiles only ever move, so a turned or scaled level bakes again.
        RUNTIME_API void PlaceVolume(SNavMeshComponent& Volume, const FTransform& Placement);

        RUNTIME_API bool FindPath(const FNavMeshQuery& NavMeshes, const FVector3& Start, const FVector3& End, const FNavQueryFilter& Filter, FNavPath& Out, FName Agent = FName());
        RUNTIME_API bool ProjectPoint(const FNavMeshQuery& NavMeshes, const FVector3& World, const FVector3& Extents, const FNavQueryFilter& Filter, FVector3& Out, FName Agent = FName());
        RUNTIME_API bool Raycast(const FNavMeshQuery& NavMeshes, const FVector3& Start, const FVector3& End, const FNavQueryFilter& Filter, SNavRaycastResult& Out, FName Agent = FName());

        RUNTIME_API bool IsReady(CWorld* World, FName Agent = FName());

        // Flags every navmesh volume for an async rebuild next tick and returns how many were flagged.
        RUNTIME_API int32 RequestRebuild(CWorld* World);

        RUNTIME_API bool FindPath(CWorld* World, const FVector3& Start, const FVector3& End, FNavPath& Out, FName Agent = FName());

        // MaxCorners bounds the result to what the caller stores; a longer route comes back truncated.
        RUNTIME_API bool FindPath(CWorld* World, const FVector3& Start, const FVector3& End, int32 MaxCorners, FNavPath& Out, FName Agent = FName());
        RUNTIME_API bool ProjectPoint(CWorld* World, const FVector3& Point, const FVector3& Extents, FVector3& Out, FName Agent = FName());
        /** Returns false when the query could not run at all; Out.bHit says whether a wall blocked the walk. */
        RUNTIME_API bool Raycast(CWorld* World, const FVector3& Start, const FVector3& End, SNavRaycastResult& Out, FName Agent = FName());

        /** True when the straight line from From to To stays on walkable surface the whole way. */
        RUNTIME_API bool IsWalkableLine(CWorld* World, const FVector3& From, const FVector3& To, FName Agent = FName());

        /** Random walkable point inside (Origin, Radius). */
        RUNTIME_API bool FindRandomReachablePoint(CWorld* World, const FVector3& Origin, float Radius, FVector3& Out, FName Agent = FName());

        RUNTIME_API bool IsReachable(CWorld* World, const FVector3& From, const FVector3& To, FName Agent = FName());

        /** Returns negative when no path exists. */
        RUNTIME_API float PathLength(CWorld* World, const FVector3& From, const FVector3& To, FName Agent = FName());

        /** Visualize an FNavPath via the World's debug drawer. Lift offsets the polyline above the mesh. */
        RUNTIME_API void DrawPath(CWorld* World, const FNavPath& Path, const FVector4& Color, float Thickness = 3.0f, float Lift = 0.15f, float Duration = 0.0f);

        /** Convenience: FindPath + DrawPath. Returns true if a (possibly partial) path was found and drawn. */
        RUNTIME_API bool DrawDebugPath(CWorld* World, const FVector3& From, const FVector3& To, const FVector4& Color, float Duration = 0.0f, FName Agent = FName());
    }
}
