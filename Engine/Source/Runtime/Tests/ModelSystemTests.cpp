#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>

#include "Containers/Algorithm.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Modeling/ModelingLibrary.h"
#include "World/World.h"
#include "World/Entity/Components/ModelComponent.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Systems/ModelSystem.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace Lumina
{
    // Reaches CModelSystem's queuing pass and its result, with no Rebuild and so no need for a renderer.
    struct FModelSystemTestAccess
    {
        static void GatherDirty(CModelSystem& System) { System.GatherDirty(); }
        static const TVector<ECS::FEntity>& DirtyScratch(const CModelSystem& System) { return System.DirtyScratch; }
        static const TVector<ECS::FEntity>& ColliderScratch(const CModelSystem& System) { return System.ColliderScratch; }
    };
}

namespace
{
    struct FModelTestWorld
    {
        CWorld*                  World  = nullptr;
        TStrongObjectPtr<CWorld> WorldOwner;
        CModelSystem*         System = nullptr;

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }

        FModelTestWorld()
        {
            RegisterPendingTypes();
            World = NewObjectUnowned<CWorld>(nullptr, FName("ModelSystemTestWorld"), FGuid::New(), OF_Transient);
            WorldOwner = World;
            Registry().Ctx().Emplace<CWorld*>(World);

            System = NewObjectUnowned<CModelSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            System->SetOwningWorld(World);
            System->ConfigureSystem();
        }

        ~FModelTestWorld()
        {
            WorldOwner.Reset();
        }

        ECS::FEntity SpawnShape()
        {
            const ECS::FEntity Entity = Registry().Create();
            Registry().Emplace<SModelComponent>(Entity);
            Registry().Emplace<SDynamicMeshComponent>(Entity);
            return Entity;
        }

        void AddCollider(ECS::FEntity Entity)
        {
            Registry().Emplace<SDynamicMeshColliderComponent>(Entity);
        }

        // Stands in for a prior frame's Rebuild with no renderer, built with no collider at build time.
        void SettleAsBuiltWithoutCollider(ECS::FEntity Entity)
        {
            SModelComponent& Model = Registry().Get<SModelComponent>(Entity);
            Model.bBuilt = true;
            Model.BuiltHash = Model.ComputeBuildHash();
            Model.BuiltMaterialsKey = Model.ComputeMaterialsKey();
        }

        void GatherDirty()
        {
            FModelSystemTestAccess::GatherDirty(*System);
        }

        const TVector<ECS::FEntity>& DirtyScratch() const
        {
            return FModelSystemTestAccess::DirtyScratch(*System);
        }

        const TVector<ECS::FEntity>& ColliderScratch() const
        {
            return FModelSystemTestAccess::ColliderScratch(*System);
        }
    };
}

TEST(Modeling, ExtrudeAndInsetReturnTheFacesTheyMoved)
{
    FModelTestWorld Test;
    const ECS::FEntity Shape = Test.SpawnShape();
    const int32 FaceCount = Modeling::GetFaceCount(Test.World, Shape);
    ASSERT_GT(FaceCount, 0);

    EXPECT_EQ(Modeling::ExtrudeFaces(Test.World, Shape, { 0 }, 1.0f).Num(), 1);
    EXPECT_GT(Modeling::GetFaceCount(Test.World, Shape), FaceCount) << "the walls of the extrusion are new faces";
    EXPECT_EQ(Modeling::InsetFaces(Test.World, Shape, { 0 }, 0.1f).Num(), 1);

    EXPECT_TRUE(Modeling::ExtrudeFaces(Test.World, Shape, { 100000 }, 1.0f).IsEmpty());
    EXPECT_TRUE(Modeling::InsetFaces(Test.World, Test.Registry().Create(), { 0 }, 0.1f).IsEmpty());
}

TEST(ModelSystem, UnbuiltShapeIsQueued)
{
    FModelTestWorld W;
    const ECS::FEntity Entity = W.SpawnShape();

    W.GatherDirty();

    EXPECT_EQ(W.DirtyScratch().Num(), 1);
    EXPECT_TRUE(W.DirtyScratch().Contains(Entity));
}

TEST(ModelSystem, ColliderAddedAfterTheBuildQueuesOnlyItsCollision)
{
    FModelTestWorld W;
    const ECS::FEntity Entity = W.SpawnShape();
    W.GatherDirty();
    W.SettleAsBuiltWithoutCollider(Entity);

    W.AddCollider(Entity);
    W.GatherDirty();

    EXPECT_TRUE(W.DirtyScratch().IsEmpty()) << "a late collider must not rebuild the mesh";
    EXPECT_EQ(W.ColliderScratch().Num(), 1);
    EXPECT_TRUE(W.ColliderScratch().Contains(Entity));
}

