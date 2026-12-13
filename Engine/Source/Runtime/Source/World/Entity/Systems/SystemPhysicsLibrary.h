#pragma once

#include "Containers/Vector.h"
#include "Core/Math/AABB.h"
#include "Core/Object/ObjectMacros.h"
#include "Physics/PhysicsTypes.h"
#include "Physics/Ray/RayCast.h"
#include "SystemContext.h"
#include "SystemPhysicsLibrary.generated.h"

namespace Lumina
{
    // The IPhysicsQueries a C# system reaches through its SSystemContext, so a parallel one never touches the world or a physics subsystem.
    namespace Physics::Scene
    {
        //~ Queries. With no physics scene a cast misses and an overlap finds nothing.

        FUNCTION(ScriptInternal)
        RUNTIME_API SRayResult Raycast(const SSystemContext& Context, FVector3 Start, FVector3 End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask);

        FUNCTION(ScriptInternal)
        RUNTIME_API void RaycastAll(const SSystemContext& Context, FVector3 Start, FVector3 End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask, TVector<SRayResult>& Out);

        FUNCTION(ScriptInternal)
        RUNTIME_API SRayResult RaycastEntity(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Start, FVector3 End);

        FUNCTION(ScriptInternal)
        RUNTIME_API SRayResult ShapeCast(const SSystemContext& Context, SQueryShape Shape, FVector3 Start, FVector3 End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask);

        FUNCTION(ScriptInternal)
        RUNTIME_API void ShapeCastAll(const SSystemContext& Context, SQueryShape Shape, FVector3 Start, FVector3 End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask, TVector<SRayResult>& Out);

        FUNCTION(ScriptInternal)
        RUNTIME_API void Overlap(const SSystemContext& Context, SQueryShape Shape, FVector3 Center, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask, TVector<SOverlapResult>& Out);

        //~ Body reads.

        FUNCTION(ScriptInternal)
        RUNTIME_API bool IsAwake(const SSystemContext& Context, ECS::FEntity Entity);

        FUNCTION(ScriptInternal)
        RUNTIME_API int32 GetAwakeBodyCount(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API FVector3 GetBodyPosition(const SSystemContext& Context, ECS::FEntity Entity);

        FUNCTION(ScriptInternal)
        RUNTIME_API FQuat GetBodyRotation(const SSystemContext& Context, ECS::FEntity Entity);

        FUNCTION(ScriptInternal)
        RUNTIME_API FVector3 GetLinearVelocity(const SSystemContext& Context, ECS::FEntity Entity);

        FUNCTION(ScriptInternal)
        RUNTIME_API FVector3 GetAngularVelocity(const SSystemContext& Context, ECS::FEntity Entity);

        FUNCTION(ScriptInternal)
        RUNTIME_API FVector3 GetVelocityAtPoint(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Point);

        FUNCTION(ScriptInternal)
        RUNTIME_API FVector3 GetCenterOfMass(const SSystemContext& Context, ECS::FEntity Entity);

        FUNCTION(ScriptInternal)
        RUNTIME_API float GetMass(const SSystemContext& Context, ECS::FEntity Entity);

        FUNCTION(ScriptInternal)
        RUNTIME_API SAABB GetBodyBounds(const SSystemContext& Context, ECS::FEntity Entity);

        //~ Body commands, queued for the next physics step.

        FUNCTION(ScriptInternal)
        RUNTIME_API void AddForce(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Force);

        FUNCTION(ScriptInternal)
        RUNTIME_API void AddImpulse(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Impulse);

        FUNCTION(ScriptInternal)
        RUNTIME_API void AddTorque(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Torque);

        FUNCTION(ScriptInternal)
        RUNTIME_API void AddAngularImpulse(const SSystemContext& Context, ECS::FEntity Entity, FVector3 AngularImpulse);

        FUNCTION(ScriptInternal)
        RUNTIME_API void AddForceAtPosition(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Force, FVector3 Position);

        FUNCTION(ScriptInternal)
        RUNTIME_API void AddImpulseAtPosition(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Impulse, FVector3 Position);

        FUNCTION(ScriptInternal)
        RUNTIME_API void SetLinearVelocity(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Velocity);

        FUNCTION(ScriptInternal)
        RUNTIME_API void SetAngularVelocity(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Velocity);

        FUNCTION(ScriptInternal)
        RUNTIME_API void SetGravityFactor(const SSystemContext& Context, ECS::FEntity Entity, float Factor);
    }
}
