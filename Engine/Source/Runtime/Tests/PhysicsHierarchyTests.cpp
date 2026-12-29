#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Physics/Physics.h"
#include "Assets/AssetTypes/PhysicsMaterial/PhysicsMaterial.h"
#include "Physics/PhysicsScene.h"
#include "Platform/Time/PlatformTime.h"
#include "World/World.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/TransformUtils.h"
#include "World/Subsystems/PhysicsSubsystem.h"

using namespace Lumina;

namespace
{
    // A bare world with a physics scene, for bodies that sit under a parent.
    struct FPhysicsHierarchyWorld
    {
        CWorld* World = nullptr;

        // Released before the harness stops the task system, which the world's physics scene still runs on.
        TStrongObjectPtr<CWorld> WorldOwner;

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        Physics::IPhysicsScene& Scene() const { return *World->GetPhysicsScene(); }

        FPhysicsHierarchyWorld()
        {
            RegisterPendingTypes();
            World = NewObjectUnowned<CWorld>(nullptr, FName("PhysicsHierarchyTestWorld"), FGuid::New(), OF_Transient);
            WorldOwner = World;
            ECS::FRegistry& R = Registry();
            R.Ctx().Emplace<CWorld*>(World);

            // The engine starts physics at boot, and the test harness does not.
            if (Physics::GetPhysicsContext() == nullptr)
            {
                Physics::Initialize();
            }
            World->EnsurePhysicsScene();
        }

        ~FPhysicsHierarchyWorld()
        {
            WorldOwner.Reset();
        }

        ECS::FEntity Spawn(const FVector3& Location, ECS::FEntity Parent = ECS::NullEntity)
        {
            ECS::FRegistry& R = Registry();
            const ECS::FEntity Entity = R.Create();
            R.Emplace<STransformComponent>(Entity).SetLocation(Location);
            if (!Parent.IsNull())
            {
                ECS::Utils::ReparentEntity(R, Entity, Parent, false);
            }
            return Entity;
        }

        void AddBox(ECS::FEntity Entity, EBodyType Type)
        {
            Registry().Emplace<SRigidBodyComponent>(Entity).BodyType = Type;
            Registry().Emplace<SBoxColliderComponent>(Entity);
        }

        void Step(int32 Frames = 1)
        {
            for (int32 i = 0; i < Frames; ++i)
            {
                ECS::Utils::PropagateTransforms(Registry());
                Scene().Update(1.0 / 60.0);
                Scene().DispatchPendingEvents();
                ECS::Utils::PropagateTransforms(Registry());
            }
        }

        bool HitsAt(ECS::FEntity Entity, float X)
        {
            return Scene().CastRayAgainst(Entity, FVector3(X, 5.0f, 0.0f), FVector3(X, -5.0f, 0.0f)).IsSet();
        }
    };
}

// A child's body sits where the child is in the world, not at its offset from the parent.
TEST(PhysicsHierarchy, AChildColliderIsPlacedByItsWorldTransform)
{
    FPhysicsHierarchyWorld W;
    const ECS::FEntity Parent = W.Spawn(FVector3(10.0f, 0.0f, 0.0f));
    const ECS::FEntity Child  = W.Spawn(FVector3(2.0f, 0.0f, 0.0f), Parent);
    W.AddBox(Child, EBodyType::Static);
    W.Step();

    EXPECT_TRUE(W.HitsAt(Child, 12.0f));
    EXPECT_FALSE(W.HitsAt(Child, 2.0f)) << "the parent-relative offset is not a world position";
}

// Moving a body-less parent carries the child's body with it.
TEST(PhysicsHierarchy, AChildColliderFollowsItsParent)
{
    FPhysicsHierarchyWorld W;
    const ECS::FEntity Parent = W.Spawn(FVector3(10.0f, 0.0f, 0.0f));
    const ECS::FEntity Child  = W.Spawn(FVector3(2.0f, 0.0f, 0.0f), Parent);
    W.AddBox(Child, EBodyType::Static);
    W.Step();

    W.Registry().Get<STransformComponent>(Parent).SetLocation(FVector3(20.0f, 0.0f, 0.0f));
    W.Step();

    EXPECT_TRUE(W.HitsAt(Child, 22.0f));
    EXPECT_FALSE(W.HitsAt(Child, 12.0f));
}

