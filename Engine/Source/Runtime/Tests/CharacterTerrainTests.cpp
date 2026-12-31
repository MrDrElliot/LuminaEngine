#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <initializer_list>

#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "World/World.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/TerrainCollisionSystem.h"
#include "WorldTestAccess.h"

#include <thread>
#include "Platform/Time/PlatformTime.h"
#include "World/Entity/TransformUtils.h"

using namespace Lumina;

namespace
{
    using FHeightFn = float (*)(float X, float Z);

    // A world with one terrain and the real character path, stepped the way an engine frame steps it.
    struct FTerrainWorld
    {
        CWorld* World = nullptr;
        TStrongObjectPtr<CWorld> WorldOwner;
        TStrongObjectPtr<CTerrainCollisionSystem> Collision;

        int32    Resolution = 0;
        float    TileWorldSize = 0.0f;
        float    MaxHeight = 0.0f;
        FVector3 Origin = FVector3(0.0f);
        TVector<float> Heights;

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        Physics::IPhysicsScene& Scene() const { return *World->GetPhysicsScene(); }
        SExclusiveContext Context() const { return SExclusiveContext(FWorldTestAccess::SystemContext(*World)); }

        FTerrainWorld()
        {
            RegisterPendingTypes();
            World = NewObjectUnowned<CWorld>(nullptr, FName("CharacterTerrainTestWorld"), FGuid::New(), OF_Transient);
            WorldOwner = World;
            ECS::FRegistry& R = Registry();
            R.Ctx().Emplace<CWorld*>(World);
            if (Physics::GetPhysicsContext() == nullptr)
            {
                Physics::Initialize();
            }
            World->EnsurePhysicsScene();
            Collision = NewObject<CTerrainCollisionSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Collision->SetOwningWorld(World);
            Collision->OnStartup(Context());
        }

        ~FTerrainWorld()
        {
            Collision->OnTeardown(Context());
            WorldOwner.Reset();
        }

        // Collision patches cook on workers, so the terrain is solid before anything stands on it.
        void SettleCollision()
        {
            PlatformTime::FStopwatch Waited;
            // A few frames first, since an edit waits for one unchanged frame before its patches start cooking.
            for (int32 Attempt = 0; Attempt < 3 || (Collision->HasPendingBuilds() && Waited.ElapsedSeconds() < 10.0); ++Attempt)
            {
                Frame(1.0 / 60.0);
                std::this_thread::yield();
            }
            EXPECT_FALSE(Collision->HasPendingBuilds()) << "terrain collision never finished cooking";
            Frame(1.0 / 60.0);
        }

        ECS::FEntity SpawnTerrain(int32 InResolution, float InTileWorldSize, float InMaxHeight, const FVector3& InOrigin, FHeightFn Height,
                                  const FQuat& Rotation = FQuat(1.0f, 0.0f, 0.0f, 0.0f))
        {
            Resolution = InResolution;
            TileWorldSize = InTileWorldSize;
            MaxHeight = InMaxHeight;
            Origin = InOrigin;

            ECS::FRegistry& R = Registry();
            const ECS::FEntity Entity = R.Create();
            STransformComponent& Transform = R.Emplace<STransformComponent>(Entity);
            Transform.SetLocation(Origin);
            Transform.SetRotation(Rotation);

            STerrainComponent Terrain;
            Terrain.Resolution = Resolution;
            Terrain.TileWorldSize = TileWorldSize;
            Terrain.MaxHeight = MaxHeight;
            TVector<float> Normalized(Resolution * Resolution);
            Heights.SetNum(Resolution * Resolution);
            const float Stride = TileWorldSize / float(Resolution - 1);
            for (int32 Z = 0; Z < Resolution; ++Z)
            {
                for (int32 X = 0; X < Resolution; ++X)
                {
                    const float H = Height(-TileWorldSize * 0.5f + X * Stride, -TileWorldSize * 0.5f + Z * Stride);
                    Normalized[Z * Resolution + X] = H / MaxHeight;
                    Heights[Z * Resolution + X] = H;
                }
            }
            Terrain.SetStore(FTerrainStore::CreateFromArrays(Resolution, Normalized, {}, 0));
            R.Emplace<STerrainComponent>(Entity, std::move(Terrain));
            R.Emplace<STerrainColliderComponent>(Entity);
            SettleCollision();
            return Entity;
        }

        // The surface the renderer draws, split corner to opposite corner the way TerrainTriangleCorners does.
        float RenderedHeight(float WorldX, float WorldZ, FVector3* OutNormal = nullptr) const
        {
            const float Stride = TileWorldSize / float(Resolution - 1);
            const float Fx = Math::Clamp((WorldX - Origin.x + TileWorldSize * 0.5f) / Stride, 0.0f, float(Resolution - 1) - 1e-4f);
            const float Fz = Math::Clamp((WorldZ - Origin.z + TileWorldSize * 0.5f) / Stride, 0.0f, float(Resolution - 1) - 1e-4f);
            const int32 X0 = (int32)Fx;
            const int32 Z0 = (int32)Fz;
            const float Tx = Fx - X0;
            const float Tz = Fz - Z0;
            const float H00 = Heights[Z0 * Resolution + X0];
            const float H10 = Heights[Z0 * Resolution + X0 + 1];
            const float H01 = Heights[(Z0 + 1) * Resolution + X0];
            const float H11 = Heights[(Z0 + 1) * Resolution + X0 + 1];

            float H, Gx, Gz;
            if (Tx >= Tz)
            {
                H  = H00 + Tx * (H10 - H00) + Tz * (H11 - H10);
                Gx = (H10 - H00) / Stride;
                Gz = (H11 - H10) / Stride;
            }
            else
            {
                H  = H00 + Tz * (H01 - H00) + Tx * (H11 - H01);
                Gx = (H11 - H01) / Stride;
                Gz = (H01 - H00) / Stride;
            }
            if (OutNormal != nullptr)
            {
                *OutNormal = Math::Normalize(FVector3(-Gx, 1.0f, -Gz));
            }
            return Origin.y + H;
        }

        ECS::FEntity SpawnCharacter(const FVector3& Location)
        {
            ECS::FRegistry& R = Registry();
            const ECS::FEntity Entity = R.Create();
            R.Emplace<STransformComponent>(Entity).SetLocation(Location);
            R.Emplace<SCharacterPhysicsComponent>(Entity);
            R.Emplace<SCharacterMovementComponent>(Entity);
            R.Emplace<SCharacterControllerComponent>(Entity);
            return Entity;
        }

