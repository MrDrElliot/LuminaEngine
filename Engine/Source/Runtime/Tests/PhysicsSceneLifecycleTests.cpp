#include <gtest/gtest.h>
#include <chrono>
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/ObjectCore.h"
#include "Log/Log.h"
#include "LogCountTestHelpers.h"
#include "Physics/Physics.h"
#include "Physics/API/Box3D/Box3DPhysicsScene.h"
#include "Physics/API/Box3D/Box3DRagdollHandle.h"
#include "Physics/API/Box3D/Box3DCharacterHandle.h"
#include "Renderer/SkeletonResource.h"
#include "World/World.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/TransformUtils.h"
#include "World/Entity/Events/CollisionEvent.h"
#include "World/Scene/RenderScene/SceneMeshes.h"
#include "World/Subsystems/WorldSettings.h"

using namespace Lumina;

namespace
{
    class PhysicsSceneLifecycle : public testing::Test
    {
    protected:
        void SetUp() override
        {
            RegisterPendingTypes();
            if (Physics::GetPhysicsContext() == nullptr)
            {
                Physics::Initialize();
            }
            World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Registry = &World->GetEntityRegistry();
            Scene = MakeUnique<Physics::FBox3DPhysicsScene>(World);
            Scene->Simulate();
            Dt = 1.0f / Math::Max(10.0f, World->GetDefaultWorldSettings().PhysicsHz);
        }

        void TearDown() override
        {
            Scene->StopSimulate();
            Scene.reset();
        }

        ECS::FEntity Spawn(float X = 0.0f, bool bCollider = true)
        {
            const ECS::FEntity Entity = Registry->Create();
            Registry->Emplace<STransformComponent>(Entity).SetLocation(FVector3(X, 0.0f, 0.0f));
            auto& Body = Registry->Emplace<SRigidBodyComponent>(Entity);
            Body.bUseGravity = false;
            Body.bOverrideMass = true;
            Body.Mass = 1.0f;
            Body.LinearDamping = 0.0f;
            Body.AngularDamping = 0.0f;
            if (bCollider) { Registry->Emplace<SSphereColliderComponent>(Entity).Radius = 0.5f; }
            return Entity;
        }

        ECS::FEntity SpawnCompound(float HalfSpan = 0.3f)
        {
            const ECS::FEntity Entity = Spawn(0.0f, false);
            SCompoundColliderComponent& Compound = Registry->Emplace<SCompoundColliderComponent>(Entity);
            SCompoundSubShape& Left = Compound.Shapes.AddDefaultedGetRef();
            Left.Type = ECompoundShapeType::Sphere;
            Left.Offset = FVector3(-HalfSpan, 0.0f, 0.0f);
            Left.Radius = 0.3f;
            SCompoundSubShape& Right = Compound.Shapes.AddDefaultedGetRef();
            Right.Type = ECompoundShapeType::Sphere;
            Right.Offset = FVector3(HalfSpan, 0.0f, 0.0f);
            Right.Radius = 0.3f;
            return Entity;
        }

        ECS::FEntity SpawnFloor()
        {
            const ECS::FEntity Floor = Registry->Create();
            Registry->Emplace<STransformComponent>(Floor).SetLocation(FVector3(0.0f, -0.5f, 0.0f));
            Registry->Emplace<SBoxColliderComponent>(Floor).HalfExtent = FVector3(20.0f, 0.5f, 20.0f);
            return Floor;
        }

        static constexpr float kPlatformSpeed = 3.0f;

        // A slab under the origin that a test moves along X.
        ECS::FEntity SpawnPlatform()
        {
            const ECS::FEntity Platform = Registry->Create();
            Registry->Emplace<STransformComponent>(Platform).SetLocation(FVector3(0.0f, -0.5f, 0.0f));
            Registry->Emplace<SRigidBodyComponent>(Platform).BodyType = EBodyType::Kinematic;
            Registry->Emplace<SBoxColliderComponent>(Platform).HalfExtent = FVector3(4.0f, 0.5f, 4.0f);
            return Platform;
        }

        ECS::FEntity SpawnCharacter()
        {
            const ECS::FEntity Character = Registry->Create();
            Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 1.0f, 0.0f));
            Registry->Emplace<SCharacterPhysicsComponent>(Character);
            Registry->Emplace<SCharacterMovementComponent>(Character);
            return Character;
        }

        SRayCastSettings Ray(float X = 0.0f)
        {
            SRayCastSettings Query;
            Query.Start = FVector3(X, 0.0f, -3.0f);
            Query.End = FVector3(X, 0.0f, 3.0f);
            return Query;
        }

        CWorld* World = nullptr;
        ECS::FRegistry* Registry = nullptr;
        TUniquePtr<Physics::FBox3DPhysicsScene> Scene;
        float Dt = 0.0f;
    };
}

TEST_F(PhysicsSceneLifecycle, ReadsNeverCreatePendingBodies)
{
    const ECS::FEntity Entity = Spawn();
    Physics::FPhysicsBodyState State;
    for (int i = 0; i < 1000; ++i)
    {
        EXPECT_FALSE(Scene->TryGetBodyState(Entity, State));
        EXPECT_FALSE(Scene->CastRay(Ray()).IsSet());
        EXPECT_EQ(Scene->GetBodyCount(), 0u);
    }
    EXPECT_EQ(Scene->GetBodyStatus(Entity), Physics::EPhysicsBodyStatus::Pending);
    Scene->Update(0.0);
    EXPECT_TRUE(Scene->TryGetBodyState(Entity, State));
    EXPECT_EQ(Scene->GetBodyCount(), 1u);
}

TEST_F(PhysicsSceneLifecycle, SpawnCommandsPreserveOrderAcrossAFrameWithoutAStep)
{
    const ECS::FEntity Entity = Spawn();
    Scene->SetLinearVelocity(Entity, FVector3(2.0f, 0.0f, 0.0f));
    Scene->AddImpulse(Entity, FVector3(3.0f, 0.0f, 0.0f));
    Scene->Update(0.0);
    EXPECT_FLOAT_EQ(Scene->GetLinearVelocity(Entity).x, 0.0f);
    Scene->Update(Dt);
    EXPECT_NEAR(Scene->GetLinearVelocity(Entity).x, 5.0f, 0.001f);
    Scene->SetLinearVelocity(Entity, FVector3(7.0f, 0.0f, 0.0f));
    Scene->AddImpulse(Entity, FVector3(3.0f, 0.0f, 0.0f));
    Scene->SetLinearVelocity(Entity, FVector3(11.0f, 0.0f, 0.0f));
    Scene->Update(Dt);
    EXPECT_NEAR(Scene->GetLinearVelocity(Entity).x, 11.0f, 0.001f);
}

TEST_F(PhysicsSceneLifecycle, FixedCallbackCanSpawnAndLaunchInTheSameStep)
{
    ECS::FEntity Entity;
    Scene->SetPreStepCallback([&](float)
    {
        Entity = Spawn();
        Scene->SetLinearVelocity(Entity, FVector3(4.0f, 0.0f, 0.0f));
    }, [] { return false; });
    Scene->Update(Dt);
    EXPECT_NEAR(Scene->GetLinearVelocity(Entity).x, 4.0f, 0.001f);
    EXPECT_GT(Scene->GetBodyPosition(Entity).x, 0.0f);
}

TEST_F(PhysicsSceneLifecycle, CommandsWaitForALateCollider)
{
    const ECS::FEntity Entity = Spawn(0.0f, false);
    Scene->AddImpulse(Entity, FVector3(6.0f, 0.0f, 0.0f));
    Scene->Update(Dt);
    EXPECT_EQ(Scene->GetBodyCount(), 0u);
    Registry->Emplace<SSphereColliderComponent>(Entity).Radius = 0.5f;
    Scene->Update(Dt);
    EXPECT_NEAR(Scene->GetLinearVelocity(Entity).x, 6.0f, 0.001f);
}

TEST_F(PhysicsSceneLifecycle, RemovedComponentsCancelTheirPendingCommands)
{
    const ECS::FEntity Entity = Spawn();
    Scene->AddImpulse(Entity, FVector3(9.0f, 0.0f, 0.0f));
    Registry->Remove<SRigidBodyComponent>(Entity);
    Registry->Emplace<SRigidBodyComponent>(Entity).bUseGravity = false;
    Scene->Update(Dt);
    EXPECT_EQ(Scene->GetBodyCount(), 1u);
    EXPECT_FLOAT_EQ(Scene->GetLinearVelocity(Entity).x, 0.0f);
}

TEST_F(PhysicsSceneLifecycle, DestroyedEntitiesCancelCreationAndCommands)
{
    const ECS::FEntity Entity = Spawn();
    Scene->AddImpulse(Entity, FVector3(9.0f, 0.0f, 0.0f));
    Registry->Destroy(Entity);
    const ECS::FEntity Replacement = Spawn();
    Scene->Update(Dt);
    EXPECT_EQ(Scene->GetBodyCount(), 1u);
    EXPECT_FLOAT_EQ(Scene->GetLinearVelocity(Replacement).x, 0.0f);
    EXPECT_EQ(Scene->GetBodyStatus(Entity), Physics::EPhysicsBodyStatus::Missing);
}

TEST_F(PhysicsSceneLifecycle, RetainedHitTargetsCannotReachRecycledBodies)
{
    const ECS::FEntity Entity = Spawn();
    Scene->Update(0.0);
    const auto Hit = Scene->CastRay(Ray());
    ASSERT_TRUE(Hit.IsSet());
    Registry->Destroy(Entity);
    const ECS::FEntity Replacement = Spawn();
    Scene->Update(0.0);
    Physics::FPhysicsBodyState State;
    EXPECT_FALSE(Scene->TryGetTargetState(Hit->Target, State));
    Scene->AddForceAtTarget(Hit->Target, FVector3(1000.0f, 0.0f, 0.0f), FVector3(0.0f));
    Scene->Update(Dt);
    EXPECT_FLOAT_EQ(Scene->GetLinearVelocity(Replacement).x, 0.0f);
}

TEST_F(PhysicsSceneLifecycle, EntityFiltersNeedNoBodyLookup)
{
    const ECS::FEntity Entity = Spawn();
    auto Query = Ray();
    Query.IgnoreEntities.Add(Entity);
    Scene->Update(0.0);
    EXPECT_TRUE(Scene->CastRay(Ray()).IsSet());
    EXPECT_FALSE(Scene->CastRay(Query).IsSet());
}

namespace
{
    TUniquePtr<FMeshResource> MakeCubeResource(float Scale)
    {
        TUniquePtr<FMeshResource> Resource = MakeUnique<FMeshResource>();
        TVector<FSourceVertex> Vertices;
        PrimitiveMeshes::GenerateCube(Vertices, Resource->Indices);
        Resource->ReserveVertices(Vertices.Num());
        for (FSourceVertex& Vertex : Vertices)
        {
            Vertex.Position *= Scale;
            Resource->AppendVertex(Vertex);
        }

        FGeometrySurface Surface;
        Surface.IndexCount = static_cast<uint32>(Resource->Indices.Num());
        Resource->GeometrySurfaces.Add(Surface);
        return Resource;
    }
}

// A reimport swaps geometry inside the same mesh object, so the cached hull and triangle mesh must not outlive it.
TEST_F(PhysicsSceneLifecycle, MeshCollidersFollowReimportedGeometry)
{
    for (bool bConvex : { true, false })
    {
        TStrongObjectPtr<CStaticMesh> Mesh = NewObject<CStaticMesh>();
        Mesh->SetMeshResource(MakeCubeResource(1.0f));

        const ECS::FEntity Entity = Registry->Create();
        Registry->Emplace<STransformComponent>(Entity);
        Registry->Emplace<SRigidBodyComponent>(Entity).BodyType = EBodyType::Static;
        SMeshColliderComponent& Collider = Registry->Emplace<SMeshColliderComponent>(Entity);
        Collider.Mesh = Mesh;
        Collider.bConvex = bConvex;

        Scene->Update(Dt);
        const auto Before = Scene->CastRay(Ray(0.1f));
        ASSERT_TRUE(Before.IsSet());
        EXPECT_NEAR(Before->Location.z, -0.5f, 0.05f);

        Mesh->SetMeshResource(MakeCubeResource(4.0f));
        Scene->Update(Dt);
        const auto After = Scene->CastRay(Ray(0.1f));
        ASSERT_TRUE(After.IsSet());
        EXPECT_NEAR(After->Location.z, -2.0f, 0.05f);

        Registry->Destroy(Entity);
        Scene->Update(Dt);
    }
}

