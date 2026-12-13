#include "RuntimePCH.h"
#include "SystemPhysicsLibrary.h"

#include "Physics/PhysicsScene.h"

namespace Lumina
{
    namespace SystemPhysicsLibraryInternal
    {
        TSpan<const ECS::FEntity> IgnoreOf(const ECS::FEntity& Entity)
        {
            return TSpan<const ECS::FEntity>(&Entity, Entity.IsNull() ? 0 : 1);
        }

        SRayResult MissOf(const FVector3& Start, const FVector3& End)
        {
            SRayResult Miss;
            Miss.Start = Start;
            Miss.End = End;
            return Miss;
        }

        SRayCastSettings RayOf(const FVector3& Start, const FVector3& End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask)
        {
            SRayCastSettings Settings;
            Settings.Start = Start;
            Settings.End = End;
            Settings.LayerMask = LayerMask;
            if (!IgnoreEntity.IsNull())
            {
                Settings.IgnoreEntities.Add(IgnoreEntity);
            }
            return Settings;
        }
    }

    SRayResult Physics::Scene::Raycast(const SSystemContext& Context, FVector3 Start, FVector3 End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        TOptional<SRayResult> Hit = Scene != nullptr ? Scene->CastRay(SystemPhysicsLibraryInternal::RayOf(Start, End, IgnoreEntity, LayerMask)) : TOptional<SRayResult>();
        return Hit.IsSet() ? Hit.GetValue() : SystemPhysicsLibraryInternal::MissOf(Start, End);
    }

    void Physics::Scene::RaycastAll(const SSystemContext& Context, FVector3 Start, FVector3 End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask, TVector<SRayResult>& Out)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics())
        {
            Scene->CastRayAll(SystemPhysicsLibraryInternal::RayOf(Start, End, IgnoreEntity, LayerMask), Out);
        }
    }

    SRayResult Physics::Scene::RaycastEntity(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Start, FVector3 End)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        TOptional<SRayResult> Hit = Scene != nullptr ? Scene->CastRayAgainst(Entity, Start, End) : TOptional<SRayResult>();
        return Hit.IsSet() ? Hit.GetValue() : SystemPhysicsLibraryInternal::MissOf(Start, End);
    }

    SRayResult Physics::Scene::ShapeCast(const SSystemContext& Context, SQueryShape Shape, FVector3 Start, FVector3 End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        TOptional<SRayResult> Hit = Scene != nullptr ? Scene->CastShapeClosest(Shape, Start, End, LayerMask, SystemPhysicsLibraryInternal::IgnoreOf(IgnoreEntity)) : TOptional<SRayResult>();
        return Hit.IsSet() ? Hit.GetValue() : SystemPhysicsLibraryInternal::MissOf(Start, End);
    }

    void Physics::Scene::ShapeCastAll(const SSystemContext& Context, SQueryShape Shape, FVector3 Start, FVector3 End, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask, TVector<SRayResult>& Out)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics())
        {
            Scene->CastShapeAll(Shape, Start, End, LayerMask, SystemPhysicsLibraryInternal::IgnoreOf(IgnoreEntity), Out);
        }
    }

    void Physics::Scene::Overlap(const SSystemContext& Context, SQueryShape Shape, FVector3 Center, ECS::FEntity IgnoreEntity, ECollisionProfiles LayerMask, TVector<SOverlapResult>& Out)
    {
        Out.Reset();
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics())
        {
            Scene->OverlapAll(Shape, Center, LayerMask, SystemPhysicsLibraryInternal::IgnoreOf(IgnoreEntity), Out);
        }
    }

    bool Physics::Scene::IsAwake(const SSystemContext& Context, ECS::FEntity Entity)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr && Scene->IsBodyActive(Entity);
    }

    int32 Physics::Scene::GetAwakeBodyCount(const SSystemContext& Context)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr ? static_cast<int32>(Scene->GetAwakeBodyCount()) : 0;
    }

    FVector3 Physics::Scene::GetBodyPosition(const SSystemContext& Context, ECS::FEntity Entity)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr ? Scene->GetBodyPosition(Entity) : FVector3(0.0f);
    }

    FQuat Physics::Scene::GetBodyRotation(const SSystemContext& Context, ECS::FEntity Entity)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr ? Scene->GetBodyRotation(Entity) : FQuat::Identity();
    }

    FVector3 Physics::Scene::GetLinearVelocity(const SSystemContext& Context, ECS::FEntity Entity)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr ? Scene->GetLinearVelocity(Entity) : FVector3(0.0f);
    }

    FVector3 Physics::Scene::GetAngularVelocity(const SSystemContext& Context, ECS::FEntity Entity)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr ? Scene->GetAngularVelocity(Entity) : FVector3(0.0f);
    }

    FVector3 Physics::Scene::GetVelocityAtPoint(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Point)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr ? Scene->GetVelocityAtPoint(Entity, Point) : FVector3(0.0f);
    }

    FVector3 Physics::Scene::GetCenterOfMass(const SSystemContext& Context, ECS::FEntity Entity)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr ? Scene->GetCenterOfMass(Entity) : FVector3(0.0f);
    }

    float Physics::Scene::GetMass(const SSystemContext& Context, ECS::FEntity Entity)
    {
        Physics::IPhysicsQueries* Scene = Context.GetPhysics();
        return Scene != nullptr ? Scene->GetBodyMass(Entity) : 0.0f;
    }

    SAABB Physics::Scene::GetBodyBounds(const SSystemContext& Context, ECS::FEntity Entity)
    {
        SAABB Bounds;
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics())
        {
            Scene->GetBodyBounds(Entity, Bounds);
        }
        return Bounds;
    }

    void Physics::Scene::AddForce(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Force)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->AddForce(Entity, Force); }
    }

    void Physics::Scene::AddImpulse(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Impulse)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->AddImpulse(Entity, Impulse); }
    }

    void Physics::Scene::AddTorque(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Torque)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->AddTorque(Entity, Torque); }
    }

    void Physics::Scene::AddAngularImpulse(const SSystemContext& Context, ECS::FEntity Entity, FVector3 AngularImpulse)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->AddAngularImpulse(Entity, AngularImpulse); }
    }

    void Physics::Scene::AddForceAtPosition(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Force, FVector3 Position)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->AddForceAtPosition(Entity, Force, Position); }
    }

    void Physics::Scene::AddImpulseAtPosition(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Impulse, FVector3 Position)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->AddImpulseAtPosition(Entity, Impulse, Position); }
    }

    void Physics::Scene::SetLinearVelocity(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Velocity)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->SetLinearVelocity(Entity, Velocity); }
    }

    void Physics::Scene::SetAngularVelocity(const SSystemContext& Context, ECS::FEntity Entity, FVector3 Velocity)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->SetAngularVelocity(Entity, Velocity); }
    }

    void Physics::Scene::SetGravityFactor(const SSystemContext& Context, ECS::FEntity Entity, float Factor)
    {
        if (Physics::IPhysicsQueries* Scene = Context.GetPhysics()) { Scene->SetGravityFactor(Entity, Factor); }
    }
}