        FVector3 Location(ECS::FEntity Entity) const
        {
            return ECS::Utils::ComputeWorldTransform(Registry(), Entity).GetLocation();
        }

        void Frame(double Dt)
        {
            ECS::Utils::PropagateTransforms(Registry());
            Collision->OnExclusiveUpdate(Context());
            Scene().Update(Dt);
            Scene().DispatchPendingEvents();
            ECS::Utils::PropagateTransforms(Registry());
            World->FlushCommands();
            World->GetEvents().Advance();
        }
    };

    constexpr double kDt = 1.0 / 60.0;

    struct FWalkResult
    {
        float Traveled = 0.0f;
        float WorstGap = 0.0f;
        float MeanGap = 0.0f;
        float GroundedFraction = 0.0f;
    };

    // Walks the character along Direction, measuring how far the capsule sits from the rendered surface under it.
    FWalkResult Walk(FTerrainWorld& W, ECS::FEntity Character, const FVector3& Direction, int32 Frames)
    {
        ECS::FRegistry& R = W.Registry();
        const SCharacterPhysicsComponent& Physics = R.Get<SCharacterPhysicsComponent>(Character);
        const float Radius = Physics.Radius;
        const float HalfHeight = Physics.HalfHeight;

        FWalkResult Out;
        const FVector3 Start = W.Location(Character);
        int32 Grounded = 0;
        double GapSum = 0.0;
        for (int32 Frame = 0; Frame < Frames; ++Frame)
        {
            R.Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(Direction);
            W.Frame(kDt);

            const FVector3 P = W.Location(Character);
            FVector3 Normal;
            const float Surface = W.RenderedHeight(P.x, P.z, &Normal);
            // A sphere resting on a plane has its center Radius along the normal, which is Radius / n.y straight up.
            const float Expected = Surface + HalfHeight + Radius / Math::Max(Normal.y, 0.2f);
            const float Gap = P.y - Expected;
            if (Frame > 30)
            {
                Out.WorstGap = Math::Max(Out.WorstGap, Math::Abs(Gap));
                GapSum += Math::Abs(Gap);
            }
            Grounded += R.Get<SCharacterMovementComponent>(Character).bGrounded ? 1 : 0;
        }
        const FVector3 End = W.Location(Character);
        Out.Traveled = Math::Length(FVector3(End.x - Start.x, 0.0f, End.z - Start.z));
        Out.MeanGap = (float)(GapSum / Math::Max(Frames - 31, 1));
        Out.GroundedFraction = float(Grounded) / float(Frames);
        return Out;
    }

    float Flat(float, float) { return 2.0f; }

    // Rolling hills that stay well inside a walkable slope.
    float Hills(float X, float Z) { return 6.0f + 3.0f * std::sin(X * 0.08f) * std::cos(Z * 0.07f) + 1.0f * std::sin(X * 0.21f + Z * 0.17f); }

    // Every quad twisted, so the two diagonal splits disagree by the full amplitude at each quad center.
    float Twisted(float X, float Z)
    {
        const int32 I = (int32)std::lround(X / 4.0f);
        const int32 J = (int32)std::lround(Z / 4.0f);
        return ((I + J) & 1) ? 1.5f : 0.0f;
    }

    void Report(const char* Name, const FWalkResult& R)
    {
        std::printf("[%s] traveled %.2f m, worst gap %.3f m, mean gap %.3f m, grounded %.0f%%\n",
            Name, R.Traveled, R.WorstGap, R.MeanGap, R.GroundedFraction * 100.0f);
    }
}

TEST(CharacterTerrain, WalksAcrossFlatTerrain)
{
    FTerrainWorld W;
    W.SpawnTerrain(65, 256.0f, 16.0f, FVector3(0.0f), &Flat);
    const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 5.0f, 0.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    const FWalkResult R = Walk(W, Character, FVector3(1.0f, 0.0f, 0.0f), 300);
    Report("flat", R);
    EXPECT_GT(R.Traveled, 5.0f * 5.0f * 0.85f) << "the character did not cover the distance its speed allows";
    EXPECT_LT(R.WorstGap, 0.08f) << "the capsule left the rendered surface";
    EXPECT_GT(R.GroundedFraction, 0.97f);
}