// A simulated child is written back relative to its parent, so its world pose is the body's.
TEST(PhysicsHierarchy, ASimulatedChildWritesBackItsLocalPose)
{
    FPhysicsHierarchyWorld W;
    const ECS::FEntity Parent = W.Spawn(FVector3(0.0f, 10.0f, 0.0f));
    const ECS::FEntity Child  = W.Spawn(FVector3(3.0f, 0.0f, 0.0f), Parent);
    W.AddBox(Child, EBodyType::Dynamic);
    W.Step(30);

    const FVector3 World = ECS::Utils::ComputeWorldTransform(W.Registry(), Child).GetLocation();
    EXPECT_NEAR(World.x, 3.0f, 1e-3f);
    EXPECT_LT(World.y, 10.0f) << "it falls from where it started";
    EXPECT_GT(World.y, 0.0f) << "not the world pose added onto the parent a second time";

    EXPECT_TRUE(W.Scene().CastRayAgainst(Child, FVector3(3.0f, World.y + 2.0f, 0.0f), FVector3(3.0f, World.y - 2.0f, 0.0f)).IsSet())
        << "the entity and its body agree";
}

TEST(PhysicsSubsystem, ABodyIsPushedAndReadThroughItsTarget)
{
    FPhysicsHierarchyWorld W;
    CPhysicsSubsystem& Physics = *W.World->GetPhysics();
    const ECS::FEntity Entity = W.Spawn(FVector3(0.0f, 5.0f, 0.0f));
    W.AddBox(Entity, EBodyType::Dynamic);
    SRigidBodyComponent& Body = W.Registry().Get<SRigidBodyComponent>(Entity);
    Body.bUseGravity = false;
    Body.bOverrideMass = true;
    Body.Mass = 4.0f;

    EXPECT_FALSE(Physics.HasBody(Entity)) << "a fresh spawn has no body before the next step";
    W.Step(2);
    ASSERT_TRUE(Physics.HasBody(Entity));

    const TOptional<SRayResult> Hit = W.Scene().CastRayAgainst(Entity, FVector3(0.0f, 10.0f, 0.0f), FVector3(0.0f, 0.0f, 0.0f));
    ASSERT_TRUE(Hit.IsSet());
    const SPhysicsBodyTarget Target = Hit->Target;

    FVector3 Position;
    FQuat Rotation;
    ASSERT_TRUE(Physics.GetBodyTransform(Target, Position, Rotation));
    EXPECT_NEAR(Position.y, 5.0f, 1e-3f);
    EXPECT_NEAR(Physics.GetBodyMass(Target), 4.0f, 1e-3f);

    Physics.AddForceToBody(Target, FVector3(4000.0f, 0.0f, 0.0f), Position);
    Physics.SetBodyAngularVelocity(Target, FVector3(0.0f, 2.0f, 0.0f));
    W.Step(3);
    EXPECT_GT(Physics.GetBodyLinearVelocity(Target).x, 0.0f);
    EXPECT_GT(Physics.GetBodyAngularVelocity(Target).y, 1.0f);

    EXPECT_FALSE(Physics.GetBodyTransform(SPhysicsBodyTarget(), Position, Rotation));
    EXPECT_EQ(Position, FVector3(0.0f)) << "a missing body leaves defined values behind";
    EXPECT_EQ(Physics.GetBodyMass(SPhysicsBodyTarget()), 0.0f);
}

