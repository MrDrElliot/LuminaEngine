#pragma once

#include <box3d/box3d.h>
#include "Core/Math/Math.h"
#include "Physics/PhysicsTypes.h"
#include "Platform/GenericPlatform.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
    // Box3D's mover is a stateless collide-and-solve toolkit, so the persistent character state lives here.
    struct FPhysicsCharacterHandle
    {
        b3WorldId   WorldId{};

        // Kinematic proxy so other bodies, queries and contact events see the character as a real body.
        b3BodyId    ProxyBody{};
        b3ShapeId   ProxyShape{};
        uint32      ProxyBodyHandle = 0;

        b3QueryFilter Filter{};
        // The same without other characters, which the crowd step meets on its own.
        b3QueryFilter WorldFilter{};

        // Queries decide the pair in a callback, so the authored profile has to travel with the mover.
        SCollisionProfile Profile{};

        FVector3    Position = FVector3(0.0f);
        FQuat       Rotation = FQuat::Identity();
        FVector3    Velocity = FVector3(0.0f);

        FVector3    GroundNormal = FVector3(0.0f, 1.0f, 0.0f);
        FVector3    GroundVelocity = FVector3(0.0f);
        ECS::FEntity GroundEntity = ECS::NullEntity;
        // The body it stands on when that can move, null on static ground.
        b3BodyId    MovingGround{};
        // Where on that body its feet are.
        FVector3    GroundSpot = FVector3(0.0f);
        bool        bGroundHeld = false;
        bool        bGrounded = false;

        float       StickToFloorDistance = 0.5f;

        // Ground last found open, still and even for GroundReuseDistance around where it was found, on which steps need no world query.
        float       GroundReuseDistance = 0.0f;
        bool        bOpenGround = false;
        FVector3    OpenGroundCenter = FVector3(0.0f);
        FVector3    OpenGroundPoint = FVector3(0.0f);
        FVector3    OpenGroundNormal = FVector3(0.0f, 1.0f, 0.0f);
        b3ShapeId   OpenGroundShape{};
        // The step it was found on, or the one a failed look may be tried again after.
        uint64      OpenGroundStep = 0;

        // Where the spawner put the entity, kept so the character can be re-seated once the world exists.
        FVector3    SpawnPosition = FVector3(0.0f);

        // A dynamic mesh collider defers until its CPU data is ready, so the ground can appear frames late.
        bool        bAwaitingGround = true;
        uint32      AwaitingGroundSteps = 0;

        // A grounded, motionless character on static ground skips its collide-and-solve until woken.
        bool        bResting = false;
        // The proxy was last driven by a target transform, so its velocity must be cleared once it arrives.
        bool        bProxyInMotion = false;
        b3BodyId    RestGroundBody{};
        float       RestLookYaw = 0.0f;

        float       Radius = 0.35f;
        float       HalfHeight = 0.55f;
        float       Padding = 0.02f;
        FVector3    TranslationOffset = FVector3(0.0f);
        // How far a crouch lowered the capsule's center, so its feet stay where the standing capsule had them.
        float       CrouchDrop = 0.0f;
        float       StepHeight = 0.4f;
        float       CosMaxSlope = 0.7071f;
        float       MaxStrength = 100.0f;
        float       Mass = 70.0f;
        int32       MaxCollisionIterations = 8;
        float       WadeThroughMass = 0.0f;
        bool        bCollideWithCharacters = true;
        bool        bLODRelevanceSource = false;

        // Off for a character far from everything that needs it, which leaves rigid bodies and queries out there blind to it.
        bool        bProxyEnabled = true;
        // The entity is disabled, so the character neither steps nor keeps its proxy in the world whatever its distance.
        bool        bEntityDisabled = false;
        // Fixed steps the last move spanned and steps held since, which interpolation spreads the move across.
        uint8       LODInterval = 1;
        uint8       LODStepsHeld = 0;
        // The step an awake rigid body last came near, zero for never, so the proxy outlasts a passing crate.
        uint64      NearBodyStep = 0;

        // ECharacterNetDrive, which decides whether the physics loop steps this character at all.
        uint8       NetDrive = 0;
        // The step the last command was given for.
        uint64      CommandedStep = 0;

        // How far from where it stands it is drawn, now and a step ago, fading after a correction.
        FVector3    Slide = FVector3(0.0f);
        FVector3    LastSlide = FVector3(0.0f);

        FPhysicsCharacterHandle() = default;
        FPhysicsCharacterHandle(const FPhysicsCharacterHandle&) = delete;
        FPhysicsCharacterHandle& operator=(const FPhysicsCharacterHandle&) = delete;
        FPhysicsCharacterHandle(FPhysicsCharacterHandle&&) = delete;
        FPhysicsCharacterHandle& operator=(FPhysicsCharacterHandle&&) = delete;

        ~FPhysicsCharacterHandle()
        {
            if (b3World_IsValid(WorldId) && b3Body_IsValid(ProxyBody))
            {
                b3DestroyBody(ProxyBody);
            }
        }

        // HalfHeight is the cylinder half, matching SCapsuleColliderComponent, so the total is 2*(HalfHeight+Radius).
        b3Capsule MakeCapsule(float InRadius) const
        {
            const b3Vec3 Center{ TranslationOffset.x, TranslationOffset.y - CrouchDrop, TranslationOffset.z };
            return b3Capsule{ b3Vec3{ Center.x, Center.y - HalfHeight, Center.z },
                              b3Vec3{ Center.x, Center.y + HalfHeight, Center.z }, InRadius };
        }

        // Padding is a skin on the swept shape only, so other bodies and queries still see the authored capsule.
        b3Capsule MakeMoverCapsule() const { return MakeCapsule(Radius + Math::Max(Padding, 0.0f)); }
        b3Capsule MakeBodyCapsule() const  { return MakeCapsule(Radius); }
    };
}