TEST(CharacterTerrain, WalksOverRollingHills)
{
    FTerrainWorld W;
    W.SpawnTerrain(129, 256.0f, 16.0f, FVector3(0.0f), &Hills);
    const ECS::FEntity Character = W.SpawnCharacter(FVector3(-40.0f, W.RenderedHeight(-40.0f, 3.0f) + 3.0f, 3.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    const FWalkResult R = Walk(W, Character, Math::Normalize(FVector3(1.0f, 0.0f, 0.35f)), 600);
    Report("hills", R);
    EXPECT_GT(R.Traveled, 5.0f * 10.0f * 0.85f);
    EXPECT_LT(R.WorstGap, 0.15f);
    EXPECT_GT(R.GroundedFraction, 0.95f);
}

TEST(CharacterTerrain, StandsOnTheRenderedSurfaceOfTwistedQuads)
{
    FTerrainWorld W;
    W.SpawnTerrain(33, 128.0f, 4.0f, FVector3(0.0f), &Twisted);
    const ECS::FEntity Character = W.SpawnCharacter(FVector3(-30.0f, 5.0f, 2.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    const FWalkResult R = Walk(W, Character, Math::Normalize(FVector3(1.0f, 0.0f, 0.2f)), 480);
    Report("twisted", R);
    EXPECT_LT(R.WorstGap, 0.2f) << "collision and the rendered terrain split their quads along different diagonals";
}

TEST(CharacterTerrain, OffsetTerrainCollidesWhereItIsDrawn)
{
    FTerrainWorld W;
    W.SpawnTerrain(65, 128.0f, 16.0f, FVector3(300.0f, -20.0f, -150.0f), &Hills);
    const ECS::FEntity Character = W.SpawnCharacter(FVector3(290.0f, W.RenderedHeight(290.0f, -140.0f) + 3.0f, -140.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    const FWalkResult R = Walk(W, Character, FVector3(0.0f, 0.0f, 1.0f), 300);
    Report("offset", R);
    EXPECT_GT(R.Traveled, 5.0f * 5.0f * 0.85f);
    EXPECT_LT(R.WorstGap, 0.15f);
}

TEST(CharacterTerrain, RotatedTerrainCollidesWhereItIsDrawn)
{
    // The renderer draws terrain axis aligned whatever the entity's rotation, so collision must too.
    FTerrainWorld W;
    W.SpawnTerrain(65, 128.0f, 16.0f, FVector3(0.0f), &Hills, FQuat(FVector3(0.0f, Math::Radians(30.0f), 0.0f)));
    const ECS::FEntity Character = W.SpawnCharacter(FVector3(10.0f, W.RenderedHeight(10.0f, 10.0f) + 3.0f, 10.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    const FWalkResult R = Walk(W, Character, FVector3(-1.0f, 0.0f, 0.0f), 240);
    Report("rotated", R);
    EXPECT_LT(R.WorstGap, 0.15f);
}

TEST(CharacterTerrain, StepsFromTerrainOntoAStaticBoxAndBack)
{
    FTerrainWorld W;
    W.SpawnTerrain(65, 128.0f, 16.0f, FVector3(0.0f), &Flat);

    // A slab whose top sits a step's height above the terrain, the kind of curb a level puts down.
    ECS::FRegistry& R = W.Registry();
    const ECS::FEntity Slab = R.Create();
    R.Emplace<STransformComponent>(Slab).SetLocation(FVector3(10.0f, 2.0f + 0.25f - 0.5f, 0.0f));
    R.Emplace<SBoxColliderComponent>(Slab).HalfExtent = FVector3(4.0f, 0.5f, 4.0f);

    const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 5.0f, 0.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    const SCharacterPhysicsComponent& Physics = R.Get<SCharacterPhysicsComponent>(Character);
    const float Rest = Physics.HalfHeight + Physics.Radius;

    for (int32 i = 0; i < 150; ++i)
    {
        R.Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(1.0f, 0.0f, 0.0f));
        W.Frame(kDt);
    }
    const FVector3 OnSlab = W.Location(Character);
    std::printf("[slab] at x %.2f y %.2f, slab top 2.25\n", OnSlab.x, OnSlab.y);
    EXPECT_GT(OnSlab.x, 7.0f) << "the character could not step from terrain onto the slab";
    EXPECT_NEAR(OnSlab.y, 2.25f + Rest, 0.1f);

    for (int32 i = 0; i < 200; ++i)
    {
        R.Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(1.0f, 0.0f, 0.0f));
        W.Frame(kDt);
    }
    const FVector3 Past = W.Location(Character);
    std::printf("[slab] past it at x %.2f y %.2f\n", Past.x, Past.y);
    EXPECT_GT(Past.x, 16.0f) << "the character did not walk off the slab back onto terrain";
    EXPECT_NEAR(Past.y, 2.0f + Rest, 0.1f);
    EXPECT_TRUE(R.Get<SCharacterMovementComponent>(Character).bGrounded);
}

TEST(CharacterTerrain, HalfAPushWalksAtHalfSpeedHoweverManyFramesAStepTakes)
{
    const auto Walked = [](float Push, int32 FramesPerStep)
    {
        FTerrainWorld W;
        W.SpawnTerrain(17, 64.0f, 16.0f, FVector3(0.0f), &Flat);
        const ECS::FEntity Character = W.SpawnCharacter(FVector3(-10.0f, 5.0f, 0.0f));
        for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }
        const float Start = W.Location(Character).x;
        for (int32 i = 0; i < 60 * FramesPerStep; ++i)
        {
            W.Registry().Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(Push, 0.0f, 0.0f));
            W.Frame(kDt / float(FramesPerStep));
        }
        return W.Location(Character).x - Start;
    };
    const float Whole = Walked(1.0f, 1);
    EXPECT_GT(Whole, 1.0f);
    EXPECT_NEAR(Walked(0.5f, 1), Whole * 0.5f, Whole * 0.05f);
    EXPECT_NEAR(Walked(0.5f, 4), Whole * 0.5f, Whole * 0.08f);
    EXPECT_NEAR(Walked(1.0f, 4), Whole, Whole * 0.08f);
}

TEST(CharacterTerrain, WalksOffTheTerrainEdgeAndFalls)
{
    FTerrainWorld W;
    W.SpawnTerrain(17, 32.0f, 16.0f, FVector3(0.0f), &Flat);
    const ECS::FEntity Character = W.SpawnCharacter(FVector3(10.0f, 5.0f, 0.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    for (int32 i = 0; i < 180; ++i)
    {
        W.Registry().Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(1.0f, 0.0f, 0.0f));
        W.Frame(kDt);
    }
    const FVector3 P = W.Location(Character);
    std::printf("[edge] at x %.2f y %.2f\n", P.x, P.y);
    EXPECT_GT(P.x, 16.5f) << "an invisible wall held the character at the terrain edge";
    EXPECT_LT(P.y, 0.0f) << "the character did not fall past the edge";
}

TEST(CharacterTerrain, StepsFromABoxFloorOntoAStaticBox)
{
    // The same curb on box ground, which separates a terrain-specific step failure from a general one.
    FTerrainWorld W;
    ECS::FRegistry& R = W.Registry();
    const ECS::FEntity Floor = R.Create();
    R.Emplace<STransformComponent>(Floor).SetLocation(FVector3(0.0f, 1.5f, 0.0f));
    R.Emplace<SBoxColliderComponent>(Floor).HalfExtent = FVector3(64.0f, 0.5f, 64.0f);

    const ECS::FEntity Slab = R.Create();
    R.Emplace<STransformComponent>(Slab).SetLocation(FVector3(10.0f, 2.0f + 0.25f - 0.5f, 0.0f));
    R.Emplace<SBoxColliderComponent>(Slab).HalfExtent = FVector3(4.0f, 0.5f, 4.0f);

    const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 5.0f, 0.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }
    for (int32 i = 0; i < 150; ++i)
    {
        R.Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(1.0f, 0.0f, 0.0f));
        W.Frame(kDt);
    }
    const FVector3 OnSlab = W.Location(Character);
    std::printf("[box slab] at x %.2f y %.2f\n", OnSlab.x, OnSlab.y);
    EXPECT_GT(OnSlab.x, 7.0f) << "the character could not step from box ground onto the slab";
}

namespace
{
    void SpawnWall(ECS::FRegistry& R, float FacingDegrees, float Distance)
    {
        const FQuat Turn = Math::AngleAxis(Math::Radians(FacingDegrees), FVector3(0.0f, 1.0f, 0.0f));
        const ECS::FEntity Wall = R.Create();
        STransformComponent& Transform = R.Emplace<STransformComponent>(Wall);
        Transform.SetLocation(Turn * FVector3(0.0f, 2.0f, Distance + 0.5f));
        Transform.SetRotation(Turn);
        R.Emplace<SBoxColliderComponent>(Wall).HalfExtent = FVector3(8.0f, 2.0f, 0.5f);
    }

    struct FPressed
    {
        float WorstChange = 0.0f;
        float MeanSpeed = 0.0f;
    };

    // Walks along +Z into walls that each face back at the given turn from it, then watches the velocity a step at a time.
    FPressed PressAgainst(std::initializer_list<float> Walls, int32 Settle)
    {
        FTerrainWorld W;
        ECS::FRegistry& R = W.Registry();
        const ECS::FEntity Floor = R.Create();
        R.Emplace<STransformComponent>(Floor).SetLocation(FVector3(0.0f, -0.5f, 0.0f));
        R.Emplace<SBoxColliderComponent>(Floor).HalfExtent = FVector3(64.0f, 0.5f, 64.0f);
        for (const float Facing : Walls)
        {
            SpawnWall(R, Facing, 1.0f);
        }

        const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 1.0f, 0.0f));
        auto Step = [&]
        {
            R.Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(0.0f, 0.0f, 1.0f));
            W.Frame(kDt);
            return Math::Flat(R.Get<SCharacterMovementComponent>(Character).Velocity);
        };
        for (int32 i = 0; i < 30; ++i) { W.Frame(kDt); }
        FVector3 Last(0.0f);
        for (int32 i = 0; i < Settle; ++i) { Last = Step(); }

        constexpr int32 kWatched = 60;
        FPressed Out;
        for (int32 i = 0; i < kWatched; ++i)
        {
            const FVector3 Now = Step();
            Out.WorstChange = Math::Max(Out.WorstChange, Math::Length(Now - Last));
            Out.MeanSpeed += Math::Length(Now) / float(kWatched);
            Last = Now;
        }
        return Out;
    }
}