TEST(PhysicsSubsystem, SetBodyTypeHoldsABodyAndLetsItFallAgain)
{
    FPhysicsHierarchyWorld W;
    CPhysicsSubsystem& Physics = *W.World->GetPhysics();
    const ECS::FEntity Entity = W.Spawn(FVector3(0.0f, 5.0f, 0.0f));
    W.AddBox(Entity, EBodyType::Dynamic);
    W.Step(2);

    const auto Height = [&] { return ECS::Utils::ComputeWorldTransform(W.Registry(), Entity).GetLocation().y; };
    Physics.SetBodyType(Entity, EBodyType::Kinematic);
    W.Step(2);
    const float Held = Height();
    W.Step(30);
    EXPECT_NEAR(Height(), Held, 1e-3f) << "a kinematic body ignores gravity";

    Physics.SetBodyType(Entity, static_cast<EBodyType>(7));
    EXPECT_EQ(W.Registry().Get<SRigidBodyComponent>(Entity).BodyType, EBodyType::Kinematic) << "a value outside the enum is ignored";

    Physics.SetBodyType(Entity, EBodyType::Dynamic);
    W.Step(30);
    EXPECT_LT(Height(), Held - 0.1f);

    Physics.SetBodyType(ECS::NullEntity, EBodyType::Static);
    EXPECT_FALSE(Physics.HasBody(ECS::NullEntity));
}

TEST(PhysicsSubsystem, GetCapsuleSizeFollowsACrouchingCharacter)
{
    FPhysicsHierarchyWorld W;
    CPhysicsSubsystem& Physics = *W.World->GetPhysics();
    const ECS::FEntity Entity = W.Spawn(FVector3(0.0f));
    float Radius = 9.0f;
    float HalfHeight = 9.0f;
    EXPECT_FALSE(Physics.GetCapsuleSize(Entity, Radius, HalfHeight));
    EXPECT_EQ(Radius, 0.0f);
    EXPECT_EQ(HalfHeight, 0.0f);

    SCharacterPhysicsComponent& Character = W.Registry().Emplace<SCharacterPhysicsComponent>(Entity);
    Character.Radius = 0.4f;
    Character.HalfHeight = 0.9f;
    ASSERT_TRUE(Physics.GetCapsuleSize(Entity, Radius, HalfHeight));
    EXPECT_FLOAT_EQ(Radius, 0.4f);
    EXPECT_FLOAT_EQ(HalfHeight, 0.9f);

    SCharacterMovementComponent& Movement = W.Registry().Emplace<SCharacterMovementComponent>(Entity);
    Movement.CrouchHalfHeight = 0.3f;
    Movement.bIsCrouched = true;
    ASSERT_TRUE(Physics.GetCapsuleSize(Entity, Radius, HalfHeight));
    EXPECT_FLOAT_EQ(HalfHeight, 0.3f);
}

TEST(PhysicsSubsystem, ARayHitNamesTheSurfaceItLandedOn)
{
    FPhysicsHierarchyWorld W;
    const TStrongObjectPtr<CPhysicsMaterial> Planks = NewObject<CPhysicsMaterial>();
    Planks->Surface = FName("Wood_12");
    Planks->FrictionCombine = EPhysicsMaterialCombineMode::Max;

    const ECS::FEntity Floor = W.Spawn(FVector3(0.0f));
    W.AddBox(Floor, EBodyType::Static);
    W.Registry().Get<SBoxColliderComponent>(Floor).PhysicsMaterial = Planks.Get();
    const ECS::FEntity Plain = W.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    W.AddBox(Plain, EBodyType::Static);
    W.Step(2);

    const auto SurfaceAt = [&](float X)
    {
        return W.World->GetPhysics()->Raycast(FVector3(X, 5.0f, 0.0f), FVector3(X, -5.0f, 0.0f), ECS::NullEntity);
    };
    ASSERT_TRUE(SurfaceAt(0.0f).bHit);
    EXPECT_EQ(SurfaceAt(0.0f).Surface, FName("Wood_12"));
    ASSERT_TRUE(SurfaceAt(5.0f).bHit);
    EXPECT_TRUE(SurfaceAt(5.0f).Surface.IsNone()) << "a collider without a material has no surface";
    EXPECT_TRUE(SurfaceAt(20.0f).Surface.IsNone());

    // Foliage and terrain build their bodies through this path, which has no collider component.
    const FVector3 Corners[] = { FVector3(9.0f, 0.0f, -1.0f), FVector3(9.0f, 0.0f, 1.0f), FVector3(11.0f, 0.0f, 0.0f) };
    const uint32 Indices[] = { 0, 1, 2 };
    Physics::FPhysicsBodyDesc Desc;
    Desc.Type = EBodyType::Static;
    Desc.TriangleVertices = Corners;
    Desc.TriangleIndices = Indices;
    Desc.Material = Planks.Get();
    ASSERT_TRUE(W.Scene().CreateBody(Desc).IsSet());
    W.Step();
    ASSERT_TRUE(SurfaceAt(9.7f).bHit);
    EXPECT_EQ(SurfaceAt(9.7f).Surface, FName("Wood_12"));
}

