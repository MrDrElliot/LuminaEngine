#pragma once

#include "World/ECS/Registry.h"


#include <atomic>
#include "Core/Math/Math.h"
#include "Core/Threading/Thread.h"
#include "DirtyComponent.h"
#include "Core/Math/Transform.h"
#include "World/Entity/EntityUtils.h"
#include "TransformComponent.generated.h"

namespace Lumina
{
    struct FPropertyChangedEvent;

    // Gameplay writes Local, relative to the parent. As in Bevy, mutable access is the change, and PropagateTransforms carries it into WorldTransform.
    REFLECT(Component, HideInComponentList, ScriptFastCalls)
    struct RUNTIME_API CACHE_ALIGN STransformComponent
    {
        GENERATED_BODY()
    
        friend class CWorld;

        // World reads and writes walk the parent chain, so a query filter never proves two transform writers apart.
        static constexpr bool ReachesOtherEntities = true;

        // Every renderer, physics and navigation sync asks which transforms changed since it last looked.
        static constexpr bool AlwaysTrackChanges = true;
    
        STransformComponent() = default;
        explicit STransformComponent(const FTransform& InTransform)
            : LocalTransform(InTransform)
            , WorldTransform(InTransform)
        {}
    
        FUNCTION()
        FVector3 GetLocalLocation() const { return LocalTransform.GetLocation(); }

        FUNCTION()
        FQuat GetLocalRotation() const { return LocalTransform.GetRotation(); }

        FUNCTION()
        FVector3 GetLocalScale()    const { return LocalTransform.GetScale(); }

        FUNCTION()
        FVector3 GetLocalRotationAsEuler() const
        {
            return Math::Degrees(Math::EulerAngles(LocalTransform.GetRotation()));
        }

        FUNCTION()
        void SetLocalLocation(const FVector3& InLocation)
        {
            LocalTransform.SetLocation(InLocation);
        }

        // Both at once, for a caller placing an entity.
        void SetLocalLocationAndRotation(const FVector3& InLocation, const FQuat& InRotation)
        {
            LocalTransform.SetLocation(InLocation);
            LocalTransform.SetRotation(InRotation);
        }

        FUNCTION()
        void AddLocalLocation(const FVector3& Delta)
        {
            LocalTransform.Translate(Delta);
        }

        FUNCTION()
        void SetLocalRotation(const FQuat& InRotation)
        {
            LocalTransform.SetRotation(InRotation);
        }

        FUNCTION()
        void SetLocalRotationFromEuler(const FVector3& EulerDegrees)
        {
            LocalTransform.SetRotationFromEuler(EulerDegrees);
        }

        FUNCTION()
        void AddLocalRotationFromEuler(const FVector3& EulerDegrees)
        {
            LocalTransform.Rotate(EulerDegrees);
        }

        FUNCTION()
        void AddYaw(float Degrees)
        {
            LocalTransform.AddYawRadians(Math::Radians(Degrees));
        }

        // Clamps the pitch it ends at, measured nose down from the horizon the way a positive Degrees turns it.
        FUNCTION()
        void AddPitch(float Degrees, float ClampMin = -89.9f, float ClampMax = 89.9f)
        {
            const float Current = -Math::Degrees(Math::Asin(Math::Clamp(LocalTransform.GetForward().y, -1.0f, 1.0f)));
            const float Target = Math::Clamp(Current + Degrees, ClampMin, ClampMax);
            LocalTransform.AddPitchRadians(Math::Radians(Target - Current));
        }

        FUNCTION()
        void SetLocalScale(const FVector3& InScale)
        {
            LocalTransform.SetScale(InScale);
        }

        // What the last propagation wrote, a frame behind for a child whose ancestor moved since. A flat entity's is its local transform.
        FORCEINLINE const FTransform& GetWorldTransform() const
        {
            return bIsFlat ? LocalTransform : WorldTransform;
        }

        FUNCTION()
        FVector3 GetWorldLocation() const { return GetWorldTransform().GetLocation(); }

        FUNCTION()
        FQuat GetWorldRotation() const { return GetWorldTransform().GetRotation(); }

        FUNCTION()
        FVector3 GetWorldScale() const { return GetWorldTransform().GetScale(); }

        // Composed on demand because storing the matrix cost 64 bytes on every entity, paid by every pass striding this pool.
        FUNCTION()
        FMatrix4 GetWorldMatrix() const { return GetWorldTransform().GetMatrix(); }

        FUNCTION()
        FVector3 GetWorldForward() const { return GetWorldTransform().GetForward(); }

        FUNCTION()
        FVector3 GetWorldRight() const { return GetWorldTransform().GetRight(); }

        FUNCTION()
        FVector3 GetWorldUp() const { return GetWorldTransform().GetUp(); }

        // A point in this entity's space to world space, from the propagated pose like every World getter.
        FUNCTION()
        FVector3 TransformPosition(const FVector3& LocalPoint) const { return GetWorldTransform().TransformPosition(LocalPoint); }

        // Scaled and rotated but not moved, for offsets and extents.
        FUNCTION()
        FVector3 TransformVector(const FVector3& LocalVector) const { return GetWorldTransform().TransformVector(LocalVector); }

        // Rotated only, so a unit direction stays unit.
        FUNCTION()
        FVector3 TransformDirection(const FVector3& LocalDirection) const { return GetWorldTransform().TransformDirection(LocalDirection); }

        FUNCTION()
        FQuat TransformRotation(const FQuat& LocalRotation) const { return GetWorldTransform().TransformRotation(LocalRotation); }

        FUNCTION()
        FVector3 InverseTransformPosition(const FVector3& WorldPoint) const { return GetWorldTransform().InverseTransformPosition(WorldPoint); }