TEST(CharacterTerrain, AWedgedCharacterReportsASteadyVelocity)
{
    const std::initializer_list<float> Corners[] = { { 0.0f }, { -45.0f, 45.0f }, { -30.0f, 60.0f }, { -20.0f, 55.0f }, { -60.0f, 60.0f }, { -25.0f, 25.0f } };
    for (const std::initializer_list<float>& Walls : Corners)
    {
        const FPressed Pressed = PressAgainst(Walls, 90);
        std::printf("[wedged] first wall at %.0f, worst change %.3f m/s, mean speed %.3f m/s\n", *Walls.begin(), Pressed.WorstChange, Pressed.MeanSpeed);
        EXPECT_LT(Pressed.WorstChange, 0.3f) << "velocity flickered against walls starting at " << *Walls.begin();
        EXPECT_LT(Pressed.MeanSpeed, 0.5f) << "a character going nowhere reported speed against walls starting at " << *Walls.begin();
    }
}

TEST(CharacterTerrain, ACharacterStillSlidesAlongASingleWall)
{
    const FPressed Sliding = PressAgainst({ 45.0f }, 45);
    std::printf("[slide] worst change %.3f m/s, mean speed %.3f m/s\n", Sliding.WorstChange, Sliding.MeanSpeed);
    EXPECT_GT(Sliding.MeanSpeed, SCharacterMovementComponent().MoveSpeed * 0.6f) << "the wall took the speed along it as well";
    EXPECT_LT(Sliding.WorstChange, 0.3f);
}

TEST(CharacterTerrain, PushesALightCrateAtASteadyPaceButNotAHeavyOne)
{
    for (const float Mass : { 10.0f, 600.0f })
    {
        FTerrainWorld W;
        ECS::FRegistry& R = W.Registry();
        const ECS::FEntity Floor = R.Create();
        R.Emplace<STransformComponent>(Floor).SetLocation(FVector3(0.0f, -0.5f, 0.0f));
        R.Emplace<SBoxColliderComponent>(Floor).HalfExtent = FVector3(64.0f, 0.5f, 64.0f);

        const ECS::FEntity Crate = R.Create();
        R.Emplace<STransformComponent>(Crate).SetLocation(FVector3(2.0f, 0.5f, 0.0f));
        R.Emplace<SBoxColliderComponent>(Crate).HalfExtent = FVector3(0.5f, 0.5f, 0.5f);
        SRigidBodyComponent& Body = R.Get<SRigidBodyComponent>(Crate);
        Body.BodyType = EBodyType::Dynamic;
        Body.bOverrideMass = true;
        Body.Mass = Mass;

        const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 1.0f, 0.0f));
        for (int32 i = 0; i < 30; ++i) { W.Frame(kDt); }
        float WorstChange = 0.0f;
        FVector3 Last(0.0f);
        for (int32 i = 0; i < 180; ++i)
        {
            R.Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(1.0f, 0.0f, 0.0f));
            W.Frame(kDt);
            const FVector3 Now = Math::Flat(R.Get<SCharacterMovementComponent>(Character).Velocity);
            WorstChange = i > 60 ? Math::Max(WorstChange, Math::Length(Now - Last)) : 0.0f;
            Last = Now;
        }
        const float Moved = W.Location(Crate).x - 2.0f;
        std::printf("[push] mass %.0f moved %.2f m, worst change %.3f m/s\n", Mass, Moved, WorstChange);
        EXPECT_LT(WorstChange, 0.5f) << "velocity flickered while pushing " << Mass << " kg";
        if (Mass < 100.0f)
        {
            EXPECT_GT(Moved, 6.0f) << "a light crate held the character back";
        }
        else
        {
            EXPECT_LT(Moved, 0.1f) << "a heavy crate gave way";
        }
    }
}