namespace
{
    void CommitCube(SDynamicMeshColliderComponent& Collider, float Scale)
    {
        TUniquePtr<FMeshResource> Cube = MakeCubeResource(Scale);
        Collider.Commit(Move(Cube->Positions), Move(Cube->Indices));
    }

    // The cook runs on a background job, so a shape lands some updates after its commit.
    bool UpdateUntil(Physics::FBox3DPhysicsScene& Scene, const TFunction<bool()>& Done)
    {
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!Done() && std::chrono::steady_clock::now() < Deadline)
        {
            Scene.Update(0.0);
        }
        return Done();
    }
}

// A collider with no dynamic mesh collides from its own commit, and the cook frees the triangles it took.
TEST_F(PhysicsSceneLifecycle, DynamicMeshColliderCollidesFromItsOwnCommit)
{
    for (bool bConvex : { true, false })
    {
        const ECS::FEntity Entity = Registry->Create();
        Registry->Emplace<STransformComponent>(Entity);
        Registry->Emplace<SRigidBodyComponent>(Entity).BodyType = EBodyType::Static;
        Registry->Emplace<SDynamicMeshColliderComponent>(Entity).bConvex = bConvex;
        CommitCube(Registry->Get<SDynamicMeshColliderComponent>(Entity), 1.0f);

        EXPECT_TRUE(UpdateUntil(*Scene, [&] { return Scene->GetBodyStatus(Entity) == Physics::EPhysicsBodyStatus::Ready; })) << "convex " << bConvex;
        SDynamicMeshColliderComponent& Collider = Registry->Get<SDynamicMeshColliderComponent>(Entity);
        ASSERT_TRUE(Collider.Shape) << "convex " << bConvex;
        EXPECT_EQ(Collider.Shape->bConvex, bConvex);
        EXPECT_FALSE(Collider.TakeNewTriangles()) << "the cook takes the triangles";

        const auto Hit = Scene->CastRay(Ray(0.1f));
        ASSERT_TRUE(Hit.IsSet()) << "convex " << bConvex;
        EXPECT_NEAR(Hit->Location.z, -0.5f, 0.05f);

        Registry->Destroy(Entity);
        Scene->Update(Dt);
    }
}

// A unit-scale shape is shared, so a rescaled body rebuilds at once without cooking again.
TEST_F(PhysicsSceneLifecycle, DynamicMeshColliderRebuildsAtNewScaleFromTheSameShape)
{
    const ECS::FEntity Entity = Registry->Create();
    Registry->Emplace<STransformComponent>(Entity);
    Registry->Emplace<SRigidBodyComponent>(Entity).BodyType = EBodyType::Static;
    CommitCube(Registry->Emplace<SDynamicMeshColliderComponent>(Entity), 1.0f);
    ASSERT_TRUE(UpdateUntil(*Scene, [&] { return Scene->GetBodyStatus(Entity) == Physics::EPhysicsBodyStatus::Ready; }));

    const Physics::FCollisionShape* Cooked = Registry->Get<SDynamicMeshColliderComponent>(Entity).Shape.Get();
    Registry->Get<STransformComponent>(Entity).SetScale(FVector3(4.0f));
    SRigidBodyComponent Body = Registry->Get<SRigidBodyComponent>(Entity);
    Registry->EmplaceOrReplace<SRigidBodyComponent>(Entity, Body);
    Scene->Update(Dt);

    EXPECT_EQ(Registry->Get<SDynamicMeshColliderComponent>(Entity).Shape.Get(), Cooked);
    const auto Hit = Scene->CastRay(Ray(0.1f));
    ASSERT_TRUE(Hit.IsSet());
    EXPECT_NEAR(Hit->Location.z, -2.0f, 0.05f);
}

// A recommit replaces the shape, and the body follows once the new cook lands.
TEST_F(PhysicsSceneLifecycle, DynamicMeshColliderRecommitReplacesTheShape)
{
    const ECS::FEntity Entity = Registry->Create();
    Registry->Emplace<STransformComponent>(Entity);
    Registry->Emplace<SRigidBodyComponent>(Entity).BodyType = EBodyType::Static;
    CommitCube(Registry->Emplace<SDynamicMeshColliderComponent>(Entity), 1.0f);
    ASSERT_TRUE(UpdateUntil(*Scene, [&] { return Scene->GetBodyStatus(Entity) == Physics::EPhysicsBodyStatus::Ready; }));

    const TSharedPtr<const Physics::FCollisionShape> FirstShape = Registry->Get<SDynamicMeshColliderComponent>(Entity).Shape;
    CommitCube(Registry->Get<SDynamicMeshColliderComponent>(Entity), 4.0f);
    ASSERT_TRUE(UpdateUntil(*Scene, [&] { return Registry->Get<SDynamicMeshColliderComponent>(Entity).Shape != FirstShape; }));
    Scene->Update(Dt);

    const auto Hit = Scene->CastRay(Ray(0.1f));
    ASSERT_TRUE(Hit.IsSet());
    EXPECT_NEAR(Hit->Location.z, -2.0f, 0.05f);
}

// Box3D keeps pointing at the cooked mesh, so a removed collider's body must hold it until the body goes.
TEST_F(PhysicsSceneLifecycle, DynamicMeshColliderBodyHoldsItsShapeUntilDestroyed)
{
    const ECS::FEntity Entity = Registry->Create();
    Registry->Emplace<STransformComponent>(Entity);
    Registry->Emplace<SRigidBodyComponent>(Entity).BodyType = EBodyType::Static;
    CommitCube(Registry->Emplace<SDynamicMeshColliderComponent>(Entity), 1.0f);
    ASSERT_TRUE(UpdateUntil(*Scene, [&] { return Scene->GetBodyStatus(Entity) == Physics::EPhysicsBodyStatus::Ready; }));
    EXPECT_EQ(Scene->GetBodyGeometryCount(), 1);

    const TWeakPtr<const Physics::FCollisionShape> Shape = Registry->Get<SDynamicMeshColliderComponent>(Entity).Shape;
    Registry->Remove<SDynamicMeshColliderComponent>(Entity);
    EXPECT_FALSE(Shape.IsExpired()) << "the body still collides against it";
    EXPECT_TRUE(Scene->CastRay(Ray(0.1f)).IsSet());

    Scene->Update(Dt);
    EXPECT_TRUE(Shape.IsExpired());
    EXPECT_EQ(Scene->GetBodyGeometryCount(), 0);
}

// Editor worlds have no physics scene, so committed triangles are freed rather than held.
TEST_F(PhysicsSceneLifecycle, AWorldWithNoPhysicsSceneFreesCommittedTriangles)
{
    ASSERT_EQ(World->GetPhysicsScene(), nullptr);
    const ECS::FEntity Entity = Registry->Create();
    CommitCube(Registry->Emplace<SDynamicMeshColliderComponent>(Entity), 1.0f);

    World->TickPhysics();

    SDynamicMeshColliderComponent& Collider = Registry->Get<SDynamicMeshColliderComponent>(Entity);
    EXPECT_FALSE(Collider.TakeNewTriangles()) << "the world took them already";
    EXPECT_FALSE(Collider.Shape);
}

TEST_F(PhysicsSceneLifecycle, RebuiltAndDestroyedBodiesFreeTheGeometryBuiltForThem)
{
    TStrongObjectPtr<CStaticMesh> Mesh = NewObject<CStaticMesh>();
    Mesh->SetMeshResource(MakeCubeResource(1.0f));
    SMeshCollision& Collision = Mesh->Collision;
    Collision.bUseTriangleMesh = true;
    Collision.TriangleVertices = { FVector3(-1.0f, 0.0f, -1.0f), FVector3(1.0f, 0.0f, -1.0f), FVector3(1.0f, 0.0f, 1.0f), FVector3(-1.0f, 0.0f, 1.0f) };
    Collision.TriangleIndices = { 0, 2, 1, 0, 3, 2 };
    SCollisionPrimitive& Hull = Collision.Primitives.AddDefaultedGetRef();
    Hull.Type = ECollisionPrimitiveType::ConvexHull;
    Hull.HullPoints = { FVector3(0.0f), FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f) };

    const ECS::FEntity MeshBody = Registry->Create();
    Registry->Emplace<STransformComponent>(MeshBody);
    Registry->Emplace<SRigidBodyComponent>(MeshBody).BodyType = EBodyType::Static;
    Registry->Emplace<SMeshColliderComponent>(MeshBody).Mesh = Mesh;

    Physics::FHeightFieldDesc Field;
    Field.Heights   = { 0.0f, 0.0f, 0.0f, 0.0f };
    Field.CountX    = 2;
    Field.CountZ    = 2;
    Field.Spacing   = 8.0f;
    Field.MaxHeight = 1.0f;
    Physics::FStaticInstanceDesc Patch[1];
    Patch[0].Position = FVector3(20.0f, 0.0f, 0.0f);
    Patch[0].Shape    = Physics::GetPhysicsContext()->CookHeightField(Field);
    ASSERT_NE(Patch[0].Shape, nullptr);
    const ECS::FEntity Terrain = Registry->Create();
    const uint32 TerrainGroup = Scene->CreateStaticBodyGroup(Terrain, Patch);
    Patch[0].Shape = nullptr;

    Scene->Update(Dt);
    ASSERT_EQ(Scene->GetBodyGeometryCount(), 2);

    Physics::FStaticInstanceDesc Instances[1];
    Instances[0].Position = FVector3(-20.0f, 0.0f, 0.0f);
    Instances[0].Collision = &Collision;
    const ECS::FEntity Owner = Registry->Create();

    for (int32 Round = 0; Round < 8; ++Round)
    {
        Registry->Patch<SMeshColliderComponent>(MeshBody, [](auto&) {});
        const uint32 Group = Scene->CreateStaticBodyGroup(Owner, Instances);
        ASSERT_NE(Group, 0u);
        Scene->Update(Dt);
        EXPECT_EQ(Scene->GetBodyGeometryCount(), 3);
        EXPECT_EQ(Scene->GetBodyCount(), 3u);

        Scene->DestroyStaticBodyGroup(Group);
        Scene->Update(Dt);
        EXPECT_EQ(Scene->GetBodyGeometryCount(), 2);
    }

    Registry->Destroy(MeshBody);
    Scene->DestroyStaticBodyGroup(TerrainGroup);
    Scene->Update(Dt);
    EXPECT_EQ(Scene->GetBodyGeometryCount(), 0);
}