TEST(PhysicsSubsystem, ARayHitNamesTheTriangleItLandedOn)
{
    FPhysicsHierarchyWorld W;
    const ECS::FEntity Ground = W.Spawn(FVector3(0.0f));
    constexpr int32 kPatches = 6;
    TVector<FVector3> Positions;
    TVector<uint32> Indices;
    TVector<uint8> Kinds;
    for (int32 Patch = 0; Patch < kPatches; ++Patch)
    {
        const float X = static_cast<float>(Patch) * 2.0f;
        const uint32 First = static_cast<uint32>(Positions.Num());
        for (const FVector3& Corner : { FVector3(X, 0.0f, -1.0f), FVector3(X, 0.0f, 1.0f), FVector3(X + 2.0f, 0.0f, 1.0f), FVector3(X + 2.0f, 0.0f, -1.0f) })
        {
            Positions.Add(Corner);
        }
        for (uint32 Index : { 0u, 1u, 2u, 0u, 2u, 3u })
        {
            Indices.Add(First + Index);
        }
        Kinds.Add(static_cast<uint8>(Patch % 3));
        Kinds.Add(static_cast<uint8>(Patch % 3));
    }
    const FName Names[] = { FName("Wood"), FName("Metal"), FName() };
    SDynamicMeshColliderComponent& Collider = W.Registry().Emplace<SDynamicMeshColliderComponent>(Ground);
    Collider.Commit(Move(Positions), Move(Indices), Move(Kinds), { Names[0], Names[1], Names[2] });
    PlatformTime::FStopwatch Watch;
    while (!W.Registry().Get<SDynamicMeshColliderComponent>(Ground).Shape && Watch.ElapsedMilliseconds() < 10000.0)
    {
        W.Step();
    }
    W.Step(2);

    for (int32 Patch = 0; Patch < kPatches; ++Patch)
    {
        const float X = static_cast<float>(Patch) * 2.0f + 1.0f;
        const FVector3 From(X, 5.0f, 0.2f);
        const FVector3 To(X, -5.0f, 0.2f);
        SRayCastSettings Line;
        Line.Start = From;
        Line.End = To;
        const TOptional<SRayResult> Closest = W.Scene().CastRay(Line);
        ASSERT_TRUE(Closest.IsSet());
        EXPECT_EQ(Closest->Surface, Names[Patch % 3]) << "patch " << Patch;
        Line.AddIgnoredEntity(ECS::NullEntity);
        const TOptional<SRayResult> Filtered = W.Scene().CastRay(Line);
        ASSERT_TRUE(Filtered.IsSet());
        EXPECT_EQ(Filtered->Surface, Names[Patch % 3]) << "a ray that ignores someone, patch " << Patch;
        const TOptional<SRayResult> Against = W.Scene().CastRayAgainst(Ground, From, To);
        ASSERT_TRUE(Against.IsSet());
        EXPECT_EQ(Against->Surface, Names[Patch % 3]) << "a ray at one body, patch " << Patch;
    }

    const ECS::FEntity Plain = W.Spawn(FVector3(0.0f, 0.0f, 20.0f));
    W.AddBox(Plain, EBodyType::Static);
    W.Step(2);
    SRayCastSettings Down;
    Down.Start = FVector3(0.0f, 5.0f, 20.0f);
    Down.End = FVector3(0.0f, -5.0f, 20.0f);
    const TOptional<SRayResult> Later = W.Scene().CastRay(Down);
    ASSERT_TRUE(Later.IsSet());
    EXPECT_TRUE(Later->Surface.IsNone()) << "a body built after a mesh does not take on its surfaces";
}