TEST(CharacterTerrain, AParentedCharacterStartsAtItsWorldPose)
{
    FTerrainWorld W;
    ECS::FRegistry& R = W.Registry();
    const ECS::FEntity Floor = R.Create();
    R.Emplace<STransformComponent>(Floor).SetLocation(FVector3(0.0f, 1.5f, 0.0f));
    R.Emplace<SBoxColliderComponent>(Floor).HalfExtent = FVector3(64.0f, 0.5f, 64.0f);

    const ECS::FEntity Parent = R.Create();
    R.Emplace<STransformComponent>(Parent).SetLocation(FVector3(20.0f, 0.0f, 0.0f));
    const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 5.0f, 0.0f));
    R.AttachChild(Character, Parent);

    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }
    const FVector3 Landed = W.Location(Character);
    EXPECT_LT(Landed.y, 4.0f) << "the character never simulated, so the check below proves nothing";
    EXPECT_NEAR(Landed.x, 20.0f, 0.5f) << "the proxy started at the local offset instead of the world pose";
}

TEST(CharacterTerrain, CollisionFollowsAHeightmapEdit)
{
    FTerrainWorld W;
    const ECS::FEntity TerrainEntity = W.SpawnTerrain(65, 128.0f, 16.0f, FVector3(0.0f), &Flat);
    const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 5.0f, 0.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    // Raise the whole tile by a meter, the way a sculpt stroke rewrites samples and bumps the version.
    STerrainComponent& Terrain = W.Registry().Get<STerrainComponent>(TerrainEntity);
    const FIntVector2 Full(Terrain.Resolution);
    TVector<float> Raised(Full.x * Full.y);
    Terrain.GetStore()->ReadHeights(0, FIntVector2(0), Full, Raised.GetData());
    for (int32 i = 0; i < Raised.Num(); ++i)
    {
        Raised[i] += 1.0f / Terrain.MaxHeight;
        W.Heights[i] += 1.0f;
    }
    Terrain.EnsureStore()->WriteHeights(FIntVector2(0), Full, Raised.GetData());
    Terrain.MarkHeightDirty(FIntVector2(0, 0), FIntVector2(Terrain.Resolution - 1, Terrain.Resolution - 1));
    W.SettleCollision();
    for (int32 i = 0; i < 90; ++i) { W.Frame(kDt); }

    const SCharacterPhysicsComponent& Physics = W.Registry().Get<SCharacterPhysicsComponent>(Character);
    const FVector3 P = W.Location(Character);
    std::printf("[edit] character y %.2f, surface %.2f\n", P.y, W.RenderedHeight(P.x, P.z));
    EXPECT_NEAR(P.y, W.RenderedHeight(P.x, P.z) + Physics.HalfHeight + Physics.Radius, 0.1f) << "collision kept the heightmap from before the edit";
}

TEST(CharacterTerrain, MovedTerrainKeepsItsCollisionUnderTheDrawnSurface)
{
    FTerrainWorld W;
    const ECS::FEntity TerrainEntity = W.SpawnTerrain(65, 128.0f, 16.0f, FVector3(0.0f), &Hills);
    for (int32 i = 0; i < 10; ++i) { W.Frame(kDt); }

    // The editor moving the terrain entity, which used to put the body at the entity origin and lose the half-tile shift.
    W.Origin = FVector3(20.0f, 3.0f, -10.0f);
    W.Registry().Get<STransformComponent>(TerrainEntity).SetLocation(W.Origin);
    W.SettleCollision();

    const ECS::FEntity Character = W.SpawnCharacter(FVector3(30.0f, W.RenderedHeight(30.0f, 0.0f) + 3.0f, 0.0f));
    for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }

    const FWalkResult R = Walk(W, Character, FVector3(0.0f, 0.0f, 1.0f), 240);
    Report("moved", R);
    EXPECT_LT(R.WorstGap, 0.15f);
}

namespace
{
    ECS::FEntity SpawnDynamicSphere(ECS::FRegistry& R, const FVector3& Location, float Radius, float Mass)
    {
        const ECS::FEntity Entity = R.Create();
        R.Emplace<STransformComponent>(Entity).SetLocation(Location);
        R.Emplace<SSphereColliderComponent>(Entity).Radius = Radius;
        SRigidBodyComponent& Body = R.Get<SRigidBodyComponent>(Entity);
        Body.BodyType = EBodyType::Dynamic;
        Body.bOverrideMass = true;
        Body.Mass = Mass;
        return Entity;
    }
}

TEST(CharacterTerrain, WadesThroughLightBodiesAndShovesThemAside)
{
    FTerrainWorld W;
    ECS::FRegistry& R = W.Registry();
    const ECS::FEntity Floor = R.Create();
    R.Emplace<STransformComponent>(Floor).SetLocation(FVector3(0.0f, -0.5f, 0.0f));
    R.Emplace<SBoxColliderComponent>(Floor).HalfExtent = FVector3(64.0f, 0.5f, 64.0f);

    constexpr float BallRadius = 0.15f;
    TVector<ECS::FEntity> Balls;
    TVector<FVector3> Starts;
    for (int32 X = 0; X < 4; ++X)
    {
        for (int32 Y = 0; Y < 3; ++Y)
        {
            for (int32 Z = -3; Z <= 3; ++Z)
            {
                const FVector3 At(3.0f + X * 0.31f, BallRadius + Y * 0.31f, Z * 0.31f);
                Balls.Add(SpawnDynamicSphere(R, At, BallRadius, 0.1f));
                Starts.Add(At);
            }
        }
    }

    const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 1.0f, 0.0f));
    R.Get<SCharacterPhysicsComponent>(Character).WadeThroughMass = 1.0f;
    for (int32 i = 0; i < 30; ++i) { W.Frame(kDt); }
    for (int32 i = 0; i < 180; ++i)
    {
        R.Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(1.0f, 0.0f, 0.0f));
        W.Frame(kDt);
    }

    const FVector3 End = W.Location(Character);
    float MostMoved = 0.0f;
    for (int32 i = 0; i < Balls.Num(); ++i)
    {
        MostMoved = Math::Max(MostMoved, Math::Length(W.Location(Balls[i]) - Starts[i]));
    }
    std::printf("[wade] character at x %.2f y %.2f, a ball moved %.2f m\n", End.x, End.y, MostMoved);
    EXPECT_GT(End.x, 6.0f) << "the light balls stopped the character";
    EXPECT_LT(End.y, 1.2f) << "the character climbed onto the balls instead of wading through them";
    EXPECT_GT(MostMoved, 0.3f) << "the capsule passed through the balls without shoving them";
}