TEST_F(PhysicsSceneLifecycle, BodiesPastTheCapWarnOnceAndLeaveExistingBodiesAlone)
{
    Scene->StopSimulate();
    // The settings are shared by every world, and the scene reads the cap only while it is constructed.
    uint32& Cap = World->GetDefaultWorldSettings().MaxPhysicsBodies;
    const uint32 SavedCap = Cap;
    Cap = 3;
    Scene = MakeUnique<Physics::FBox3DPhysicsScene>(World);
    Cap = SavedCap;
    Scene->Simulate();

    const ECS::FEntity First = Spawn(0.0f);
    Spawn(3.0f);
    Scene->Update(0.0);
    ASSERT_EQ(Scene->GetBodyCount(), 2u);

    Logging::ClearLogQueue();
    CStaticMesh* Mesh = NewObjectUnowned<CStaticMesh>();
    Mesh->SetMeshResource(MakeCubeResource(1.0f));
    const ECS::FEntity Owner = Registry->Create();
    Physics::FStaticInstanceDesc Instances[3];
    for (int32 Index = 0; Index < 3; ++Index)
    {
        Instances[Index].Position = FVector3(10.0f + 2.0f * (float)Index, 0.0f, 0.0f);
        Instances[Index].Mesh = Mesh;
    }
    ASSERT_NE(Scene->CreateStaticBodyGroup(Owner, Instances), 0u);
    Scene->Update(0.0);

    const ECS::FEntity Refused = Spawn(6.0f);
    Scene->Update(0.0);
    Logging::Flush();

    int32 Warnings = 0;
    Logging::FLogQueue& Log = Logging::GetConsoleLogQueue();
    for (int32 Index = 0; Index < Log.Num(); ++Index)
    {
        Warnings += Log[Index].Message.Contains("MaxPhysicsBodies") && Log[Index].Message.Contains(" 3 ");
    }
    EXPECT_EQ(Warnings, 1) << "the cap warns once per scene, naming its value";

    EXPECT_EQ(Scene->GetBodyCount(), 3u);
    EXPECT_EQ(Scene->GetBodyStatus(Refused), Physics::EPhysicsBodyStatus::Failed);
    const auto GroupHit = Scene->CastRay(Ray(10.0f));
    ASSERT_TRUE(GroupHit.IsSet()) << "the instance built before the cap still collides";
    EXPECT_EQ(GroupHit->Entity, Owner.Value);
    EXPECT_FALSE(Scene->CastRay(Ray(12.0f)).IsSet());

    Scene->SetLinearVelocity(First, FVector3(2.0f, 0.0f, 0.0f));
    Scene->Update(Dt);
    EXPECT_NEAR(Scene->GetLinearVelocity(First).x, 2.0f, 0.001f);
}

TEST_F(PhysicsSceneLifecycle, ForceIsConsumedByOneFixedStep)
{
    const ECS::FEntity Entity = Spawn();
    Scene->AddForce(Entity, FVector3(12.0f, 0.0f, 0.0f));
    Scene->Update(0.0);
    Scene->Update(2.0f * Dt);
    EXPECT_NEAR(Scene->GetLinearVelocity(Entity).x, 12.0f * Dt, 0.001f);
}

TEST_F(PhysicsSceneLifecycle, RepeatedColliderChangesDoNotDuplicateBodies)
{
    const ECS::FEntity Entity = Spawn();
    Registry->Patch<SSphereColliderComponent>(Entity, [](auto& Sphere) { Sphere.Radius = 0.75f; });
    Registry->Patch<SRigidBodyComponent>(Entity, [](auto& Body) { Body.Mass = 2.0f; });
    Scene->Update(0.0);
    EXPECT_EQ(Scene->GetBodyCount(), 1u);
    EXPECT_NEAR(Scene->GetBodyMass(Entity), 2.0f, 0.001f);
}

TEST_F(PhysicsSceneLifecycle, ConstraintsWaitForBothPendingBodies)
{
    const ECS::FEntity A = Spawn(-2.0f);
    const ECS::FEntity B = Spawn(2.0f, false);
    Physics::SConstraintDesc Desc;
    Desc.BodyA = A;
    Desc.BodyB = B;
    const uint32 Constraint = Scene->CreateConstraint(Desc);
    ASSERT_NE(Constraint, 0u);
    Scene->Update(0.0);
    EXPECT_EQ((int)Scene->GetLiveJointCount(), 0);
    Registry->Emplace<SSphereColliderComponent>(B);
    Scene->Update(0.0);
    EXPECT_EQ((int)Scene->GetLiveJointCount(), 1);
    Scene->DestroyConstraint(Constraint);
    Scene->Update(0.0);
    EXPECT_EQ((int)Scene->GetLiveJointCount(), 0);
}

TEST_F(PhysicsSceneLifecycle, AConstraintWithNoTargetHoldsTheBodyToTheWorld)
{
    const ECS::FEntity Entity = Spawn(3.0f);
    Registry->Get<SRigidBodyComponent>(Entity).bUseGravity = true;
    Registry->Emplace<SPhysicsConstraintComponent>(Entity).Type = EPhysicsConstraintType::Point;
    for (int Step = 0; Step < 60; ++Step)
    {
        Scene->Update(Dt);
    }
    EXPECT_EQ((int)Scene->GetLiveJointCount(), 1);
    EXPECT_LT(Math::Length(Scene->GetBodyPosition(Entity) - FVector3(3.0f, 0.0f, 0.0f)), 0.05f);
}

TEST_F(PhysicsSceneLifecycle, ADistanceConstraintIsSlackBetweenItsLimitsAndTautAtThem)
{
    const ECS::FEntity Front = Spawn(0.0f);
    const ECS::FEntity Behind = Spawn(-3.0f);
    Physics::SConstraintDesc Rope;
    Rope.Type = EPhysicsConstraintType::Distance;
    Rope.BodyA = Front;
    Rope.BodyB = Behind;
    Rope.Anchor = FVector3(0.0f);
    Rope.AnchorB = FVector3(-3.0f, 0.0f, 0.0f);
    Rope.bHasLimits = true;
    Rope.MaxLimit = 4.0f;
    ASSERT_NE(Scene->CreateConstraint(Rope), 0u);
    Scene->Update(Dt);
    Scene->SetLinearVelocity(Front, FVector3(1.0f, 0.0f, 0.0f));
    for (int Step = 0; Step < 30; ++Step)
    {
        Scene->Update(Dt);
    }
    EXPECT_NEAR(Scene->GetLinearVelocity(Behind).x, 0.0f, 0.001f);
    for (int Step = 0; Step < 90; ++Step)
    {
        Scene->Update(Dt);
    }
    EXPECT_NEAR(Scene->GetLinearVelocity(Behind).x, Scene->GetLinearVelocity(Front).x, 0.05f);
    EXPECT_NEAR(Math::Distance(Scene->GetBodyPosition(Front), Scene->GetBodyPosition(Behind)), 4.0f, 0.05f);
}

TEST_F(PhysicsSceneLifecycle, AConstraintHoldsABodyWhereItWasMovedTheSameFrame)
{
    const ECS::FEntity Front = Spawn(0.0f);
    const ECS::FEntity Behind = Spawn(-9.0f);
    Scene->Update(Dt);
    ECS::Utils::SetEntityWorldTransform(*Registry, Behind, FTransform(FVector3(-2.0f, 0.0f, 0.0f)));
    Physics::SConstraintDesc Hitch;
    Hitch.Type = EPhysicsConstraintType::Point;
    Hitch.BodyA = Front;
    Hitch.BodyB = Behind;
    Hitch.Anchor = FVector3(-1.0f, 0.0f, 0.0f);
    ASSERT_NE(Scene->CreateConstraint(Hitch), 0u);
    for (int Step = 0; Step < 30; ++Step)
    {
        Scene->Update(Dt);
    }
    EXPECT_NEAR(Scene->GetBodyPosition(Front).x, 0.0f, 0.02f);
    EXPECT_NEAR(Scene->GetBodyPosition(Behind).x, -2.0f, 0.02f);
}

TEST_F(PhysicsSceneLifecycle, JointedBodiesTouchOnlyWhenAsked)
{
    for (const bool bCollide : { false, true })
    {
        const ECS::FEntity Front = Spawn(0.0f);
        const ECS::FEntity Behind = Spawn(-2.0f);
        Physics::SConstraintDesc Rope;
        Rope.Type = EPhysicsConstraintType::Distance;
        Rope.BodyA = Front;
        Rope.BodyB = Behind;
        Rope.Anchor = FVector3(0.0f, 2.0f, 0.0f);
        Rope.AnchorB = FVector3(-2.0f, 0.0f, 0.0f);
        Rope.bHasLimits = true;
        Rope.MaxLimit = 4.0f;
        Rope.bCollide = bCollide;
        ASSERT_NE(Scene->CreateConstraint(Rope), 0u);
        Scene->Update(Dt);
        Scene->SetLinearVelocity(Behind, FVector3(2.0f, 0.0f, 0.0f));
        for (int Step = 0; Step < 60; ++Step)
        {
            Scene->Update(Dt);
        }
        EXPECT_EQ(Scene->GetLinearVelocity(Front).x > 0.1f, bCollide);
        Registry->Destroy(Front);
        Registry->Destroy(Behind);
        Scene->Update(Dt);
    }
}

TEST_F(PhysicsSceneLifecycle, RagdollRequestsOwnTemporaryPoseDataAndFilterByOwner)
{
    const ECS::FEntity Owner = Registry->Create();
    TSharedPtr<FPhysicsRagdollHandle> Handle;
    {
        FSkeletonResource Skeleton;
        FSkeletonResource::FBoneInfo Bone;
        Bone.Name = FName("root");
        Bone.ParentIndex = Constants::kIndexNone;
        Bone.LocalTransform = FMatrix4(1.0f);
        Bone.InvBindMatrix = FMatrix4(1.0f);
        Skeleton.Bones.Add(Bone);
        Skeleton.BoneNameToIndex[Bone.Name] = 0;
        TVector<FMatrix4> Globals{ FMatrix4(1.0f) };
        Physics::FRagdollDesc Desc;
        Desc.Entity = Owner;
        Desc.Skeleton = &Skeleton;
        Desc.ComponentBoneGlobals = &Globals;
        Desc.EntityToWorld = FMatrix4(1.0f);
        Handle = Scene->CreateRagdoll(Desc);
    }
    ASSERT_TRUE(Handle);
    EXPECT_FALSE(Scene->IsRagdollReady(*Handle));
    Scene->Update(0.0);
    EXPECT_TRUE(Scene->IsRagdollReady(*Handle));
    EXPECT_EQ(Scene->GetBodyCount(), 1u);
    auto Query = Ray();
    Query.IgnoreEntities.Add(Owner);
    EXPECT_TRUE(Scene->CastRay(Ray()).IsSet());
    EXPECT_FALSE(Scene->CastRay(Query).IsSet());
    Scene->DestroyRagdoll(Handle);
    Scene->Update(0.0);
    EXPECT_EQ(Scene->GetBodyCount(), 0u);
}


