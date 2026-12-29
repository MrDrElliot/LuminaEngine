#include "World/Net/NetInterpolation.h"

#include "Physics/PhysicsScene.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        // On an entity whose physics follows its poses, with the motion to give back.
        struct FNetFollowedBody
        {
            TOptional<EBodyType> Authored;
        };

        // Until that has taken hold, since a body is made a step after its components.
        struct FNetUnsettledBody {};

        bool IsCharacter(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            return Registry.HasAny<SCharacterPhysicsComponent>(Entity);
        }

        bool SetDrive(Physics::IPhysicsScene& Scene, ECS::FEntity Entity, Physics::ECharacterNetDrive Drive)
        {
            Physics::FCharacterNetState Probe;
            const bool bHasCapsule = Scene.GetCharacterNetState(Entity, Probe);
            if (bHasCapsule)
            {
                Scene.SetCharacterNetDrive(Entity, Drive);
            }
            return bHasCapsule;
        }
    }

    bool NetInterpolation::FreezeBody(ECS::FRegistry& Registry, Physics::IPhysicsScene& Scene, ECS::FEntity Entity, TOptional<EBodyType>& OutAuthored)
    {
        switch (Scene.GetBodyStatus(Entity))
        {
        case Physics::EPhysicsBodyStatus::Ready:
            // Recorded first, because the scene writes the new type into the component too.
            if (const SRigidBodyComponent* Body = Registry.TryGet<ECS::Read<SRigidBodyComponent>>(Entity))
            {
                OutAuthored = Body->BodyType;
            }
            Scene.ChangeBodyMotionType(Entity, EBodyType::Kinematic);
            Scene.SetLinearVelocity(Entity, FVector3(0.0f));
            Scene.SetAngularVelocity(Entity, FVector3(0.0f));
            return true;
        case Physics::EPhysicsBodyStatus::Pending:
            return false;
        default:
            return !Registry.HasAny<SRigidBodyComponent>(Entity);
        }
    }

    void NetInterpolation::ThawBody(ECS::FRegistry& Registry, Physics::IPhysicsScene* Scene, ECS::FEntity Entity, const TOptional<EBodyType>& Authored)
    {
        const SRigidBodyComponent* Body = Registry.TryGet<ECS::Read<SRigidBodyComponent>>(Entity);
        if (!Authored.IsSet() || Scene == nullptr || Body == nullptr)
        {
            return;
        }
        if (Body->BodyType == *Authored)
        {
            // The freeze is still queued behind the next physics step, so this has to queue after it.
            Scene->ChangeBodyMotionType(Entity, *Authored);
        }
        else
        {
            Registry.Patch<SRigidBodyComponent>(Entity, [&](SRigidBodyComponent& Frozen) { Frozen.BodyType = *Authored; });
        }
    }

    void NetInterpolation::Follow(CWorld& World, ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = World.GetEntityRegistry();
        if (Registry.HasAll<FNetFollowedBody>(Entity))
        {
            return;
        }
        Registry.Emplace<FNetFollowedBody>(Entity);
        Registry.EmplaceOrReplace<FNetUnsettledBody>(Entity);
        Registry.EmplaceOrReplace<SNetDrivenTransformTag>(Entity);
        if (World.GetNetMode() == ENetMode::Client)
        {
            Registry.EmplaceOrReplace<SNetProxyTag>(Entity);
        }
    }

    void NetInterpolation::Release(CWorld& World, ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = World.GetEntityRegistry();
        if (const FNetFollowedBody* Followed = Registry.TryGet<FNetFollowedBody>(Entity))
        {
            Physics::IPhysicsScene* const Scene = World.GetPhysicsScene();
            if (Scene != nullptr && IsCharacter(Registry, Entity))
            {
                SetDrive(*Scene, Entity, Physics::ECharacterNetDrive::Simulated);
            }
            const TOptional<EBodyType> Authored = Followed->Authored;
            ThawBody(Registry, Scene, Entity, Authored);
        }
        Registry.Remove<FNetFollowedBody, FNetUnsettledBody, FNetInterpolation, SNetDrivenTransformTag, SNetProxyTag>(Entity);
    }

    void NetInterpolation::SettleFollowed(CWorld& World)
    {
        ECS::FRegistry& Registry = World.GetEntityRegistry();
        Physics::IPhysicsScene* const Scene = World.GetPhysicsScene();
        if (Scene == nullptr)
        {
            return;
        }

        TVector<ECS::FEntity> Settled;
        for (const ECS::FEntity Entity : Registry.View<FNetUnsettledBody, FNetFollowedBody>())
        {
            const bool bSettled = IsCharacter(Registry, Entity) ? SetDrive(*Scene, Entity, Physics::ECharacterNetDrive::FollowTransform)
                : FreezeBody(Registry, *Scene, Entity, Registry.Get<FNetFollowedBody>(Entity).Authored);
            if (bSettled)
            {
                Settled.Add(Entity);
            }
        }
        for (const ECS::FEntity Entity : Settled)
        {
            Registry.Remove<FNetUnsettledBody>(Entity);
        }
    }
}