TEST(CharacterTerrain, AWadingCharacterIsStillBlockedByHeavyBodies)
{
    FTerrainWorld W;
    ECS::FRegistry& R = W.Registry();
    const ECS::FEntity Floor = R.Create();
    R.Emplace<STransformComponent>(Floor).SetLocation(FVector3(0.0f, -0.5f, 0.0f));
    R.Emplace<SBoxColliderComponent>(Floor).HalfExtent = FVector3(64.0f, 0.5f, 64.0f);

    const ECS::FEntity Crate = R.Create();
    R.Emplace<STransformComponent>(Crate).SetLocation(FVector3(3.0f, 1.0f, 0.0f));
    R.Emplace<SBoxColliderComponent>(Crate).HalfExtent = FVector3(0.5f, 1.0f, 2.0f);
    SRigidBodyComponent& CrateBody = R.Get<SRigidBodyComponent>(Crate);
    CrateBody.BodyType = EBodyType::Dynamic;
    CrateBody.bOverrideMass = true;
    CrateBody.Mass = 2000.0f;

    const ECS::FEntity Character = W.SpawnCharacter(FVector3(0.0f, 1.0f, 0.0f));
    R.Get<SCharacterPhysicsComponent>(Character).WadeThroughMass = 1.0f;
    for (int32 i = 0; i < 30; ++i) { W.Frame(kDt); }
    for (int32 i = 0; i < 180; ++i)
    {
        R.Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(FVector3(1.0f, 0.0f, 0.0f));
        W.Frame(kDt);
    }

    const float CharacterX = W.Location(Character).x;
    const float CrateX = W.Location(Crate).x;
    std::printf("[wade heavy] character at x %.2f, crate at x %.2f\n", CharacterX, CrateX);
    EXPECT_LT(CharacterX, CrateX - 0.5f) << "the character walked through a body heavier than its wade mass";
}

namespace
{
    constexpr float kReuse = 0.25f;

    ECS::FEntity SpawnReusingCharacter(FTerrainWorld& W, const FVector3& Location)
    {
        const ECS::FEntity Character = W.SpawnCharacter(Location);
        W.Registry().Patch<SCharacterPhysicsComponent>(Character, [](SCharacterPhysicsComponent& Physics) { Physics.GroundReuseDistance = kReuse; });
        for (int32 i = 0; i < 60; ++i) { W.Frame(kDt); }
        return Character;
    }

    ECS::FEntity SpawnBox(FTerrainWorld& W, const FVector3& Location, const FVector3& HalfExtent)
    {
        ECS::FRegistry& R = W.Registry();
        const ECS::FEntity Box = R.Create();
        R.Emplace<STransformComponent>(Box).SetLocation(Location);
        R.Emplace<SBoxColliderComponent>(Box).HalfExtent = HalfExtent;
        return Box;
    }

    FVector3 WalkFor(FTerrainWorld& W, ECS::FEntity Character, const FVector3& Direction, int32 Frames)
    {
        for (int32 i = 0; i < Frames; ++i)
        {
            W.Registry().Get<SCharacterControllerComponent>(Character).AddWorldMovementInput(Direction);
            W.Frame(kDt);
        }
        return W.Location(Character);
    }

    float RestHeight(FTerrainWorld& W, ECS::FEntity Character)
    {
        const SCharacterPhysicsComponent& Physics = W.Registry().Get<SCharacterPhysicsComponent>(Character);
        return Physics.HalfHeight + Physics.Radius;
    }
}

TEST(CharacterGroundReuse, WalksFlatGroundAndHillsLikeAnExactCharacter)
{
    for (const bool bHills : { false, true })
    {
        FTerrainWorld W;
        W.SpawnTerrain(129, 256.0f, 16.0f, FVector3(0.0f), bHills ? &Hills : &Flat);
        const ECS::FEntity Character = SpawnReusingCharacter(W, FVector3(-40.0f, W.RenderedHeight(-40.0f, 3.0f) + 2.0f, 3.0f));
        const FWalkResult R = Walk(W, Character, Math::Normalize(FVector3(1.0f, 0.0f, 0.35f)), 600);
        Report(bHills ? "reuse hills" : "reuse flat", R);
        EXPECT_GT(R.Traveled, 5.0f * 10.0f * 0.85f);
        EXPECT_LT(R.WorstGap, 0.15f);
        EXPECT_GT(R.GroundedFraction, 0.95f);
    }
}

TEST(CharacterGroundReuse, StopsAtAWallAndClimbsACurb)
{
    FTerrainWorld W;
    W.SpawnTerrain(65, 128.0f, 16.0f, FVector3(0.0f), &Flat);
    SpawnBox(W, FVector3(6.0f, 1.75f, 0.0f), FVector3(3.0f, 0.5f, 4.0f));
    SpawnBox(W, FVector3(12.0f, 4.0f, 0.0f), FVector3(0.1f, 3.0f, 4.0f));
    const ECS::FEntity Character = SpawnReusingCharacter(W, FVector3(0.0f, 4.0f, 0.0f));
    const float Rest = RestHeight(W, Character);
    const float Radius = W.Registry().Get<SCharacterPhysicsComponent>(Character).Radius;

    EXPECT_NEAR(WalkFor(W, Character, FVector3(1.0f, 0.0f, 0.0f), 72).y, 2.25f + Rest, 0.1f) << "it did not climb the curb";
    const FVector3 AtWall = WalkFor(W, Character, FVector3(1.0f, 0.0f, 0.0f), 200);
    EXPECT_NEAR(AtWall.x, 11.9f - Radius, 0.08f) << "it did not stop at the wall";
    EXPECT_NEAR(AtWall.y, 2.0f + Rest, 0.1f);
}

TEST(CharacterGroundReuse, FallsOffALedgeAndThroughAFloorThatWasTakenAway)
{
    FTerrainWorld W;
    const ECS::FEntity Floor = SpawnBox(W, FVector3(0.0f), FVector3(5.0f, 0.5f, 5.0f));
    const ECS::FEntity Walker = SpawnReusingCharacter(W, FVector3(2.0f, 2.0f, 2.0f));
    const ECS::FEntity Stander = SpawnReusingCharacter(W, FVector3(-3.0f, 2.0f, -3.0f));
    EXPECT_LT(WalkFor(W, Walker, FVector3(1.0f, 0.0f, 0.0f), 150).y, -1.0f) << "it walked on past the ledge";
    EXPECT_NEAR(W.Location(Stander).y, 0.5f + RestHeight(W, Stander), 0.1f);

    W.Registry().Destroy(Floor);
    EXPECT_LT(WalkFor(W, Stander, FVector3(0.0f, 0.0f, 1.0f), 90).y, -1.0f) << "it stood on a floor that is gone";
}