// Effects like cloth collide with a rough copy of what is around them.
TEST(PhysicsNearbyShapes, SolidShapesComeBackAsRoundedBoxes)
{
    FPhysicsHierarchyWorld W;
    const ECS::FEntity Ball = W.Spawn(FVector3(1.0f, 0.0f, 0.0f));
    W.Registry().Emplace<SRigidBodyComponent>(Ball).BodyType = EBodyType::Static;
    W.Registry().Emplace<SSphereColliderComponent>(Ball).Radius = 0.25f;
    const ECS::FEntity Post = W.Spawn(FVector3(-1.0f, 0.0f, 0.0f));
    W.Registry().Emplace<SRigidBodyComponent>(Post).BodyType = EBodyType::Static;
    SCapsuleColliderComponent& Capsule = W.Registry().Emplace<SCapsuleColliderComponent>(Post);
    Capsule.Radius     = 0.2f;
    Capsule.HalfHeight = 0.6f;
    const ECS::FEntity Crate = W.Spawn(FVector3(0.0f, 0.0f, 2.0f));
    W.Registry().Get<STransformComponent>(Crate).SetRotation(Math::AngleAxis(0.5f, FVector3(0.0f, 1.0f, 0.0f)));
    W.Registry().Emplace<SRigidBodyComponent>(Crate).BodyType = EBodyType::Static;
    W.Registry().Emplace<SBoxColliderComponent>(Crate).HalfExtent = FVector3(0.5f, 0.1f, 0.3f);
    const ECS::FEntity Zone = W.Spawn(FVector3(0.0f));
    W.Registry().Emplace<SRigidBodyComponent>(Zone).BodyType = EBodyType::Static;
    W.Registry().Emplace<SBoxColliderComponent>(Zone).bIsTrigger = true;
    const ECS::FEntity Far = W.Spawn(FVector3(20.0f, 0.0f, 0.0f));
    W.AddBox(Far, EBodyType::Static);
    W.Step(2);

    const SAABB Around(FVector3(-3.0f), FVector3(3.0f));
    const auto Gather = [&](TSpan<const ECS::FEntity> Ignore, TSpan<Physics::FRoundedBox> Out)
    {
        bool bSurface = true;
        const int32 Count = W.Scene().GatherNearbyShapes(Around, AllCollisionProfiles, Ignore, Out, bSurface);
        EXPECT_FALSE(bSurface);
        return Count;
    };

    Physics::FRoundedBox Found[8];
    ASSERT_EQ(Gather({}, Found), 3);
    for (const Physics::FRoundedBox& Shape : TSpan<const Physics::FRoundedBox>(Found, 3))
    {
        if (Shape.Center.x > 0.5f)
        {
            EXPECT_NEAR(Shape.Radius, 0.25f, 1.0e-4f);
            EXPECT_EQ(Shape.HalfExtent, FVector3(0.0f));
        }
        else if (Shape.Center.x < -0.5f)
        {
            EXPECT_NEAR(Shape.Radius, 0.2f, 1.0e-4f);
            EXPECT_NEAR(Math::Length(Shape.HalfExtent), 0.6f, 1.0e-3f);
            EXPECT_NEAR(Math::Abs((Shape.Rotation * FVector3(0.0f, 1.0f, 0.0f)).y), 1.0f, 1.0e-3f);
        }
        else
        {
            // Whichever way around its axes came out, the box covers the crate and no more.
            EXPECT_NEAR(Shape.HalfExtent.x * Shape.HalfExtent.y * Shape.HalfExtent.z, 0.5f * 0.1f * 0.3f, 1.0e-3f);
            const FVector3 Corner = Math::AngleAxis(0.5f, FVector3(0.0f, 1.0f, 0.0f)) * FVector3(0.5f, 0.1f, 0.3f);
            const FVector3 Local  = Math::Abs(Math::Inverse(Shape.Rotation) * Corner);
            EXPECT_NEAR(Math::Length(Local - Shape.HalfExtent), 0.0f, 1.0e-3f);
        }
    }

    EXPECT_EQ(Gather({ &Ball, 1 }, Found), 2);
    EXPECT_EQ(Gather({}, TSpan<Physics::FRoundedBox>(Found, 1)), 1);
}