        FUNCTION()
        FVector3 InverseTransformVector(const FVector3& WorldVector) const { return GetWorldTransform().InverseTransformVector(WorldVector); }

        FUNCTION()
        FVector3 InverseTransformDirection(const FVector3& WorldDirection) const { return GetWorldTransform().InverseTransformDirection(WorldDirection); }

        FUNCTION()
        FQuat InverseTransformRotation(const FQuat& WorldRotation) const { return GetWorldTransform().InverseTransformRotation(WorldRotation); }

        // The largest world scale axis, which is what physics sizes a sphere, capsule or cylinder by.
        float GetWorldMaxScale() const
        {
            const FVector3 S = GetWorldScale();
            return Math::Max(S.x, Math::Max(S.y, S.z));
        }

        // The current world transform, walking up to the highest ancestor moved since the last propagation. Writes nothing and takes no lock.
        FUNCTION(NoSuppressGCTransition)
        FTransform ComputeWorldTransform() const
        {
            // A transform never bound to a registry has no hierarchy, so its world transform is its local one.
            if (bIsFlat || Registry == nullptr)
            {
                return LocalTransform;
            }

            // Nothing was stamped since the last propagation in the common case, so the propagated value is exact.
            const ECS::FSparseSet* Pool = Registry->FindStorage(ECS::GetComponentTypeID<STransformComponent>());
            if (Propagation != nullptr && Pool != nullptr && !Pool->HasAnyChangeSince(Propagation->PropagatedTick.load(std::memory_order_acquire)))
            {
                return WorldTransform;
            }

            return ECS::Utils::ComputeWorldTransform(*Registry, Entity);
        }

        // A transform with no parent is its own world transform, so only a parented one pays for the parent's inverse.
        FUNCTION(NoSuppressGCTransition)
        void SetWorldTransform(const FTransform& InTransform)
        {
            if (bIsFlat || Registry == nullptr)
            {
                SetLocalTransform(InTransform);
                return;
            }
            ECS::Utils::SetEntityWorldTransform(*Registry, Entity, InTransform);
        }

        FUNCTION(NoSuppressGCTransition)
        void SetWorldLocation(const FVector3& InLocation)
        {
            FTransform World = ComputeWorldTransform();
            World.SetLocation(InLocation);
            SetWorldTransform(World);
        }

        // Both at once, so a caller placing an entity resolves its parent once rather than twice.
        void SetWorldLocationAndRotation(const FVector3& InLocation, const FQuat& InRotation)
        {
            FTransform World = ComputeWorldTransform();
            World.SetLocation(InLocation);
            World.SetRotation(InRotation);
            SetWorldTransform(World);
        }

        // Rotation against the parent's current world rotation, which leaves the origin in place, so no lock and no decompose.
        FUNCTION(NoSuppressGCTransition)
        void SetWorldRotation(const FQuat& InRotation)
        {
            if (bIsFlat || Registry == nullptr)
            {
                SetLocalRotation(InRotation);
                return;
            }
            ECS::Utils::SetEntityWorldRotation(*Registry, Entity, InRotation);
        }

        FUNCTION(NoSuppressGCTransition)
        void SetWorldScale(const FVector3& InScale)
        {
            FTransform World = ComputeWorldTransform();
            World.SetScale(InScale);
            SetWorldTransform(World);
        }

        FUNCTION()
        void SetLocalTransform(const FTransform& InTransform)
        {
            LocalTransform = InTransform;
        }

        // A property editor stores into LocalTransform's bytes directly, which no mutable access saw.
        void PostEditChange(const FPropertyChangedEvent& Event)
        {
            if (Registry != nullptr)
            {
                ECS::Utils::MarkTransformDirty(*Registry, Entity);
            }
        }
    
        // Relative to the parent, like every Local getter.
        FUNCTION()
        FVector3 GetLocalForward() const
        {
            return LocalTransform.GetForward();
        }

        FUNCTION()
        FVector3 GetLocalRight() const
        {
            return LocalTransform.GetRight();
        }

        FUNCTION()
        FVector3 GetLocalUp() const
        {
            return LocalTransform.GetUp();
        }


        // Rewires the self-referential pointers after duplication or post-load.
        void Bind(ECS::FRegistry& InRegistry, ECS::FEntity InEntity)
        {
            Registry = &InRegistry;
            Entity = InEntity;
            Propagation = ECS::Utils::EnsureTransformPropagation(InRegistry);

            // Re-derived because a bit-copied flag describes the source entity's hierarchy.
            bIsFlat = ECS::Utils::IsEntityTransformFlat(InRegistry, InEntity);
        }
        
        // The simulated pose coming back from the solver.
        void SetFromPhysics(const FVector3& Location, const FQuat& Rotation)
        {
            LocalTransform.SetLocation(Location);
            LocalTransform.SetRotation(Rotation);
        }

    public:

        /** Local-space transform relative to the entity's parent (or world if no parent). */
        PROPERTY(Editable, Category = "Transform")
        FTransform LocalTransform;

        // Never read directly; a flat entity leaves it stale. See GetWorldTransform.
        FTransform WorldTransform;

        // Cached "not linked in the registry hierarchy", which makes the world transform the local one. Only true is a claim.
        bool bIsFlat = false;

    private:

        ECS::FRegistry*                          Registry    = nullptr;
        ECS::FEntity                             Entity      = ECS::NullEntity;
        const ECS::Utils::FTransformPropagation* Propagation = nullptr;
    };

    // CACHE_ALIGN stops the parallel resolve false-sharing, and the size is quantized to 64 so only a cut across a boundary helps (next is 128 to 64).
    static_assert(sizeof(STransformComponent) == 128,
        "STransformComponent changed size. It is quantized to 64B; see the note above before adjusting this.");
}
