#include "RuntimePCH.h"
#include "PhysicsComponent.h"

#include "StaticMeshComponent.h"
#include "World/ECS/Registry.h"

#include <atomic>

namespace Lumina
{
    bool Physics::HasCollider(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return Registry.HasAny<SBoxColliderComponent, SSphereColliderComponent, SCapsuleColliderComponent, SCylinderColliderComponent,
                               STaperedCapsuleColliderComponent, STaperedCylinderColliderComponent, SPlaneColliderComponent,
                               SDynamicMeshColliderComponent, STerrainColliderComponent, SCompoundColliderComponent,
                               SMeshColliderComponent>(Entity);
    }

    FString SRigidBodyComponent::GetSetupWarning(const ECS::FRegistry& Registry, ECS::FEntity Entity) const
    {
        return Physics::HasCollider(Registry, Entity) ? FString() : FString("It has no collider, so nothing ever touches it. Add one, such as a Box Collider.");
    }

    FString SMeshColliderComponent::GetSetupWarning(const ECS::FRegistry& Registry, ECS::FEntity Entity) const
    {
        const SStaticMeshComponent* Shown = Registry.TryGet<ECS::Read<SStaticMeshComponent>>(Entity);
        if (Mesh == nullptr && (Shown == nullptr || Shown->StaticMesh == nullptr))
        {
            return "It has no mesh, and the entity has no Static Mesh to take one from.";
        }
        const SRigidBodyComponent* Body = Registry.TryGet<ECS::Read<SRigidBodyComponent>>(Entity);
        const bool bMoves = Body != nullptr && Body->BodyType == EBodyType::Dynamic;
        return bMoves && !bConvex ? FString("A dynamic body cannot use the mesh's exact triangles. Turn on Convex, or make the body static or kinematic.") : FString();
    }

    FString SPhysicsConstraintComponent::GetSetupWarning(const ECS::FRegistry& Registry, ECS::FEntity Entity) const
    {
        if (!Registry.HasAny<SRigidBodyComponent>(Entity))
        {
            return "It joins this entity's body to another, but the entity has no Rigid Body.";
        }
        const bool bTargetHasBody = TargetEntity.IsNull() || (Registry.IsValid(TargetEntity) && Registry.HasAny<SRigidBodyComponent>(TargetEntity));
        return bTargetHasBody ? FString() : FString("Its target has no Rigid Body to join to.");
    }

    void SDynamicMeshColliderComponent::Commit(TVector<FVector3>&& Positions, TVector<uint32>&& Indices)
    {
        Commit(Move(Positions), Move(Indices), {}, {});
    }

    void SDynamicMeshColliderComponent::Commit(TVector<FVector3>&& Positions, TVector<uint32>&& Indices, TVector<uint8>&& TriangleSurfaces, TVector<FName>&& Surfaces)
    {
        TSharedPtr<FDynamicMeshCollisionInput> Input = MakeShared<FDynamicMeshCollisionInput>();
        Input->Positions        = Move(Positions);
        Input->Indices          = Move(Indices);
        Input->TriangleSurfaces = Move(TriangleSurfaces);
        Input->Surfaces         = Move(Surfaces);
        AtomicStore(&PendingTriangles, Move(Input));
        (void)std::atomic_ref<uint32>(GeometryVersion).fetch_add(1u, std::memory_order_release);
    }

    TSharedPtr<FDynamicMeshCollisionInput> SDynamicMeshColliderComponent::TakeNewTriangles()
    {
        // The version check spares an untouched collider the exchange's lock.
        const uint32 Version = LoadGeometryVersion();
        if (Version == TakenGeometryVersion)
        {
            return nullptr;
        }
        TakenGeometryVersion = Version;
        return AtomicExchange(&PendingTriangles, TSharedPtr<FDynamicMeshCollisionInput>());
    }

    uint32 SDynamicMeshColliderComponent::LoadGeometryVersion() const
    {
        return std::atomic_ref<uint32>(const_cast<uint32&>(GeometryVersion)).load(std::memory_order_acquire);
    }
}