TEST(CharacterGroundReuse, ATeleportUpwardLandsOnTheFloorItWasPutAbove)
{
    FTerrainWorld W;
    W.SpawnTerrain(65, 128.0f, 16.0f, FVector3(0.0f), &Flat);
    SpawnBox(W, FVector3(0.0f, 6.0f, 0.0f), FVector3(4.0f, 0.25f, 4.0f));
    const ECS::FEntity Character = SpawnReusingCharacter(W, FVector3(0.0f, 3.5f, 0.0f));
    const float Rest = RestHeight(W, Character);
    ASSERT_NEAR(W.Location(Character).y, 2.0f + Rest, 0.1f);

    SCharacterMovementComponent& Movement = W.Registry().Get<SCharacterMovementComponent>(Character);
    Movement.PendingTeleportLocation = FVector3(0.0f, 6.4f + Rest, 0.0f);
    Movement.bPendingTeleport = true;
    EXPECT_NEAR(WalkFor(W, Character, FVector3(0.2f, 0.0f, 0.0f), 60).y, 6.25f + Rest, 0.1f);
}

TEST(CharacterGroundReuse, StillStopsForAnotherCharacterAndIsFoundByQueries)
{
    FTerrainWorld W;
    W.SpawnTerrain(65, 128.0f, 16.0f, FVector3(0.0f), &Flat);
    const ECS::FEntity Standing = SpawnReusingCharacter(W, FVector3(4.0f, 4.0f, 0.0f));
    const ECS::FEntity Walking = SpawnReusingCharacter(W, FVector3(0.0f, 4.0f, 0.0f));
    WalkFor(W, Walking, FVector3(1.0f, 0.0f, 0.0f), 40);

    const FVector3 A = W.Location(Standing);
    const FVector3 B = W.Location(Walking);
    const float Radius = W.Registry().Get<SCharacterPhysicsComponent>(Standing).Radius;
    EXPECT_GT(Math::Length(FVector3(A.x - B.x, 0.0f, A.z - B.z)), 2.0f * Radius - 0.08f) << "the two overlap";

    SRayCastSettings Ray;
    Ray.Start = A + FVector3(0.0f, 0.0f, 3.0f);
    Ray.End = A;
    Ray.LayerMask = W.Registry().Get<SCharacterPhysicsComponent>(Standing).CollisionProfile.Layer;
    const TOptional<SRayResult> Hit = W.Scene().CastRay(Ray);
    ASSERT_TRUE(Hit.IsSet());
    EXPECT_EQ(Hit->Entity, Standing.Value) << "a query for the character's layer no longer finds it";
}

namespace
{
    constexpr uint32 kReelIn  = 1;
    constexpr uint32 kReelOut = 2;
    constexpr uint32 kLetGo   = 4;

    // A character over open ground, tied to a point overhead.
    struct FTetheredWorld : FTerrainWorld
    {
        ECS::FEntity Character = ECS::NullEntity;

        FTetheredWorld(const FVector3& Start, const FVector3& Anchor, float Length)
        {
            SpawnTerrain(17, 64.0f, 16.0f, FVector3(0.0f), &Flat);
            Character = SpawnCharacter(Start);
            SCharacterMovementComponent& Movement = Registry().Get<SCharacterMovementComponent>(Character);
            Movement.TetherAnchor         = Anchor;
            Movement.TetherLength         = Length;
            Movement.TetherInButtons      = kReelIn;
            Movement.TetherOutButtons     = kReelOut;
            Movement.TetherReleaseButtons = kLetGo;
        }

        void Hold(uint32 Buttons, int32 Frames)
        {
            for (int32 Index = 0; Index < Frames; ++Index)
            {
                Registry().Get<SCharacterControllerComponent>(Character).Buttons = Buttons;
                Frame(kDt);
            }
        }

        float Rope() const { return Registry().Get<SCharacterMovementComponent>(Character).TetherLength; }
    };
}

TEST(CharacterTether, HangsAtTheEndOfTheRopeAndFallsOnceLetGo)
{
    FTetheredWorld W(FVector3(0.0f, 15.0f, 0.0f), FVector3(0.0f, 20.0f, 0.0f), 6.0f);
    W.Hold(0, 240);
    EXPECT_NEAR(W.Location(W.Character).y, 14.0f, 0.1f);

    W.Hold(kLetGo, 1);
    W.Hold(0, 180);
    EXPECT_LT(W.Location(W.Character).y, 4.0f);
    EXPECT_EQ(W.Rope(), 0.0f);
}

TEST(CharacterTether, HoldsABodyWithItsOriginAtTheFeetByItsMiddleAndNeverFlingsIt)
{
    constexpr float kMiddle = 0.9f;
    const FVector3 Anchor(6.0f, 12.0f, 0.0f);
    FTetheredWorld W(FVector3(0.0f, 1.0f, 0.0f), Anchor, 0.0f);
    W.Registry().Patch<SCharacterPhysicsComponent>(W.Character, [](SCharacterPhysicsComponent& Body) { Body.TranslationOffset = FVector3(0.0f, kMiddle, 0.0f); });
    W.Hold(0, 60);
    const FVector3 Stood = W.Location(W.Character);
    SCharacterMovementComponent& Movement = W.Registry().Get<SCharacterMovementComponent>(W.Character);

    Movement.TetherLength = Math::Distance(Stood + FVector3(0.0f, kMiddle, 0.0f), Anchor) + 0.05f;
    W.Hold(0, 60);
    EXPECT_NEAR(Math::Distance(W.Location(W.Character), Stood), 0.0f, 0.05f) << "a slack rope moved whoever it was tied to";

    W.Registry().Get<SCharacterMovementComponent>(W.Character).TetherLength -= 2.0f;
    float Fastest = 0.0f;
    for (int32 Index = 0; Index < 30; ++Index)
    {
        W.Hold(0, 1);
        Fastest = Math::Max(Fastest, Math::Length(W.Registry().Get<SCharacterMovementComponent>(W.Character).Velocity));
    }
    EXPECT_LT(Fastest, 6.0f) << "a rope tied too short yanked its climber off the ground";
}