// Entity calls reach every limb of a simulating ragdoll, and one limb can be driven alone through its bone's body target.
TEST_F(PhysicsSceneLifecycle, RagdollTakesEntityVelocityAndPerLimbTargets)
{
    const ECS::FEntity Owner = Registry->Create();
    TSharedPtr<FPhysicsRagdollHandle> Handle;
    {
        FSkeletonResource Skeleton;
        const FMatrix4 ChildGlobal = Math::Translate(FMatrix4(1.0f), FVector3(0.0f, 1.0f, 0.0f));
        const char* Names[] = { "root", "child" };
        const FMatrix4 Globals[] = { FMatrix4(1.0f), ChildGlobal };
        for (int32 Index = 0; Index < 2; ++Index)
        {
            FSkeletonResource::FBoneInfo Bone;
            Bone.Name = FName(Names[Index]);
            Bone.ParentIndex = Index == 0 ? Constants::kIndexNone : 0;
            Bone.LocalTransform = Globals[Index];
            Bone.InvBindMatrix = Math::Inverse(Globals[Index]);
            Skeleton.Bones.Add(Bone);
            Skeleton.BoneNameToIndex[Bone.Name] = Index;
        }
        TVector<FMatrix4> BoneGlobals{ Globals[0], Globals[1] };
        Physics::FRagdollDesc Desc;
        Desc.Entity = Owner;
        Desc.Skeleton = &Skeleton;
        Desc.ComponentBoneGlobals = &BoneGlobals;
        Desc.EntityToWorld = FMatrix4(1.0f);
        Handle = Scene->CreateRagdoll(Desc);
    }
    ASSERT_TRUE(Handle);
    EXPECT_FALSE(Scene->GetRagdollBoneTarget(Owner, FName("child")).IsSet());
    Scene->Update(0.0);
    ASSERT_TRUE(Scene->IsRagdollReady(*Handle));

    const SPhysicsBodyTarget Root = Scene->GetRagdollBoneTarget(Owner, FName("root"));
    const SPhysicsBodyTarget Child = Scene->GetRagdollBoneTarget(Owner, FName("child"));
    ASSERT_TRUE(Root.IsSet());
    ASSERT_TRUE(Child.IsSet());
    EXPECT_NE(Root.Slot, Child.Slot);
    EXPECT_FALSE(Scene->GetRagdollBoneTarget(Owner, FName("missing")).IsSet());
    EXPECT_GT(Scene->GetBodyMass(Owner), 0.0f);

    Scene->SetLinearVelocity(Owner, FVector3(3.0f, 0.0f, 0.0f));
    Scene->Update(Dt);
    Physics::FPhysicsBodyState RootState, ChildState;
    ASSERT_TRUE(Scene->TryGetTargetState(Root, RootState));
    ASSERT_TRUE(Scene->TryGetTargetState(Child, ChildState));
    EXPECT_NEAR(RootState.LinearVelocity.x, 3.0f, 0.05f);
    EXPECT_NEAR(ChildState.LinearVelocity.x, 3.0f, 0.05f);
    EXPECT_NEAR(Scene->GetLinearVelocity(Owner).x, 3.0f, 0.05f);

    // The joint shares the limb's push with the rest of the ragdoll, so only the momentum it added is conserved.
    const float ChildMass = ChildState.Mass;
    Scene->SetTargetLinearVelocity(Child, FVector3(0.0f, 0.0f, 5.0f));
    Scene->Update(Dt);
    EXPECT_NEAR(Scene->GetLinearVelocity(Owner).z * Scene->GetBodyMass(Owner), ChildMass * 5.0f, ChildMass * 0.25f);
    EXPECT_NEAR(Scene->GetLinearVelocity(Owner).x, 3.0f, 0.05f);

    Scene->DestroyRagdoll(Handle);
    Scene->Update(0.0);
    EXPECT_FALSE(Scene->GetRagdollBoneTarget(Owner, FName("root")).IsSet());
    EXPECT_FALSE(Scene->TryGetTargetState(Root, RootState));
}

// A sweep's radius reaches bodies the bare ray along the same line misses.
TEST_F(PhysicsSceneLifecycle, ShapeSweepsReachPastTheRayLine)
{
    const ECS::FEntity Entity = Spawn();
    Scene->Update(0.0);

    const FVector3 Start(0.6f, 0.0f, -3.0f);
    const FVector3 End(0.6f, 0.0f, 3.0f);
    EXPECT_FALSE(Scene->CastRay(Ray(0.6f)).IsSet());

    for (const SQueryShape& Shape : { SQueryShape::Sphere(0.2f), SQueryShape::Box(FVector3(0.2f), FQuat::Identity()),
                                      SQueryShape::Capsule(0.2f, 0.5f, FQuat::Identity()) })
    {
        const TOptional<SRayResult> Hit = Scene->CastShapeClosest(Shape, Start, End, ECollisionProfiles::All, {});
        ASSERT_TRUE(Hit.IsSet()) << "shape " << (int)Shape.Type;
        EXPECT_EQ(Hit->Entity, Entity.Value);
        EXPECT_LT(Hit->Location.z, 0.0f) << "the sweep touches the near side of the sphere";

        TVector<SRayResult> All;
        Scene->CastShapeAll(Shape, Start, End, ECollisionProfiles::All, {}, All);
        EXPECT_EQ(All.Num(), 1);
    }
}

TEST_F(PhysicsSceneLifecycle, RaysAndSweepsPassThroughTriggers)
{
    const ECS::FEntity Solid = Spawn();
    const ECS::FEntity Trigger = Registry->Create();
    Registry->Emplace<STransformComponent>(Trigger).SetLocation(FVector3(0.0f, 0.0f, -2.0f));
    Registry->Emplace<SRigidBodyComponent>(Trigger).BodyType = EBodyType::Static;
    SSphereColliderComponent& Sphere = Registry->Emplace<SSphereColliderComponent>(Trigger);
    Sphere.Radius = 0.5f;
    Sphere.bIsTrigger = true;
    Scene->Update(0.0);

    const ECS::FEntity Unrelated = Registry->Create();
    for (const bool bWithIgnoreList : { false, true })
    {
        SRayCastSettings Query = Ray();
        if (bWithIgnoreList)
        {
            Query.IgnoreEntities.Add(Unrelated);
        }

        const TOptional<SRayResult> Hit = Scene->CastRay(Query);
        ASSERT_TRUE(Hit.IsSet()) << "ignore list " << bWithIgnoreList;
        EXPECT_EQ(Hit->Entity, Solid.Value);
        EXPECT_NEAR(Hit->Location.z, -0.5f, 0.05f);
        EXPECT_TRUE(Scene->CastRayAny(Query));

        TVector<SRayResult> All;
        Scene->CastRayAll(Query, All);
        ASSERT_EQ(All.Num(), 1);
        EXPECT_EQ(All[0].Entity, Solid.Value);
    }

    SRayCastSettings OnlyTrigger = Ray();
    OnlyTrigger.IgnoreEntities.Add(Solid);
    EXPECT_FALSE(Scene->CastRayAny(OnlyTrigger)) << "the trigger alone never blocks";
    EXPECT_FALSE(Scene->CastRay(OnlyTrigger).IsSet());

    const FVector3 Start(0.0f, 0.0f, -3.0f);
    const FVector3 End(0.0f, 0.0f, 3.0f);
    const SQueryShape Probe = SQueryShape::Sphere(0.2f);
    const TOptional<SRayResult> Swept = Scene->CastShapeClosest(Probe, Start, End, ECollisionProfiles::All, {});
    ASSERT_TRUE(Swept.IsSet());
    EXPECT_EQ(Swept->Entity, Solid.Value);

    TVector<SRayResult> SweptAll;
    Scene->CastShapeAll(Probe, Start, End, ECollisionProfiles::All, {}, SweptAll);
    ASSERT_EQ(SweptAll.Num(), 1);
    EXPECT_EQ(SweptAll[0].Entity, Solid.Value);
}

TEST_F(PhysicsSceneLifecycle, AnyHitAndSingleEntityRays)
{
    const ECS::FEntity Near = Spawn(0.0f);
    const ECS::FEntity Far = Spawn(3.0f);
    Scene->Update(0.0);

    SRayCastSettings Along;
    Along.Start = FVector3(-5.0f, 0.0f, 0.0f);
    Along.End = FVector3(5.0f, 0.0f, 0.0f);
    EXPECT_TRUE(Scene->CastRayAny(Along));
    Along.IgnoreEntities.Add(Near);
    Along.IgnoreEntities.Add(Far);
    EXPECT_FALSE(Scene->CastRayAny(Along)) << "both blockers are ignored";

    const TOptional<SRayResult> Hit = Scene->CastRayAgainst(Far, Along.Start, Along.End);
    ASSERT_TRUE(Hit.IsSet()) << "the near body in front does not block a ray aimed at one entity";
    EXPECT_EQ(Hit->Entity, Far.Value);
    EXPECT_NEAR(Hit->Location.x, 2.5f, 0.05f);
    EXPECT_FALSE(Scene->CastRayAgainst(Far, FVector3(-5.0f, 2.0f, 0.0f), FVector3(5.0f, 2.0f, 0.0f)).IsSet());
}

TEST_F(PhysicsSceneLifecycle, OverlapsFollowShapeRotationAndLayerMask)
{
    const ECS::FEntity Entity = Spawn();
    Scene->Update(0.0);

    SOverlapResult Found[4];
    const FVector3 Above(0.0f, 1.2f, 0.0f);
    EXPECT_EQ(Scene->OverlapShape(SQueryShape::Capsule(0.1f, 1.0f, FQuat::Identity()), Above, ECollisionProfiles::All, {}, Found), 1)
        << "a standing capsule reaches down into the sphere";
    EXPECT_EQ(Found[0].Entity, Entity);

    const FQuat Lying = Math::FromAxisAngle(FVector3(0.0f, 0.0f, 1.0f), Math::HalfPi<float>());
    EXPECT_EQ(Scene->OverlapShape(SQueryShape::Capsule(0.1f, 1.0f, Lying), Above, ECollisionProfiles::All, {}, Found), 0)
        << "the same capsule lying down stays above it";

    EXPECT_EQ(Scene->OverlapShape(SQueryShape::Sphere(1.0f), FVector3(0.0f), (ECollisionProfiles)0, {}, Found), 0)
        << "an empty layer mask matches nothing";
}

TEST_F(PhysicsSceneLifecycle, OverlapReturnsACompoundBodyOnlyOnce)
{
    const ECS::FEntity Entity = SpawnCompound();
    Scene->Update(0.0);

    SOverlapResult Found[4];
    EXPECT_EQ(Scene->OverlapSphere(FVector3(0.0f), 1.0f, {}, Found), 1)
        << "a compound body's shapes must collapse to one entity";
    EXPECT_EQ(Found[0].Entity, Entity);

    EXPECT_EQ(Scene->OverlapBox(FVector3(0.0f), FVector3(1.0f), FQuat::Identity(), {}, Found), 1);
    EXPECT_EQ(Found[0].Entity, Entity);

    EXPECT_EQ(Scene->OverlapShape(SQueryShape::Sphere(1.0f), FVector3(0.0f), ECollisionProfiles::All, {}, Found), 1);
    EXPECT_EQ(Found[0].Entity, Entity);
}

TEST_F(PhysicsSceneLifecycle, CompoundCylinderSubShapeBuildsACylinderHullNotABoxHull)
{
    SCompoundColliderComponent Compound;
    SCompoundSubShape& Child = Compound.Shapes.AddDefaultedGetRef();
    Child.Type = ECompoundShapeType::Cylinder;
    Child.Radius = 0.4f;
    Child.HalfHeight = 0.6f;

    TVector<Physics::FPendingShape> Shapes;
    ASSERT_TRUE(Scene->BuildCompoundShapes(Compound, FVector3(1.0f), Shapes));
    ASSERT_EQ(Shapes.Num(), 1);

    EXPECT_EQ(Shapes[0].Hull, Scene->GetOrCreateCylinderHull(Child.Radius, Child.HalfHeight))
        << "a Cylinder sub-shape must resolve to the cylinder hull cache entry";
    EXPECT_NE(Shapes[0].Hull, Scene->GetOrCreateBoxHull(Child.HalfExtent))
        << "a Cylinder sub-shape must not fall through to the box hull used for the default case";
}

TEST_F(PhysicsSceneLifecycle, OverlapReturnsACompoundBodyOnceWhenManyBodiesSitBetweenItsShapes)
{
    constexpr int32 ClusterCount = 10;
    for (int32 i = 0; i < ClusterCount; ++i)
    {
        Spawn(-49.0f + static_cast<float>(i));
        Spawn(49.0f - static_cast<float>(i));
    }
    SpawnCompound(50.0f);
    Scene->Update(0.0);

    SOverlapResult Found[32];
    const int32 Count = Scene->OverlapBox(FVector3(0.0f), FVector3(60.0f, 1.0f, 1.0f), FQuat::Identity(), {}, Found);
    EXPECT_EQ(Count, ClusterCount * 2 + 1) << "the compound's far shapes must not be reported twice";
}

TEST_F(PhysicsSceneLifecycle, OverlapFillsTheBufferWithoutDuplicatesWhenMoreEntitiesOverlapThanFit)
{
    TVector<ECS::FEntity> Entities;
    for (int32 i = 0; i < 5; ++i)
    {
        Entities.Add(SpawnCompound());
    }
    Scene->Update(0.0);

    SOverlapResult Found[2];
    const int32 Count = Scene->OverlapSphere(FVector3(0.0f), 1.0f, {}, Found);
    EXPECT_EQ(Count, 2) << "the buffer should be filled exactly, not short-circuited by a false duplicate";
    EXPECT_NE(Found[0].Entity, Found[1].Entity);
    for (const SOverlapResult& Result : Found)
    {
        EXPECT_TRUE(Algo::Contains(Entities, Result.Entity));
    }
}