TEST(ModelSystem, ColliderAlreadyCommittedIsNotQueued)
{
    FModelTestWorld W;
    const ECS::FEntity Entity = W.SpawnShape();
    W.GatherDirty();
    W.SettleAsBuiltWithoutCollider(Entity);

    W.AddCollider(Entity);
    W.Registry().Get<SDynamicMeshColliderComponent>(Entity).Commit({ FVector3(0.0f) }, {});
    W.GatherDirty();

    EXPECT_TRUE(W.ColliderScratch().IsEmpty()) << "a caller that built with the collider in place already committed it";
}

TEST(ModelSystem, ShapeChangedAndColliderAddedInTheSamePassStillQueuesOnce)
{
    FModelTestWorld W;
    const ECS::FEntity Entity = W.SpawnShape();
    W.GatherDirty();
    W.SettleAsBuiltWithoutCollider(Entity);

    // The resize marks it via ChangedModels, the new collider marks it via NewColliders, same pass.
    W.Registry().Get<SModelComponent>(Entity).Primitive.Size.y += 1.0f;
    W.AddCollider(Entity);
    W.GatherDirty();

    EXPECT_EQ(W.DirtyScratch().Num(), 1) << "a shape touched by both paths in the same pass must still be queued only once";
    EXPECT_TRUE(W.DirtyScratch().Contains(Entity));
    EXPECT_TRUE(W.ColliderScratch().IsEmpty()) << "the rebuild commits the collider itself";
}

TEST(ModelSystem, SettledShapeIsNeverRequeued)
{
    FModelTestWorld W;
    const ECS::FEntity Settled = W.SpawnShape();
    W.GatherDirty();
    W.SettleAsBuiltWithoutCollider(Settled);

    for (int32 Index = 0; Index < 8; ++Index)
    {
        W.SpawnShape();
    }
    W.GatherDirty();

    // The settled shape gets neither a resize nor a collider this pass, so it must not reappear.
    EXPECT_FALSE(W.DirtyScratch().Contains(Settled));
}

namespace
{
    // Settles Count shapes with no collider, the starting point every scan-cost case below shares.
    TVector<ECS::FEntity> SettleShapes(FModelTestWorld& W, int32 Count)
    {
        TVector<ECS::FEntity> Entities;
        for (int32 Index = 0; Index < Count; ++Index)
        {
            Entities.Add(W.SpawnShape());
        }
        W.GatherDirty();
        for (const ECS::FEntity Entity : Entities)
        {
            W.SettleAsBuiltWithoutCollider(Entity);
        }
        return Entities;
    }

    // Count freshly dirtied shapes plus Count settled shapes newly given a collider, each a membership test.
    double TimeMixedPass(int32 Count)
    {
        FModelTestWorld W;
        const TVector<ECS::FEntity> Settled = SettleShapes(W, Count);
        for (const ECS::FEntity Entity : Settled)
        {
            W.AddCollider(Entity);
        }
        for (int32 Index = 0; Index < Count; ++Index)
        {
            W.SpawnShape();
        }

        const auto T0 = std::chrono::high_resolution_clock::now();
        W.GatherDirty();
        const auto T1 = std::chrono::high_resolution_clock::now();

        EXPECT_EQ(W.DirtyScratch().Num(), Count);
        EXPECT_EQ(W.ColliderScratch().Num(), Count);
        return std::chrono::duration<double, std::milli>(T1 - T0).count();
    }

    double MedianOf(int32 Count, int32 Repeats)
    {
        TVector<double> Samples;
        for (int32 Run = 0; Run < Repeats; ++Run)
        {
            Samples.Add(TimeMixedPass(Count));
        }
        Algo::Sort(Samples.begin(), Samples.end());
        return Samples[Samples.Num() / 2];
    }
}

// A quadratic Contains scan turns a 10x bigger pass into roughly 100x, not the 10x a flat scan costs.
TEST(ModelSystem, NewColliderScanStaysFlatAsDirtyScratchGrows)
{
    constexpr int32 kSmall = 2000;
    constexpr int32 kLarge = 20000;

    const double SmallMs = MedianOf(kSmall, 5);
    const double LargeMs = MedianOf(kLarge, 3);
    std::printf("[bench] ModelSystem dirty pass, %d entities %.3f ms, %d entities %.3f ms\n",
        kSmall * 2, SmallMs, kLarge * 2, LargeMs);

    const double Ratio = LargeMs / Math::Max(SmallMs, 0.001);
    EXPECT_LT(Ratio, 40.0) << "a 10x bigger pass costing anywhere near 100x longer points at a reintroduced scan";
}
