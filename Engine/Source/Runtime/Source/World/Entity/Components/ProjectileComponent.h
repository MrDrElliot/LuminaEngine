#pragma once

#include "Containers/Optional.h"
#include "World/ECS/Registry.h"
#include "World/ECS/EventMeta.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "Physics/PhysicsTypes.h"
#include "ProjectileComponent.generated.h"

namespace Lumina
{
    // A projectile struck something, queued for systems and fanned out to the projectile's OnHit.
    REFLECT(Event)
    struct RUNTIME_API SProjectileHitEvent
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        ECS::FEntity Projectile = ECS::NullEntity;

        PROPERTY(Hidden)
        ECS::FEntity HitEntity = ECS::NullEntity;

        PROPERTY(Hidden)
        FVector3 Point;

        PROPERTY(Hidden)
        FVector3 Normal;

        PROPERTY(Hidden)
        float Damage = 0.0f;
    };

    // A projectile swept forward each frame so it cannot tunnel, reporting the first hit through OnHit.
    REFLECT(Component, Category = "Gameplay")
    struct RUNTIME_API SProjectileComponent
    {
        GENERATED_BODY()

        // Sends the projectile off again after a hit, for a ricochet or a pooled projectile.
        FUNCTION()
        void Launch(const FVector3& NewVelocity)
        {
            Velocity = NewVelocity;
            ++Launches;
        }

        FUNCTION()
        bool HasHit() const { return Rest.IsSet() && Rest->Launch == Launches; }

        /** World-space velocity in meters per second. */
        PROPERTY(Editable, Sync, Category = "Projectile")
        FVector3 Velocity;

        /** Multiplier on world gravity. 0 = travels in a straight line. */
        PROPERTY(Editable, Sync, Category = "Projectile")
        float GravityScale = 0.0f;

        /** Sweep radius in meters. 0 = a thin ray; larger fits a bigger/faster projectile. */
        PROPERTY(Editable, Sync, Category = "Projectile", ClampMin = 0.0f)
        float Radius = 0.0f;

        /** Carried in the hit event; gameplay decides how to apply it. */
        PROPERTY(Editable, Category = "Projectile")
        float Damage = 0.0f;

        /** Collision layers the projectile can hit. */
        PROPERTY(Editable, Sync, Category = "Projectile")
        ECollisionProfiles CollisionMask = ECollisionProfiles::Static | ECollisionProfiles::Dynamic;

        /** Destroy the projectile entity on its first hit. */
        PROPERTY(Editable, Sync, Category = "Projectile")
        bool bDestroyOnHit = true;

        /** Entity that fired this projectile; the sweep ignores it so it never hits its own shooter. */
        PROPERTY(Editable, Sync, Category = "Projectile")
        ECS::FEntity Instigator = ECS::NullEntity;

        /** Fired once when the projectile hits something. */
        PROPERTY(Hidden)
        TScriptDelegate<SProjectileHitEvent> OnHit;

        // Counted rather than flagged, so a client resting on its own hit sees the host send the projectile off again.
        PROPERTY(Hidden, Sync)
        uint32 Launches = 0;

        // Where the last hit left the projectile, which the system stops sweeping until the next launch.
        struct FRest
        {
            FVector3 Location;

            // From there to the closest spot the sweep fits clear of the surface.
            FVector3 LiftOff;

            uint32   Launch = 0;
        };
        TOptional<FRest> Rest;
    };

    template<>
    struct TEventFanOut<SProjectileHitEvent> : TEntityDelegateFanOut<SProjectileHitEvent, &SProjectileComponent::OnHit, &SProjectileHitEvent::Projectile> {};
}