TEST(CharacterTether, ClimbsOffTheGroundAndLowersAgain)
{
    const FVector3 Anchor(0.0f, 14.0f, 0.0f);
    FTetheredWorld W(FVector3(0.0f, 4.0f, 0.0f), Anchor, 12.0f);
    W.Hold(0, 60);
    const float Standing = W.Location(W.Character).y;

    W.Hold(kReelIn, 180);
    const float Climbed = W.Location(W.Character).y;
    EXPECT_GT(Climbed, Standing + 5.0f);

    W.Hold(kReelOut, 60);
    W.Hold(0, 30);
    const FVector3 Hung = W.Location(W.Character);
    EXPECT_LT(Hung.y, Climbed - 1.5f);
    EXPECT_NEAR(Math::Distance(Hung, Anchor), W.Rope(), 0.05f);
}

TEST(CharacterTether, SwingsAcrossWithoutGainingHeightOrStretchingTheRope)
{
    const FVector3 Anchor(0.0f, 24.0f, 0.0f);
    constexpr float kRope = 8.0f;
    const FVector3 Start = Anchor + Math::Normalize(FVector3(1.0f, -1.0f, 0.0f)) * kRope;
    FTetheredWorld W(Start, Anchor, kRope);
    float Highest = 0.0f;
    float Farthest = 0.0f;
    float Across = 0.0f;
    for (int32 Index = 0; Index < 300; ++Index)
    {
        W.Hold(0, 1);
        const FVector3 At = W.Location(W.Character);
        Highest  = Math::Max(Highest, At.y);
        Farthest = Math::Max(Farthest, Math::Distance(At, Anchor));
        Across   = Math::Min(Across, At.x);
    }
    EXPECT_LT(Across, -4.0f) << "it never swung through to the other side";
    EXPECT_LT(Highest, Start.y + 0.1f);
    EXPECT_LT(Farthest, kRope + 0.1f);
}

namespace
{
    // A character on a box floor who may climb what stands in front of it along +Z.
    struct FVaultWorld : FTerrainWorld
    {
        static constexpr float kMiddle = 0.9f;
        ECS::FEntity Character = ECS::NullEntity;

        FVaultWorld()
        {
            Block(FVector3(0.0f, -0.5f, 0.0f), FVector3(64.0f, 0.5f, 64.0f));
            Character = SpawnCharacter(FVector3(0.0f, 0.1f, 0.0f));
            Registry().Patch<SCharacterPhysicsComponent>(Character, [](SCharacterPhysicsComponent& Body) { Body.TranslationOffset = FVector3(0.0f, kMiddle, 0.0f); });
            Registry().Get<SCharacterMovementComponent>(Character).VaultHeight = 2.0f;
        }

        void Block(const FVector3& Center, const FVector3& Half)
        {
            const ECS::FEntity Entity = Registry().Create();
            Registry().Emplace<STransformComponent>(Entity).SetLocation(Center);
            Registry().Emplace<SBoxColliderComponent>(Entity).HalfExtent = Half;
        }

        // Settles, jumps once at whatever is ahead and waits for it to end, giving how high the feet went.
        float JumpAhead()
        {
            for (int32 Index = 0; Index < 30; ++Index) { Frame(kDt); }
            Registry().Get<SCharacterControllerComponent>(Character).Jump();
            float Highest = 0.0f;
            for (int32 Index = 0; Index < 180; ++Index)
            {
                Frame(kDt);
                Highest = Math::Max(Highest, Location(Character).y);
            }
            return Highest;
        }
    };
}

TEST(CharacterVault, GoesOverAFenceAndLandsBehindIt)
{
    FVaultWorld W;
    W.Block(FVector3(0.0f, 0.6f, 0.8f), FVector3(4.0f, 0.6f, 0.05f));
    const float Highest = W.JumpAhead();
    const FVector3 At = W.Location(W.Character);
    EXPECT_GT(At.z, 0.85f + 0.3f);
    EXPECT_LT(At.z, 2.2f);
    EXPECT_NEAR(At.y, 0.0f, 0.06f);
    EXPECT_NEAR(Highest, 1.2f, 0.1f) << "it cleared the fence by more than climbing over takes";
}

TEST(CharacterVault, ClimbsThroughAWindowUnderALowCeiling)
{
    FVaultWorld W;
    W.Block(FVector3(0.0f, 0.425f, 0.8f), FVector3(4.0f, 0.425f, 0.15f));
    W.Block(FVector3(0.0f, 3.15f, 0.8f), FVector3(4.0f, 0.9f, 0.15f));
    W.Block(FVector3(0.0f, 2.7f, 4.0f), FVector3(4.0f, 0.1f, 3.05f));
    W.JumpAhead();
    const FVector3 At = W.Location(W.Character);
    EXPECT_GT(At.z, 0.95f + 0.3f);
    EXPECT_NEAR(At.y, 0.0f, 0.06f);
}

TEST(CharacterVault, StandsOnACrateTooThickToCross)
{
    FVaultWorld W;
    W.Block(FVector3(0.0f, 0.6f, 2.1f), FVector3(2.0f, 0.6f, 1.5f));
    W.JumpAhead();
    const FVector3 At = W.Location(W.Character);
    EXPECT_NEAR(At.y, 1.2f, 0.06f);
    EXPECT_GT(At.z, 0.6f);
}

TEST(CharacterVault, StillJumpsWhereThereIsNothingToClimb)
{
    FVaultWorld Wall;
    Wall.Block(FVector3(0.0f, 3.0f, 0.8f), FVector3(4.0f, 3.0f, 0.1f));
    Wall.JumpAhead();
    EXPECT_LT(Wall.Location(Wall.Character).z, 0.5f);

    FVaultWorld Open;
    EXPECT_GT(Open.JumpAhead(), 1.0f);
}

TEST(CharacterVault, StaysWhereTheFarSideIsTooDeepToDrop)
{
    FVaultWorld W;
    W.Registry().Get<SCharacterMovementComponent>(W.Character).VaultDrop = -0.2f;
    W.Block(FVector3(0.0f, 0.6f, 0.8f), FVector3(4.0f, 0.6f, 0.05f));
    W.JumpAhead();
    EXPECT_LT(W.Location(W.Character).z, 0.8f);
}