TEST_F(PhysicsSceneLifecycle, ClosestPointAndBoundsMeasureTheColliders)
{
    const ECS::FEntity Entity = Spawn();
    Scene->Update(0.0);

    FVector3 Closest;
    ASSERT_TRUE(Scene->GetClosestPointOnBody(Entity, FVector3(3.0f, 0.0f, 0.0f), Closest));
    EXPECT_NEAR(Closest.x, 0.5f, 0.01f);

    SAABB Bounds;
    ASSERT_TRUE(Scene->GetBodyBounds(Entity, Bounds));
    EXPECT_NEAR(Bounds.Min.x, -0.5f, 0.05f);
    EXPECT_NEAR(Bounds.Max.y, 0.5f, 0.05f);

    EXPECT_FALSE(Scene->GetBodyBounds(ECS::NullEntity, Bounds));
}

namespace
{
    // What a system draining the queues sees, checked against the character's own delegates.
    struct FCharacterEventCounter
    {
        ECS::TEventReader<SCharacterLandedEvent> LandedReader;
        ECS::TEventReader<SCharacterJumpedEvent> JumpedReader;
        int32 Landings = 0;
        int32 Jumps = 0;
        float LastImpactSpeed = 0.0f;
        int32 LastJumpCount = 0;

        void Drain(ECS::FEventQueues& Queues)
        {
            for (const SCharacterLandedEvent& Event : ECS::ReadEvents(Queues, LandedReader))
            {
                ++Landings;
                LastImpactSpeed = Event.ImpactSpeed;
            }
            for (const SCharacterJumpedEvent& Event : ECS::ReadEvents(Queues, JumpedReader))
            {
                ++Jumps;
                LastJumpCount = Event.JumpCount;
            }
        }
    };
}

TEST_F(PhysicsSceneLifecycle, CharacterLandingAndJumpReachTheDelegateAndTheQueue)
{
    SpawnFloor();

    const ECS::FEntity Character = Registry->Create();
    Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 3.0f, 0.0f));
    Registry->Emplace<SCharacterPhysicsComponent>(Character);
    SCharacterMovementComponent& Movement = Registry->Emplace<SCharacterMovementComponent>(Character);

    int32 DelegateLandings = 0;
    int32 DelegateJumps = 0;
    Movement.OnLanded.AddLambda([&](const SCharacterLandedEvent& Event)
    {
        ++DelegateLandings;
        EXPECT_EQ(Event.Entity, Character);
        EXPECT_GT(Event.GroundNormal.y, 0.9f);
    });
    Movement.OnJumped.AddLambda([&](const SCharacterJumpedEvent& Event)
    {
        ++DelegateJumps;
        EXPECT_EQ(Event.Entity, Character);
        EXPECT_GT(Event.Velocity.y, 0.0f);
    });

    FCharacterEventCounter Counter;
    auto Step = [&](int32 Steps)
    {
        for (int32 Index = 0; Index < Steps; ++Index)
        {
            Scene->Update(Dt);
            World->FlushCommands();
            Counter.Drain(World->GetEvents());
            World->GetEvents().Advance();
        }
    };

    Step(120);
    EXPECT_TRUE(Registry->Get<SCharacterMovementComponent>(Character).bGrounded);
    EXPECT_EQ(DelegateLandings, 1) << "falling three meters onto the floor is one landing";
    EXPECT_EQ(Counter.Landings, 1);
    EXPECT_GT(Counter.LastImpactSpeed, 1.0f) << "the fall carries real speed into the landing";
    EXPECT_EQ(Counter.Jumps, 0);

    Registry->Get<SCharacterMovementComponent>(Character).bPendingJump = true;
    Step(1);
    EXPECT_EQ(DelegateJumps, 1);
    EXPECT_EQ(Counter.Jumps, 1);
    EXPECT_EQ(Counter.LastJumpCount, 1) << "the jump off the ground is the first since landing";

    Step(120);
    EXPECT_EQ(DelegateLandings, 2) << "coming back down from the jump is the second landing";
    EXPECT_EQ(Counter.Landings, 2);
    EXPECT_EQ(Counter.Jumps, 1) << "standing still afterwards raises nothing further";
}

// Three meters a second reached over half a second, as an elevator or a slow cart.
TEST_F(PhysicsSceneLifecycle, ACharacterStandsStillOnAMovingPlatform)
{
    const ECS::FEntity Platform = SpawnPlatform();
    const ECS::FEntity Character = SpawnCharacter();
    for (int32 Step = 0; Step < 30; ++Step) { Scene->Update(Dt); }

    float X = 0.0f, Speed = 0.0f, Worst = 0.0f;
    for (int32 Step = 0; Step < 120; ++Step)
    {
        Speed = Math::Min(Speed + kPlatformSpeed * Dt / 0.5f, kPlatformSpeed);
        X += Speed * Dt;
        Registry->Get<ECS::Write<STransformComponent>>(Platform).SetLocation(FVector3(X, -0.5f, 0.0f));
        Scene->Update(Dt);
        Worst = Math::Max(Worst, Math::Abs(Registry->Get<SCharacterPhysicsComponent>(Character).Character->Position.x - X));
    }
    EXPECT_LT(Worst, 0.01f) << "it goes with the platform";
    EXPECT_NEAR(Registry->Get<SCharacterMovementComponent>(Character).Velocity.x, kPlatformSpeed, 0.05f);
    EXPECT_TRUE(Registry->Get<SCharacterMovementComponent>(Character).bGrounded);
}

// A car that turns and rocks moves its roof in an arc, which a rider carried by speed alone slides off bit by bit.
TEST_F(PhysicsSceneLifecycle, ARiderKeepsItsPlaceOnACarThatTurnsAndRocks)
{
    const ECS::FEntity Car = SpawnPlatform();
    SRigidBodyComponent& Body = Registry->Get<SRigidBodyComponent>(Car);
    Body.BodyType = EBodyType::Dynamic;
    Body.bUseGravity = false;
    const ECS::FEntity Character = SpawnCharacter();
    Registry->Get<STransformComponent>(Character).SetLocation(FVector3(1.5f, 1.0f, 0.5f));
    for (int32 Step = 0; Step < 30; ++Step)
    {
        Scene->SetLinearVelocity(Car, FVector3(0.0f));
        Scene->SetAngularVelocity(Car, FVector3(0.0f));
        Scene->Update(Dt);
    }

    Physics::FPhysicsBodyState State;
    const auto& Handle = *Registry->Get<SCharacterPhysicsComponent>(Character).Character;
    const float FeetBelow = Handle.Position.y;
    const auto Spot = [&]
    {
        EXPECT_TRUE(Scene->TryGetBodyState(Car, State));
        return Math::Inverse(State.Rotation) * (Handle.Position - FVector3(0.0f, FeetBelow, 0.0f) - State.Position);
    };
    const FVector3 Stood = Spot();
    float Speed = 0.0f, Worst = 0.0f;
    for (int32 Step = 0; Step < 180; ++Step)
    {
        Speed += 6.0f * Dt;
        Scene->SetLinearVelocity(Car, FVector3(Speed, 0.0f, 0.0f));
        Scene->SetAngularVelocity(Car, FVector3(0.0f, 1.0f, 0.3f * Math::Cos(Step * Dt * 9.0f)));
        Scene->Update(Dt);
        const FVector3 Slipped = Spot() - Stood;
        Worst = Math::Max(Worst, Math::Sqrt(Slipped.x * Slipped.x + Slipped.z * Slipped.z));
    }
    EXPECT_GT(Speed, 17.0f);
    EXPECT_LT(Worst, 0.02f);
    EXPECT_TRUE(Registry->Get<SCharacterMovementComponent>(Character).bGrounded);
}

// A client's character on the host goes only as far as the client's moves take it, and ground that moves still carries it.
TEST_F(PhysicsSceneLifecycle, ACommandedCharacterTakesOneStepForEachCommand)
{
    SpawnFloor();
    const ECS::FEntity Character = SpawnCharacter();
    for (int32 Step = 0; Step < 30; ++Step) { Scene->Update(Dt); }
    Scene->SetCharacterNetDrive(Character, Physics::ECharacterNetDrive::Commands);

    Physics::FCharacterMoveInput Walk;
    Walk.Direction = FVector3(1.0f, 0.0f, 0.0f);
    Walk.Throttle  = 1.0f;
    Walk.bHasMove  = true;
    bool bCommand  = false;
    Scene->SetCharacterStepHook([&](float, bool bAfter) { if (!bAfter && bCommand) { Scene->CommandCharacter(Character, Walk); } });

    const auto& Handle = *Registry->Get<SCharacterPhysicsComponent>(Character).Character;
    for (int32 Step = 0; Step < 20; ++Step) { Scene->Update(Dt); }
    EXPECT_NEAR(Handle.Position.x, 0.0f, 1.0e-4f);

    bCommand = true;
    for (int32 Step = 0; Step < 60; ++Step) { Scene->Update(Dt); }
    const float Walked = Handle.Position.x;
    EXPECT_GT(Walked, 1.0f);

    bCommand = false;
    for (int32 Step = 0; Step < 20; ++Step) { Scene->Update(Dt); }
    EXPECT_NEAR(Handle.Position.x, Walked, 1.0e-4f) << "no command, no step";
}

TEST_F(PhysicsSceneLifecycle, AHeldCharacterIsCarriedByItsPlatform)
{
    const ECS::FEntity Platform = SpawnPlatform();
    const ECS::FEntity Character = SpawnCharacter();
    for (int32 Step = 0; Step < 30; ++Step) { Scene->Update(Dt); }

    float X = 0.0f;
    const auto Ride = [&](int32 Steps)
    {
        for (int32 Step = 0; Step < Steps; ++Step)
        {
            X += kPlatformSpeed * Dt;
            Registry->Get<ECS::Write<STransformComponent>>(Platform).SetLocation(FVector3(X, -0.5f, 0.0f));
            Scene->Update(Dt);
        }
    };
    const auto& Handle = *Registry->Get<SCharacterPhysicsComponent>(Character).Character;
    Ride(30);
    const float Aside = Handle.Position.x - X;
    Scene->SetCharacterNetDrive(Character, Physics::ECharacterNetDrive::Commands);
    Ride(30);
    EXPECT_NEAR(Handle.Position.x - X, Aside, 0.01f);
}

// What a correction does on a moving car, which is rewound to no earlier pose than the one it has.
TEST_F(PhysicsSceneLifecycle, AReplayOnMovingGroundKeepsTheCharacterWhereItStoodOnIt)
{
    const ECS::FEntity Platform = SpawnPlatform();
    const ECS::FEntity Character = SpawnCharacter();
    for (int32 Step = 0; Step < 30; ++Step) { Scene->Update(Dt); }

    float X = 0.0f;
    Physics::FCharacterNetState Earlier;
    for (int32 Step = 0; Step < 60; ++Step)
    {
        X += kPlatformSpeed * Dt;
        Registry->Get<ECS::Write<STransformComponent>>(Platform).SetLocation(FVector3(X, -0.5f, 0.0f));
        Scene->Update(Dt);
        if (Step == 49) { ASSERT_TRUE(Scene->GetCharacterNetState(Character, Earlier)); }
    }
    ASSERT_TRUE(Earlier.Ground == Platform);

    const auto& Handle = *Registry->Get<SCharacterPhysicsComponent>(Character).Character;
    const float Before = Handle.Position.x;
    ASSERT_TRUE(Scene->SetCharacterNetState(Character, Earlier));
    Physics::FCharacterMoveInput Stand;
    Stand.bGroundHeld = true;
    for (int32 Move = 0; Move < 10; ++Move) { ASSERT_TRUE(Scene->SimulateCharacterStep(Character, Stand, Dt, true)); }
    EXPECT_NEAR(Handle.Position.x, Before, 0.02f);
    EXPECT_NEAR(Registry->Get<SCharacterMovementComponent>(Character).Velocity.x, kPlatformSpeed, 0.05f);
}

