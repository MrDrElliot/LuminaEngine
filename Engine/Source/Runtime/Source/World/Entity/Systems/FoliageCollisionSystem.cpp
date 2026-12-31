#include "RuntimePCH.h"
#include "World/ECS/Registry.h"
#include "FoliageCollisionSystem.h"
#include "SystemContext.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Physics/PhysicsScene.h"
#include "World/Entity/Components/FoliageComponent.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        // Matches each instance's body to whether the instance is hidden.
        void HideBodies(Physics::IPhysicsScene& Scene, SFoliageComponent& Foliage)
        {
            Foliage.CollisionHidden.SetNum(Foliage.HiddenInstances.Num(), 0);
            for (int32 Index = 0; Index < Foliage.HiddenInstances.Num(); ++Index)
            {
                const uint8 bHidden = Foliage.HiddenInstances[Index];
                if (Foliage.CollisionHidden[Index] != bHidden)
                {
                    Foliage.CollisionHidden[Index] = bHidden;
                    Scene.SetStaticInstanceEnabled(Foliage.CollisionGroupID, Index, bHidden == 0);
                }
            }
            Foliage.CollisionHiddenVersion = Foliage.HiddenVersion;
        }
    }

    void CFoliageCollisionSystem::Configure()
    {
        RequireUpdate(EUpdateStage::PrePhysics);
    }

    void CFoliageCollisionSystem::OnStartup(const SExclusiveContext& Context)
    {
        Context.GetRegistry().GetSignals<SFoliageComponent>().OnDestroy.Connect<&CFoliageCollisionSystem::OnFoliageDestroyed>(this);
    }

    // Covers both the component's removal and its entity's destruction, either of which would leave the bodies colliding.
    void CFoliageCollisionSystem::OnFoliageDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        SFoliageComponent* Foliage = Registry.TryGet<SFoliageComponent>(Entity);
        CWorld** World = Registry.Ctx().Find<CWorld*>();
        if (Foliage == nullptr || Foliage->CollisionGroupID == 0 || World == nullptr || *World == nullptr)
        {
            return;
        }

        if (Physics::IPhysicsScene* Scene = (*World)->GetPhysicsScene())
        {
            Scene->DestroyStaticBodyGroup(Foliage->CollisionGroupID);
        }
        Foliage->CollisionGroupID = 0;
    }

    void CFoliageCollisionSystem::OnUpdate(const SSystemContext& Context)
    {
        if (Context.GetPhysics() == nullptr)
        {
            return;
        }

        FoliageSets.ForEach([&](ECS::FEntity Entity, const SFoliageComponent& Source)
        {
            if (Source.CollisionBakedVersion == Source.InstancesVersion)
            {
                if (Source.CollisionHiddenVersion != Source.HiddenVersion)
                {
                    Context.Defer([Entity](const SExclusiveContext& X)
                    {
                        if (Physics::IPhysicsScene* Scene = X.GetPhysicsScene(); Scene != nullptr && X.IsValidEntity(Entity))
                        {
                            X.Patch<SFoliageComponent>(Entity, [Scene](SFoliageComponent& Foliage) { HideBodies(*Scene, Foliage); });
                        }
                    });
                }
                return;
            }

            // Heap rather than scratch, since the instance count is unbounded and one block cannot hold a large foliage set.
            TVector<Physics::FStaticInstanceDesc> Descs;
            Descs.Reserve(Source.Instances.Num());
            bool bSourcesReady = true;

            for (int32 InstanceIndex = 0; InstanceIndex < Source.Instances.Num(); ++InstanceIndex)
            {
                const SFoliageInstance& Inst = Source.Instances[InstanceIndex];
                if (!Source.IsValidType(Inst.TypeIndex))
                {
                    continue;
                }
                const SFoliageType& Type = Source.Types[Inst.TypeIndex];
                if (!Type.bEnableCollision)
                {
                    continue;
                }

                const CStaticMesh* Mesh = Type.Mesh.Get();
                if (Mesh == nullptr || Mesh->HasAnyFlag(OF_NeedsLoad) || !Mesh->HasPublishedMeshlets())
                {
                    bSourcesReady = false;
                    continue;
                }
                const SMeshCollision* Collision = Mesh->GetCollision();

                Physics::FStaticInstanceDesc& Desc = Descs.EmplaceGetRef();
                Desc.Position  = Inst.Position;
                Desc.Rotation  = Inst.GetRotationQuat();
                Desc.Scale     = Inst.Scale;
                Desc.Collision = Collision;
                Desc.Mesh      = Collision == nullptr ? Mesh : nullptr;
                Desc.Material = Type.PhysicsMaterial.Get();
                Desc.bConvex  = Type.bConvexCollision;
                Desc.Profile  = Type.CollisionProfile;
                Desc.SourceIndex = InstanceIndex;
            }

            // A source mesh is still loading; retry next frame without stamping the version.
            if (!bSourcesReady)
            {
                return;
            }

            // Swapping bodies edits the physics world, so it lands at the flush rather than under other systems' queries.
            Context.Defer([Entity, Descs = Move(Descs), Version = Source.InstancesVersion](const SExclusiveContext& X) mutable
            {
                Physics::IPhysicsScene* Scene = X.GetPhysicsScene();
                if (Scene == nullptr || !X.IsValidEntity(Entity))
                {
                    return;
                }
                X.Patch<SFoliageComponent>(Entity, [Scene, Entity, Descs = Move(Descs), Version](SFoliageComponent& Foliage)
                {
                    if (Foliage.CollisionGroupID != 0)
                    {
                        Scene->DestroyStaticBodyGroup(Foliage.CollisionGroupID);
                        Foliage.CollisionGroupID = 0;
                    }
                    if (!Descs.IsEmpty())
                    {
                        Foliage.CollisionGroupID = Scene->CreateStaticBodyGroup(Entity, Descs);
                    }
                    Foliage.CollisionBakedVersion = Version;
                    Foliage.CollisionHidden.Reset();
                    HideBodies(*Scene, Foliage);
                });
            });
        });
    }

    void CFoliageCollisionSystem::OnTeardown(const SExclusiveContext& Context)
    {
        Physics::IPhysicsScene* Scene = Context.GetPhysicsScene();
        Context.GetRegistry().GetSignals<SFoliageComponent>().OnDestroy.Disconnect<&CFoliageCollisionSystem::OnFoliageDestroyed>(this);

        Context.GetRegistry().View<ECS::Write<SFoliageComponent>>().ForEach([&](ECS::TMut<SFoliageComponent> FoliageMut)
        {
            SFoliageComponent& Foliage = FoliageMut.GetMut();
            if (Scene != nullptr && Foliage.CollisionGroupID != 0)
            {
                Scene->DestroyStaticBodyGroup(Foliage.CollisionGroupID);
            }
            Foliage.CollisionGroupID = 0;
            Foliage.CollisionBakedVersion = 0;
        });
    }
}