TEST_F(PhysicsSceneLifecycle, AReplayCrouchesWithoutTellingAnybody)
{
    SpawnFloor();
    const ECS::FEntity Character = SpawnCharacter();
    for (int32 Step = 0; Step < 30; ++Step) { Scene->Update(Dt); }
    Physics::FCharacterNetState Standing;
    ASSERT_TRUE(Scene->GetCharacterNetState(Character, Standing));

    int32 Crouches = 0;
    Registry->Get<SCharacterMovementComponent>(Character).OnCrouchChanged.AddLambda([&](const SCharacterCrouchEvent&) { ++Crouches; });
    Physics::FCharacterMoveInput Input;
    Input.bCrouch = true;
    ASSERT_TRUE(Scene->SimulateCharacterStep(Character, Input, Dt, true));

    const SCharacterMovementComponent& Movement = Registry->Get<SCharacterMovementComponent>(Character);
    const auto& Handle = *Registry->Get<SCharacterPhysicsComponent>(Character).Character;
    EXPECT_TRUE(Movement.bIsCrouched);
    EXPECT_FLOAT_EQ(Handle.HalfHeight, Movement.CrouchHalfHeight);

    ASSERT_TRUE(Scene->SetCharacterNetState(Character, Standing));
    EXPECT_FALSE(Movement.bIsCrouched) << "the state it goes back to was standing";
    EXPECT_FLOAT_EQ(Handle.HalfHeight, Registry->Get<SCharacterPhysicsComponent>(Character).HalfHeight);
    Scene->DispatchPendingEvents();
    World->GetEvents().Advance();
    EXPECT_EQ(Crouches, 0);
}

TEST_F(PhysicsSceneLifecycle, AnEasedChangeMovesTheCharacterAtOnceAndDrawsItSlidingThere)
{
    SpawnFloor();
    const ECS::FEntity Character = SpawnCharacter();
    for (int32 Step = 0; Step < 30; ++Step) { Scene->Update(Dt); }

    constexpr float kAside = 0.3f;
    const auto MoveAside = [&](float Distance)
    {
        Scene->EaseCharacter(Character, [&]
        {
            Physics::FCharacterNetState State;
            Scene->GetCharacterNetState(Character, State);
            State.Position.z += Distance;
            Scene->SetCharacterNetState(Character, State);
        });
    };
    const auto& Handle = *Registry->Get<SCharacterPhysicsComponent>(Character).Character;
    const auto DrawnAside = [&] { return Registry->Get<STransformComponent>(Character).GetLocation().z; };

    MoveAside(kAside);
    EXPECT_NEAR(Handle.Position.z, kAside, 1.0e-4f);
    EXPECT_NEAR(Handle.Position.z + Handle.Slide.z, 0.0f, 1.0e-4f) << "still seen where it was";

    float Last = 0.0f;
    for (int32 Step = 0; Step < 60; ++Step)
    {
        Scene->Update(Dt);
        Scene->DispatchPendingEvents();
        EXPECT_GE(DrawnAside(), Last - 1.0e-4f) << Step;
        EXPECT_LT(DrawnAside() - Last, kAside * 0.35f) << Step;
        Last = DrawnAside();
    }
    EXPECT_NEAR(Last, kAside, 2.0e-3f);

    MoveAside(5.0f);
    EXPECT_EQ(Handle.Slide, FVector3(0.0f)) << "a teleport is drawn as one";
}

TEST_F(PhysicsSceneLifecycle, CharacterSpawnedOnTheFloorDoesNotReportALanding)
{
    SpawnFloor();

    const ECS::FEntity Character = Registry->Create();
    Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 0.0f, 0.0f));
    Registry->Emplace<SCharacterPhysicsComponent>(Character);
    Registry->Emplace<SCharacterMovementComponent>(Character);

    FCharacterEventCounter Counter;
    for (int32 Index = 0; Index < 60; ++Index)
    {
        Scene->Update(Dt);
        World->FlushCommands();
        Counter.Drain(World->GetEvents());
        World->GetEvents().Advance();
    }

    EXPECT_TRUE(Registry->Get<SCharacterMovementComponent>(Character).bGrounded);
    EXPECT_EQ(Counter.Landings, 0) << "a character placed on the ground never arrived there";
}

// A character the mover leaves standing inside a trigger stays overlapped until the trigger goes away.
TEST_F(PhysicsSceneLifecycle, ACharacterStandingInATriggerStaysOverlapped)
{
    SpawnFloor();

    for (const EBodyType TriggerType : { EBodyType::Static, EBodyType::Dynamic })
    {
        const ECS::FEntity Character = Registry->Create();
        Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 0.0f, 0.0f));
        Registry->Emplace<SCharacterPhysicsComponent>(Character);
        Registry->Emplace<SCharacterMovementComponent>(Character);

        ECS::TEventReader<SCollisionEvent> Reader;
        int32 Begins = 0;
        int32 Ends = 0;
        auto Step = [&](int32 Steps)
        {
            for (int32 Index = 0; Index < Steps; ++Index)
            {
                Scene->Update(Dt);
                Scene->DispatchPendingEvents();
                World->FlushCommands();
                for (const SCollisionEvent& Event : ECS::ReadEvents(World->GetEvents(), Reader))
                {
                    if (Event.Entity == Character)
                    {
                        Begins += Event.Kind == ECollisionEventKind::OverlapBegin;
                        Ends += Event.Kind == ECollisionEventKind::OverlapEnd;
                    }
                }
                World->GetEvents().Advance();
            }
        };
        Step(60);

        const FVector3 Standing = Registry->Get<SCharacterPhysicsComponent>(Character).Character->Position;
        const ECS::FEntity Trigger = Registry->Create();
        Registry->Emplace<STransformComponent>(Trigger).SetLocation(Standing);
        SRigidBodyComponent& Body = Registry->Emplace<SRigidBodyComponent>(Trigger);
        Body.BodyType = TriggerType;
        Body.bUseGravity = false;
        SSphereColliderComponent& Sphere = Registry->Emplace<SSphereColliderComponent>(Trigger);
        Sphere.Radius = 3.0f;
        Sphere.bIsTrigger = true;

        Step(60);
        EXPECT_EQ(Begins, 1) << "trigger body type " << (int)TriggerType;
        EXPECT_EQ(Ends, 0) << "the character never left the trigger, body type " << (int)TriggerType;
        EXPECT_NEAR(Math::Length(Registry->Get<SCharacterPhysicsComponent>(Character).Character->Position - Standing), 0.0f, 0.001f)
            << "a trigger never pushes the character out of itself";

        Registry->Destroy(Trigger);
        Step(2);
        EXPECT_EQ(Begins, 1);
        EXPECT_EQ(Ends, 1) << "destroying the trigger ends the overlap, body type " << (int)TriggerType;

        Registry->Destroy(Character);
    }
}

TEST_F(PhysicsSceneLifecycle, TriggerOverlapReportsAPointOnTheVisitorAndAUnitNormal)
{
    SpawnFloor();

    const ECS::FEntity Character = Registry->Create();
    Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 0.0f, 0.0f));
    Registry->Emplace<SCharacterPhysicsComponent>(Character);
    Registry->Emplace<SCharacterMovementComponent>(Character);

    ECS::TEventReader<SCollisionEvent> Reader;
    TVector<SCollisionEvent> Begins;
    auto Step = [&](int32 Steps)
    {
        for (int32 Index = 0; Index < Steps; ++Index)
        {
            Scene->Update(Dt);
            Scene->DispatchPendingEvents();
            World->FlushCommands();
            for (const SCollisionEvent& Event : ECS::ReadEvents(World->GetEvents(), Reader))
            {
                if (Event.Kind == ECollisionEventKind::OverlapBegin)
                {
                    Begins.Add(Event);
                }
            }
            World->GetEvents().Advance();
        }
    };
    Step(60);

    const FPhysicsCharacterHandle& Handle = *Registry->Get<SCharacterPhysicsComponent>(Character).Character;
    const FVector3 Standing = Handle.Position;
    const FVector3 TriggerCenter = Standing + FVector3(1.0f, 0.0f, 0.0f);
    const ECS::FEntity Trigger = Registry->Create();
    Registry->Emplace<STransformComponent>(Trigger).SetLocation(TriggerCenter);
    Registry->Emplace<SRigidBodyComponent>(Trigger).BodyType = EBodyType::Static;
    constexpr float TriggerRadius = 1.0f;
    SSphereColliderComponent& Sphere = Registry->Emplace<SSphereColliderComponent>(Trigger);
    Sphere.Radius = TriggerRadius;
    Sphere.bIsTrigger = true;

    Step(2);
    ASSERT_EQ(Begins.Num(), 2) << "one overlap begin for each side";
    for (const SCollisionEvent& Event : Begins)
    {
        const float TowardOtherX = Event.Entity == Trigger ? -1.0f : 1.0f;
        EXPECT_NEAR(Math::Length(Event.Normal), 1.0f, 0.001f);
        EXPECT_GT(Event.Normal.x * TowardOtherX, 0.9f) << "the normal points from self toward the other body";
        EXPECT_NEAR(Event.Point.x, Standing.x + Handle.Radius, 0.05f) << "the point is the capsule surface nearest the trigger";
        EXPECT_NEAR(Event.Point.z, Standing.z, 0.05f);
        EXPECT_LE(Math::Length(Event.Point - TriggerCenter), TriggerRadius) << "the point lies inside the trigger";
    }
}

TEST_F(PhysicsSceneLifecycle, ADynamicRigidBodyMovingIntoATriggerDeliversOverlapToBoth)
{
    const ECS::FEntity Body = Spawn(-3.0f);
    Scene->SetLinearVelocity(Body, FVector3(1.0f, 0.0f, 0.0f));

    const ECS::FEntity Trigger = Registry->Create();
    Registry->Emplace<STransformComponent>(Trigger).SetLocation(FVector3(0.0f, 0.0f, 0.0f));
    Registry->Emplace<SRigidBodyComponent>(Trigger).BodyType = EBodyType::Static;
    SSphereColliderComponent& Sphere = Registry->Emplace<SSphereColliderComponent>(Trigger);
    Sphere.Radius = 1.0f;
    Sphere.bIsTrigger = true;

    ECS::TEventReader<SCollisionEvent> Reader;
    bool bBodyOverlapped = false;
    bool bTriggerOverlapped = false;
    for (int32 Index = 0; Index < 240; ++Index)
    {
        Scene->Update(Dt);
        Scene->DispatchPendingEvents();
        World->FlushCommands();
        for (const SCollisionEvent& Event : ECS::ReadEvents(World->GetEvents(), Reader))
        {
            if (Event.Kind == ECollisionEventKind::OverlapBegin)
            {
                bBodyOverlapped |= Event.Entity == Body;
                bTriggerOverlapped |= Event.Entity == Trigger;
            }
        }
        World->GetEvents().Advance();
    }

    EXPECT_TRUE(bBodyOverlapped) << "the moving rigid body receives its own overlap begin";
    EXPECT_TRUE(bTriggerOverlapped) << "the trigger receives an overlap begin for the visiting body";
}

TEST_F(PhysicsSceneLifecycle, SwitchingAStaticBodyToDynamicLetsItTriggerAfterward)
{
    const ECS::FEntity Body = Spawn(-3.0f);
    Registry->Get<SRigidBodyComponent>(Body).BodyType = EBodyType::Static;

    const ECS::FEntity Trigger = Registry->Create();
    Registry->Emplace<STransformComponent>(Trigger).SetLocation(FVector3(0.0f, 0.0f, 0.0f));
    Registry->Emplace<SRigidBodyComponent>(Trigger).BodyType = EBodyType::Static;
    SSphereColliderComponent& Sphere = Registry->Emplace<SSphereColliderComponent>(Trigger);
    Sphere.Radius = 1.0f;
    Sphere.bIsTrigger = true;

    Scene->Update(Dt);
    Scene->DispatchPendingEvents();
    World->FlushCommands();

    Scene->ChangeBodyMotionType(Body, EBodyType::Dynamic);
    Scene->SetLinearVelocity(Body, FVector3(1.0f, 0.0f, 0.0f));

    ECS::TEventReader<SCollisionEvent> Reader;
    bool bBodyOverlapped = false;
    for (int32 Index = 0; Index < 240; ++Index)
    {
        Scene->Update(Dt);
        Scene->DispatchPendingEvents();
        World->FlushCommands();
        for (const SCollisionEvent& Event : ECS::ReadEvents(World->GetEvents(), Reader))
        {
            bBodyOverlapped |= Event.Kind == ECollisionEventKind::OverlapBegin && Event.Entity == Body;
        }
        World->GetEvents().Advance();
    }

    EXPECT_TRUE(bBodyOverlapped) << "a body made dynamic after being static still triggers once it moves into a trigger";
}

namespace
{
    // The lowest point of the character's capsule, which crouching and standing must leave where it is.
    float CapsuleBottom(const SCharacterPhysicsComponent& Physics)
    {
        const FPhysicsCharacterHandle& Character = *Physics.Character;
        return Character.Position.y + Character.TranslationOffset.y - Character.CrouchDrop - Character.HalfHeight - Character.Radius;
    }
}

// Crouching keeps the feet down, and standing waits under a low ceiling until the ceiling is gone.
TEST_F(PhysicsSceneLifecycle, CrouchKeepsTheFeetAndWaitsForRoomToStand)
{
    SpawnFloor();

    const ECS::FEntity Character = Registry->Create();
    Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 1.0f, 0.0f));
    Registry->Emplace<SCharacterPhysicsComponent>(Character);
    Registry->Emplace<SCharacterMovementComponent>(Character);

    int32 Crouches = 0;
    int32 Stands = 0;
    Registry->Get<SCharacterMovementComponent>(Character).OnCrouchChanged.AddLambda([&](const SCharacterCrouchEvent& Event)
    {
        EXPECT_EQ(Event.Entity, Character);
        (Event.bCrouched ? Crouches : Stands) += 1;
    });

    auto Step = [&](int32 Steps)
    {
        for (int32 Index = 0; Index < Steps; ++Index)
        {
            Scene->Update(Dt);
            World->FlushCommands();
            World->GetEvents().Advance();
        }
    };

    Step(90);
    const SCharacterPhysicsComponent& Physics = Registry->Get<SCharacterPhysicsComponent>(Character);
    ASSERT_TRUE(Physics.Character);
    const float Feet = CapsuleBottom(Physics);
    const float StandingTop = Feet + 2.0f * (Physics.HalfHeight + Physics.Radius);

    Registry->Get<SCharacterMovementComponent>(Character).bWantsToCrouch = true;
    Step(2);
    const SCharacterMovementComponent& Movement = Registry->Get<SCharacterMovementComponent>(Character);
    EXPECT_TRUE(Movement.bIsCrouched);
    EXPECT_FLOAT_EQ(Physics.Character->HalfHeight, Movement.CrouchHalfHeight);
    EXPECT_NEAR(CapsuleBottom(Physics), Feet, 0.01f) << "the capsule shrinks from the top, so the feet stay on the floor";
    EXPECT_EQ(Crouches, 1);

    // A ceiling between the crouched head and where a standing head would be.
    const float CrouchedTop = Feet + 2.0f * (Movement.CrouchHalfHeight + Physics.Radius);
    const ECS::FEntity Ceiling = Registry->Create();
    Registry->Emplace<STransformComponent>(Ceiling).SetLocation(FVector3(0.0f, (CrouchedTop + StandingTop) * 0.5f + 0.25f, 0.0f));
    Registry->Emplace<SRigidBodyComponent>(Ceiling).BodyType = EBodyType::Static;
    Registry->Emplace<SBoxColliderComponent>(Ceiling).HalfExtent = FVector3(5.0f, 0.25f, 5.0f);
    Step(2);

    Registry->Get<SCharacterMovementComponent>(Character).bWantsToCrouch = false;
    Step(10);
    EXPECT_TRUE(Movement.bIsCrouched) << "there is no room to stand under the ceiling";
    EXPECT_EQ(Stands, 0);

    Registry->Destroy(Ceiling);
    Step(10);
    EXPECT_FALSE(Movement.bIsCrouched) << "with the ceiling gone the character stands";
    EXPECT_FLOAT_EQ(Physics.Character->HalfHeight, Physics.HalfHeight);
    EXPECT_NEAR(CapsuleBottom(Physics), Feet, 0.01f);
    EXPECT_EQ(Stands, 1);
}

// A character another peer controls takes the velocity and crouch it is sent, and stands when told even under a ceiling, since the host found the room.
TEST_F(PhysicsSceneLifecycle, AMirroredCharacterFollowsTheMovementStateItIsSent)
{
    SpawnFloor();

    const ECS::FEntity Character = Registry->Create();
    Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 1.0f, 0.0f));
    Registry->Emplace<SCharacterPhysicsComponent>(Character);
    Registry->Emplace<SCharacterMovementComponent>(Character);

    auto Step = [&](int32 Steps)
    {
        for (int32 Index = 0; Index < Steps; ++Index)
        {
            Scene->Update(Dt);
            World->FlushCommands();
            World->GetEvents().Advance();
        }
    };

    Step(30);
    const SCharacterPhysicsComponent& Physics = Registry->Get<SCharacterPhysicsComponent>(Character);
    ASSERT_TRUE(Physics.Character);
    const float Feet = CapsuleBottom(Physics);
    Scene->SetCharacterNetDrive(Character, Physics::ECharacterNetDrive::FollowTransform);

    SCharacterMovementComponent& Movement = Registry->Get<SCharacterMovementComponent>(Character);
    Movement.Velocity       = FVector3(3.0f, 0.0f, 0.0f);
    Movement.bWantsToCrouch = true;
    Step(2);
    EXPECT_EQ(Movement.Velocity, FVector3(3.0f, 0.0f, 0.0f)) << "following the pose leaves the velocity it was sent";
    EXPECT_EQ(Physics.Character->Velocity, Movement.Velocity);
    EXPECT_TRUE(Movement.bIsCrouched);
    EXPECT_FLOAT_EQ(Physics.Character->HalfHeight, Movement.CrouchHalfHeight);

    const float CrouchedTop = Feet + 2.0f * (Movement.CrouchHalfHeight + Physics.Radius);
    const ECS::FEntity Ceiling = Registry->Create();
    Registry->Emplace<STransformComponent>(Ceiling).SetLocation(FVector3(0.0f, CrouchedTop + 0.3f, 0.0f));
    Registry->Emplace<SRigidBodyComponent>(Ceiling).BodyType = EBodyType::Static;
    Registry->Emplace<SBoxColliderComponent>(Ceiling).HalfExtent = FVector3(5.0f, 0.25f, 5.0f);
    Step(2);

    Movement.bWantsToCrouch = false;
    Step(2);
    EXPECT_FALSE(Movement.bIsCrouched) << "a mirrored character stands when the host did";
    EXPECT_FLOAT_EQ(Physics.Character->HalfHeight, Physics.HalfHeight);
}

// Whether a mirrored character stands, and on what, is found locally rather than sent, and its landings carry that ground.
TEST_F(PhysicsSceneLifecycle, AMirroredCharacterFindsItsOwnGroundAndLandsOnIt)
{
    const ECS::FEntity Floor = SpawnFloor();

    const ECS::FEntity Character = Registry->Create();
    Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 1.0f, 0.0f));
    Registry->Emplace<SCharacterPhysicsComponent>(Character);
    Registry->Emplace<SCharacterMovementComponent>(Character);

    ECS::TEventReader<SCharacterLandedEvent> Reader;
    TVector<SCharacterLandedEvent> Landings;
    auto Step = [&](int32 Steps)
    {
        for (int32 Index = 0; Index < Steps; ++Index)
        {
            Scene->Update(Dt);
            World->FlushCommands();
            for (const SCharacterLandedEvent& Event : ECS::ReadEvents(World->GetEvents(), Reader))
            {
                Landings.Add(Event);
            }
            World->GetEvents().Advance();
        }
    };

    Step(30);
    Landings.Reset();
    Scene->SetCharacterNetDrive(Character, Physics::ECharacterNetDrive::FollowTransform);

    SCharacterMovementComponent& Movement = Registry->Get<SCharacterMovementComponent>(Character);
    STransformComponent& Transform = Registry->Get<STransformComponent>(Character);
    const FVector3 Standing = Registry->Get<SCharacterPhysicsComponent>(Character).Character->Position;
    Step(1);
    EXPECT_TRUE(Movement.bGrounded);
    EXPECT_EQ(Movement.GroundEntity, Floor);
    EXPECT_GT(Movement.GroundNormal.y, 0.99f);
    EXPECT_TRUE(Landings.IsEmpty()) << "following a character already on the floor is no landing";

    Movement.JumpCount = 1;
    Movement.Velocity  = FVector3(0.0f, 4.0f, 0.0f);
    Step(1);
    EXPECT_FALSE(Movement.bGrounded) << "a jump the host has not landed is off the ground even with the floor in reach";
    EXPECT_EQ(Movement.GroundEntity, ECS::NullEntity);

    Movement.JumpCount = 0;
    Movement.Velocity  = FVector3(0.0f, -4.0f, 0.0f);
    Transform.SetLocation(Standing + FVector3(0.0f, 1.0f, 0.0f));
    Step(1);
    EXPECT_FALSE(Movement.bGrounded) << "a meter up nothing is underfoot";

    Movement.Velocity = FVector3(0.0f);
    Transform.SetLocation(Standing);
    Step(1);
    EXPECT_TRUE(Movement.bGrounded);
    EXPECT_EQ(Movement.GroundEntity, Floor);
    ASSERT_EQ(Landings.Num(), 1u);
    EXPECT_EQ(Landings[0].Entity, Character);
    EXPECT_EQ(Landings[0].GroundEntity, Floor) << "the landing names the ground the client found";
    EXPECT_GT(Landings[0].GroundNormal.y, 0.99f);
    EXPECT_NEAR(Landings[0].ImpactSpeed, 4.0f, 1e-3f) << "the speed it was falling at before touching down";

    Step(2);
    EXPECT_EQ(Landings.Num(), 1u) << "standing on raises nothing further";
}

// A runtime resize reaches the running character and its proxy shape without rebuilding it.
TEST_F(PhysicsSceneLifecycle, ResizingACharacterAppliesInPlace)
{
    const ECS::FEntity Character = Registry->Create();
    Registry->Emplace<STransformComponent>(Character).SetLocation(FVector3(0.0f, 2.0f, 0.0f));
    Registry->Emplace<SCharacterPhysicsComponent>(Character);
    Registry->Emplace<SCharacterMovementComponent>(Character);
    Scene->Update(Dt);

    const SCharacterPhysicsComponent& Physics = Registry->Get<SCharacterPhysicsComponent>(Character);
    ASSERT_TRUE(Physics.Character);
    const FPhysicsCharacterHandle* Before = Physics.Character.Handle.get();

    World->GetPhysics()->SetCapsuleSize(Character, 0.5f, 0.8f);
    Scene->Update(Dt);

    EXPECT_EQ(Physics.Character.Handle.get(), Before) << "the same character carries on, only resized";
    EXPECT_FLOAT_EQ(Physics.Character->Radius, 0.5f);
    EXPECT_FLOAT_EQ(Physics.Character->HalfHeight, 0.8f);

    // Above the old capsule's top but inside the new one, so only the resized proxy can stop this ray.
    const FVector3 Center = Physics.Character->Position + Physics.Character->TranslationOffset;
    SRayCastSettings Query;
    Query.Start = Center + FVector3(-3.0f, 1.1f, 0.0f);
    Query.End   = Center + FVector3(3.0f, 1.1f, 0.0f);
    const TOptional<SRayResult> Hit = Scene->CastRay(Query);
    ASSERT_TRUE(Hit.IsSet()) << "the proxy body other queries see is still the old size";
    EXPECT_EQ(Hit->Entity, (uint32)Character);
}

// Rebuilding a moving body for a new size keeps it moving rather than stopping it dead.
TEST_F(PhysicsSceneLifecycle, ARebuiltBodyKeepsItsVelocity)
{
    const ECS::FEntity Ball = Spawn();
    Scene->Update(Dt);
    Scene->SetLinearVelocity(Ball, FVector3(3.0f, 0.0f, 0.0f));
    Scene->Update(Dt);

    World->GetPhysics()->SetSphereRadius(Ball, 1.0f);
    Scene->Update(Dt);

    EXPECT_NEAR(Scene->GetLinearVelocity(Ball).x, 3.0f, 0.05f);
}

// A dense pile of small colliders surrounding the capsule pushes the mover's gathered plane count past its fixed cap.
TEST_F(PhysicsSceneLifecycle, CharacterSurroundedByManySmallCollidersWarnsOnceAboutDroppedPlanes)
{
    SpawnFloor();

    const ECS::FEntity Character = Registry->Create();
    SCharacterPhysicsComponent& Physics = Registry->Emplace<SCharacterPhysicsComponent>(Character);
    Registry->Emplace<SCharacterMovementComponent>(Character);
    const FVector3 Center(0.0f, Physics.Radius + Physics.HalfHeight, 0.0f);
    Registry->Emplace<STransformComponent>(Character).SetLocation(Center);

    // The character is not resting yet, so the very first step actually queries the world instead of taking the sleep shortcut.
    constexpr int32 Rings = 10;
    constexpr int32 PerRing = 8;
    for (int32 Ring = 0; Ring < Rings; ++Ring)
    {
        const float Y = Center.y - Physics.HalfHeight + 2.0f * Physics.HalfHeight * (float)Ring / (float)(Rings - 1);
        for (int32 Index = 0; Index < PerRing; ++Index)
        {
            const float Angle = Math::TwoPi<float>() * (float)Index / (float)PerRing;
            const ECS::FEntity Pebble = Registry->Create();
            Registry->Emplace<STransformComponent>(Pebble).SetLocation(FVector3(Center.x + Math::Cos(Angle) * 0.3f, Y, Center.z + Math::Sin(Angle) * 0.3f));
            Registry->Emplace<SRigidBodyComponent>(Pebble).BodyType = EBodyType::Static;
            Registry->Emplace<SSphereColliderComponent>(Pebble).Radius = 0.1f;
        }
    }

    Logging::Flush();
    Logging::ClearLogQueue();
    for (int32 Index = 0; Index < 3; ++Index)
    {
        Scene->Update(Dt);
        World->FlushCommands();
        World->GetEvents().Advance();
    }

    const FString EntityTag = Lumina::Format("entity {} gathered", Character.Value);
    EXPECT_EQ(CountLoggedMessages(ELogLevel::Warn, "collision planes in one mover step", EntityTag.View()), 1) << "the mover's plane cap warns once, naming the character entity";
}

namespace
{
    const FVector3 kFloorVertices[] = { FVector3(-5.0f, 0.0f, -5.0f), FVector3(5.0f, 0.0f, -5.0f), FVector3(5.0f, 0.0f, 5.0f), FVector3(-5.0f, 0.0f, 5.0f) };
    const uint32 kFloorIndices[] = { 0, 2, 1, 0, 3, 2 };

    Physics::FPhysicsBodyDesc FloorDesc()
    {
        Physics::FPhysicsBodyDesc Desc;
        Desc.TriangleVertices = kFloorVertices;
        Desc.TriangleIndices = kFloorIndices;
        return Desc;
    }

    SRayCastSettings DownRay()
    {
        SRayCastSettings Query;
        Query.Start = FVector3(1.0f, 3.0f, 1.0f);
        Query.End = FVector3(1.0f, -3.0f, 1.0f);
        return Query;
    }
}

TEST_F(PhysicsSceneLifecycle, ABodyBuiltFromRawTrianglesNeedsNoEntity)
{
    const SPhysicsBodyTarget Floor = Scene->CreateBody(FloorDesc());
    ASSERT_TRUE(Floor.IsSet());
    EXPECT_EQ(Scene->GetBodyCount(), 1u);

    TOptional<SRayResult> Hit = Scene->CastRay(DownRay());
    ASSERT_TRUE(Hit.IsSet());
    EXPECT_EQ(Hit->Entity, ECS::NullEntity.Value);
    EXPECT_EQ(Hit->Target.Slot, Floor.Slot);
    EXPECT_NEAR(Hit->Location.y, 0.0f, 1e-3f);

    Scene->SetBodyTransform(Floor, FVector3(0.0f, 1.0f, 0.0f), FQuat::Identity());
    Hit = Scene->CastRay(DownRay());
    ASSERT_TRUE(Hit.IsSet());
    EXPECT_NEAR(Hit->Location.y, 1.0f, 1e-3f);

    Scene->DestroyBody(Floor);
    Scene->Update(Dt);
    EXPECT_EQ(Scene->GetBodyCount(), 0u);
    EXPECT_FALSE(Scene->CastRay(DownRay()).IsSet());

    Scene->DestroyBody(Floor);
    EXPECT_EQ(Scene->GetBodyCount(), 0u);
}

TEST_F(PhysicsSceneLifecycle, ADynamicBodyWithNoEntityFallsOntoACreatedFloor)
{
    ASSERT_TRUE(Scene->CreateBody(FloorDesc()).IsSet());

    SMeshCollision Ball;
    SCollisionPrimitive& Sphere = Ball.Primitives.AddDefaultedGetRef();
    Sphere.Type = ECollisionPrimitiveType::Sphere;
    Sphere.Radius = 0.5f;

    Physics::FPhysicsBodyDesc Desc;
    Desc.Type = EBodyType::Dynamic;
    Desc.Position = FVector3(1.0f, 3.0f, 1.0f);
    Desc.Collision = &Ball;
    Desc.Mass = 4.0f;
    const SPhysicsBodyTarget Body = Scene->CreateBody(Desc);
    ASSERT_TRUE(Body.IsSet());

    for (int32 Step = 0; Step < 180; ++Step)
    {
        Scene->Update(Dt);
    }

    Physics::FPhysicsBodyState State;
    ASSERT_TRUE(Scene->TryGetTargetState(Body, State));
    EXPECT_NEAR(State.Position.y, 0.5f, 0.05f) << "it rests on the triangles";
    EXPECT_NEAR(State.Mass, 4.0f, 1e-3f);
}

TEST_F(PhysicsSceneLifecycle, DestroyBodyLeavesEntityBodiesAlone)
{
    const ECS::FEntity Entity = Spawn();
    Scene->Update(0.0);
    TOptional<SRayResult> Hit = Scene->CastRay(Ray());
    ASSERT_TRUE(Hit.IsSet());
    ASSERT_EQ(Hit->Entity, Entity.Value);

    Scene->DestroyBody(Hit->Target);
    Scene->SetBodyTransform(Hit->Target, FVector3(50.0f, 0.0f, 0.0f), FQuat::Identity());
    Scene->Update(Dt);
    EXPECT_EQ(Scene->GetBodyCount(), 1u);
    EXPECT_TRUE(Scene->CastRay(Ray()).IsSet());
}

TEST_F(PhysicsSceneLifecycle, ALoneColliderBuildsAStaticBodyThatHoldsStill)
{
    const ECS::FEntity Ledge = Registry->Create();
    Registry->Emplace<STransformComponent>(Ledge).SetLocation(FVector3(0.0f, 5.0f, 0.0f));
    Registry->Emplace<SBoxColliderComponent>(Ledge).HalfExtent = FVector3(2.0f, 0.25f, 2.0f);
    for (int32 Step = 0; Step < 30; ++Step)
    {
        Scene->Update(Dt);
    }
    EXPECT_EQ(Scene->GetBodyCount(), 1u);
    EXPECT_NEAR(Scene->GetBodyPosition(Ledge).y, 5.0f, 1e-4f) << "level geometry does not fall";
}

TEST_F(PhysicsSceneLifecycle, AStretchedCylinderKeepsTheRadiusOfItsMesh)
{
    const ECS::FEntity Column = Registry->Create();
    STransformComponent& Transform = Registry->Emplace<STransformComponent>(Column);
    Transform.SetScale(FVector3(0.9f, 5.0f, 0.9f));
    Registry->Emplace<SCylinderColliderComponent>(Column);
    ASSERT_TRUE(UpdateUntil(*Scene, [&] { return Scene->GetBodyStatus(Column) == Physics::EPhysicsBodyStatus::Ready; }));

    const auto Through = Scene->CastRay(Ray(0.0f));
    ASSERT_TRUE(Through.IsSet());
    EXPECT_NEAR(Through->Location.z, -0.45f, 0.05f);
    EXPECT_FALSE(Scene->CastRay(Ray(0.6f)).IsSet()) << "a ray beside the column passes, rather than hitting a radius taken from its height";
}

// Box3D works the mass out from the shapes again on every type change, which dropped the authored one.
TEST_F(PhysicsSceneLifecycle, ABodyMadeDynamicAgainKeepsItsAuthoredMass)
{
    const ECS::FEntity Entity = Spawn();
    SRigidBodyComponent& Body = Registry->Get<SRigidBodyComponent>(Entity);
    Body.Mass = 7.0f;
    Body.CenterOfMassOffset = FVector3(0.0f, 0.2f, 0.0f);
    Scene->Update(Dt);

    Physics::FPhysicsBodyState Before;
    ASSERT_TRUE(Scene->TryGetBodyState(Entity, Before));
    ASSERT_NEAR(Before.Mass, 7.0f, 1e-3f);

    Scene->ChangeBodyMotionType(Entity, EBodyType::Kinematic);
    Scene->Update(Dt);
    Scene->ChangeBodyMotionType(Entity, EBodyType::Dynamic);
    Scene->Update(Dt);

    Physics::FPhysicsBodyState After;
    ASSERT_TRUE(Scene->TryGetBodyState(Entity, After));
    EXPECT_NEAR(After.Mass, 7.0f, 1e-3f);
    EXPECT_NEAR(After.CenterOfMass.y, Before.CenterOfMass.y, 1e-3f);

    Scene->ChangeBodyMotionType(Entity, EBodyType::Dynamic);
    Scene->Update(Dt);
    ASSERT_TRUE(Scene->TryGetBodyState(Entity, After));
    EXPECT_NEAR(After.CenterOfMass.y, Before.CenterOfMass.y, 1e-3f) << "asking for the type it already has shifts nothing twice";
}

// The offset used to scale the inertia onto Mass even while bOverrideMass was off, so an offset body spun up almost for free.
TEST_F(PhysicsSceneLifecycle, ACenterOfMassOffsetAloneLeavesTheInertiaAlone)
{
    const ECS::FEntity Plain = Spawn(-5.0f);
    const ECS::FEntity Shifted = Spawn(5.0f);
    Registry->Get<SRigidBodyComponent>(Plain).bOverrideMass = false;
    SRigidBodyComponent& Offset = Registry->Get<SRigidBodyComponent>(Shifted);
    Offset.bOverrideMass = false;
    Offset.CenterOfMassOffset = FVector3(0.0f, 0.05f, 0.0f);
    Scene->Update(Dt);

    for (const ECS::FEntity Entity : { Plain, Shifted })
    {
        Scene->AddAngularImpulse(Entity, FVector3(0.0f, 1.0f, 0.0f));
    }
    Scene->Update(Dt);

    Physics::FPhysicsBodyState PlainState;
    Physics::FPhysicsBodyState ShiftedState;
    ASSERT_TRUE(Scene->TryGetBodyState(Plain, PlainState));
    ASSERT_TRUE(Scene->TryGetBodyState(Shifted, ShiftedState));
    ASSERT_GT(PlainState.AngularVelocity.y, 0.0f);
    EXPECT_NEAR(ShiftedState.AngularVelocity.y / PlainState.AngularVelocity.y, 1.0f, 1e-2f);
}
