#include <gtest/gtest.h>

#include <thread>

#include "Containers/Span.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/FoliageComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Scene/RenderScene/MeshResolveCache.h"

using namespace Lumina;

namespace MeshResolveDirtyTestsInternal
{
    // One renderer frame around the resolve passes, which here only take what was queued.
    TVector<ECS::FEntity> TakeDirty(ECS::FRegistry& Registry, FMeshResolveQueue& Queue, EMeshResolveSource Source)
    {
        Queue.CollectChanges(Registry);
        Queue.BeginFrame();
        TVector<ECS::FEntity> Out;
        Queue.TakeDirty(Source, Out);
        Queue.EndFrame();
        return Out;
    }

    // A fresh queue starts with a sweep pending, which every test here clears so it sees only its own edits.
    FMeshResolveQueue& MakeSettledQueue(ECS::FRegistry& Registry)
    {
        FMeshResolveQueue& Queue = FMeshResolveQueue::Ensure(Registry);
        Queue.CollectChanges(Registry);
        Queue.BeginFrame();
        for (uint32 Source = 0; Source < (uint32)EMeshResolveSource::Num; ++Source)
        {
            (void)Queue.ConsumeFullSweep((EMeshResolveSource)Source);
            TVector<ECS::FEntity> Discard;
            Queue.TakeDirty((EMeshResolveSource)Source, Discard);
        }
        Queue.EndFrame();
        return Queue;
    }
}

using namespace MeshResolveDirtyTestsInternal;

TEST(MeshResolveDirty, AnEditReachesTheQueueThroughItsChangeTick)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SStaticMeshComponent>(Entity);
    TVector<ECS::FEntity> Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);
    ASSERT_EQ(Dirty.Num(), 1) << "an added component is new to the renderer";
    EXPECT_EQ(Dirty[0], Entity);

    Registry.Get<SStaticMeshComponent>(Entity).bCastShadow = false;
    Registry.Get<SStaticMeshComponent>(Entity).bReceiveDecals = false;
    Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);
    ASSERT_EQ(Dirty.Num(), 1) << "mutable access is the change, once per frame however often it happens";
    EXPECT_EQ(Dirty[0], Entity);

    EXPECT_TRUE(TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh).IsEmpty());
}

TEST(MeshResolveDirty, ReadsAndCopiesQueueNothing)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SStaticMeshComponent>(Entity);
    (void)TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);

    EXPECT_TRUE(Registry.Get<ECS::Read<SStaticMeshComponent>>(Entity).bCastShadow);
    SStaticMeshComponent Copy = Registry.Get<ECS::Read<SStaticMeshComponent>>(Entity);
    Copy.MarkRenderStateDirty();
    EXPECT_EQ(Copy.CachedEntryState, MESH_RESOLVE_STATE_STALE);
    EXPECT_TRUE(TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh).IsEmpty()) << "a copy belongs to no entity, and a read is no edit";
}

TEST(MeshResolveDirty, SwapAndPopRelocationKeepsTheMovedComponentsTicks)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    ECS::FEntity Entities[3];
    for (ECS::FEntity& Entity : Entities)
    {
        Entity = Registry.Create();
        Registry.Emplace<SStaticMeshComponent>(Entity);
    }
    (void)TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);

    Registry.Remove<SStaticMeshComponent>(Entities[0]);
    Registry.Get<SStaticMeshComponent>(Entities[2]).SetStaticMesh(nullptr);

    const TVector<ECS::FEntity> Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);
    ASSERT_EQ(Dirty.Num(), 1);
    EXPECT_EQ(Dirty[0], Entities[2]);
}

TEST(MeshResolveDirty, ReplacingAComponentQueuesIt)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SSkeletalMeshComponent>(Entity);
    (void)TakeDirty(Registry, Queue, EMeshResolveSource::SkeletalMesh);

    const SSkeletalMeshComponent Source{};
    Registry.EmplaceOrReplace<SSkeletalMeshComponent>(Entity, Source);

    const TVector<ECS::FEntity> Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::SkeletalMesh);
    ASSERT_EQ(Dirty.Num(), 1);
    EXPECT_EQ(Dirty[0], Entity);
}

TEST(MeshResolveDirty, WhatThePassStampsIsNotReadBack)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SStaticMeshComponent>(Entity);
    (void)TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);

    Queue.CollectChanges(Registry);
    Registry.MarkChangedRaw(ECS::GetComponentTypeID<SStaticMeshComponent>(), Entity);
    Queue.EndFrame();
    EXPECT_TRUE(TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh).IsEmpty()) << "a stamp between collect and end is the pass's own";
}

TEST(MeshResolveDirty, ComponentsThatPredateTheQueueAreSwept)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SStaticMeshComponent>(Entity);

    FMeshResolveQueue& Queue = FMeshResolveQueue::Ensure(Registry);
    Queue.BeginFrame();
    EXPECT_TRUE(Queue.ConsumeFullSweep(EMeshResolveSource::StaticMesh));
    EXPECT_FALSE(Queue.ConsumeFullSweep(EMeshResolveSource::StaticMesh));
}

TEST(MeshResolveDirty, AWakeReachesOnlyTheWatchersOfItsKey)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity A = Registry.Create();
    const ECS::FEntity B = Registry.Create();
    const uint64 KeyA = FMeshResolveQueue::HandleKey(7);
    const uint64 KeyB = FMeshResolveQueue::HandleKey(8);

    Queue.Watch(A, EMeshResolveSource::StaticMesh, TSpan<const uint64>(&KeyA, 1));
    Queue.Watch(B, EMeshResolveSource::StaticMesh, TSpan<const uint64>(&KeyB, 1));

    Queue.Wake(KeyA);
    TVector<ECS::FEntity> Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);
    ASSERT_EQ(Dirty.Num(), 1);
    EXPECT_EQ(Dirty[0], A);

    Queue.Watch(A, EMeshResolveSource::StaticMesh, TSpan<const uint64>(&KeyB, 1));
    EXPECT_FALSE(Queue.IsWatching(A, EMeshResolveSource::StaticMesh, KeyA));
    EXPECT_TRUE(Queue.IsWatching(A, EMeshResolveSource::StaticMesh, KeyB));

    Queue.Wake(KeyA);
    EXPECT_TRUE(TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh).IsEmpty());

    Queue.Wake(KeyB);
    Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);
    EXPECT_EQ(Dirty.Num(), 2);
    EXPECT_TRUE(Dirty.Contains(A));
    EXPECT_TRUE(Dirty.Contains(B));
}

TEST(MeshResolveDirty, AnEntityWatchesManyKeysPerSource)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity Entity = Registry.Create();
    const uint64 Keys[3] = { FMeshResolveQueue::HandleKey(1), FMeshResolveQueue::HandleKey(2), FMeshResolveQueue::HandleKey(3) };
    Queue.Watch(Entity, EMeshResolveSource::Foliage, Keys);

    for (uint64 Key : Keys)
    {
        EXPECT_TRUE(Queue.IsWatching(Entity, EMeshResolveSource::Foliage, Key));
        EXPECT_FALSE(Queue.IsWatching(Entity, EMeshResolveSource::StaticMesh, Key));
    }

    Queue.Wake(Keys[2]);
    EXPECT_EQ(TakeDirty(Registry, Queue, EMeshResolveSource::Foliage).Num(), 1);

    Queue.Watch(Entity, EMeshResolveSource::Foliage, {});
    for (uint64 Key : Keys)
    {
        EXPECT_FALSE(Queue.IsWatching(Entity, EMeshResolveSource::Foliage, Key));
    }
}

TEST(MeshResolveDirty, RemovingTheComponentStopsItsWatch)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SStaticMeshComponent>(Entity);
    (void)TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh);

    const uint64 Key = FMeshResolveQueue::HandleKey(3);
    Queue.Watch(Entity, EMeshResolveSource::StaticMesh, TSpan<const uint64>(&Key, 1));

    Registry.Remove<SStaticMeshComponent>(Entity);
    EXPECT_TRUE(TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh).IsEmpty());
    EXPECT_FALSE(Queue.IsWatching(Entity, EMeshResolveSource::StaticMesh, Key)) << "the removal log drops the watch";

    Queue.Wake(Key);
    EXPECT_TRUE(TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh).IsEmpty());
}

TEST(MeshResolveDirty, AnInvalidatedMaterialWakesItsReadersInEveryRegistry)
{
    ECS::FRegistry First;
    ECS::FRegistry Second;
    FMeshResolveQueue& FirstQueue  = MakeSettledQueue(First);
    FMeshResolveQueue& SecondQueue = MakeSettledQueue(Second);

    static int Material = 0;
    const uint64 Key = FMeshResolveQueue::DependencyKey(&Material);

    const ECS::FEntity InFirst  = First.Create();
    const ECS::FEntity InSecond = Second.Create();
    FirstQueue.Watch(InFirst, EMeshResolveSource::DynamicMesh, TSpan<const uint64>(&Key, 1));
    SecondQueue.Watch(InSecond, EMeshResolveSource::DynamicMesh, TSpan<const uint64>(&Key, 1));

    const uint32 PendingBefore = FMeshResolveCache::GetPendingGeneration();
    FMeshResolveCache::InvalidateDependency(&Material);
    EXPECT_NE(FMeshResolveCache::GetPendingGeneration(), PendingBefore);

    const TVector<ECS::FEntity> FirstDirty = TakeDirty(First, FirstQueue, EMeshResolveSource::DynamicMesh);
    const TVector<ECS::FEntity> SecondDirty = TakeDirty(Second, SecondQueue, EMeshResolveSource::DynamicMesh);
    ASSERT_EQ(FirstDirty.Num(), 1);
    ASSERT_EQ(SecondDirty.Num(), 1);
    EXPECT_EQ(FirstDirty[0], InFirst);
    EXPECT_EQ(SecondDirty[0], InSecond);
}

TEST(MeshResolveDirty, AnEpochBumpSweepsEveryRegistry)
{
    ECS::FRegistry First;
    ECS::FRegistry Second;
    FMeshResolveQueue& FirstQueue  = MakeSettledQueue(First);
    FMeshResolveQueue& SecondQueue = MakeSettledQueue(Second);

    FirstQueue.BeginFrame();
    EXPECT_FALSE(FirstQueue.ConsumeFullSweep(EMeshResolveSource::StaticMesh));

    FMeshResolveCache::BumpEpoch();

    FirstQueue.BeginFrame();
    SecondQueue.BeginFrame();
    for (uint32 Source = 0; Source < (uint32)EMeshResolveSource::Num; ++Source)
    {
        EXPECT_TRUE(FirstQueue.ConsumeFullSweep((EMeshResolveSource)Source));
        EXPECT_TRUE(SecondQueue.ConsumeFullSweep((EMeshResolveSource)Source));
    }
}

TEST(MeshResolveDirty, AFoliageEditQueuesTheEntity)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SFoliageComponent>(Entity).Types.AddDefaulted();
    (void)TakeDirty(Registry, Queue, EMeshResolveSource::Foliage);

    Registry.Get<SFoliageComponent>(Entity).Types[0].bReceiveShadow = false;
    const TVector<ECS::FEntity> Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::Foliage);
    ASSERT_EQ(Dirty.Num(), 1);
    EXPECT_EQ(Dirty[0], Entity);
}

TEST(MeshResolveDirty, DynamicMeshesQueueUnderTheirOwnSourceAndPublishedDataIsPolled)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SDynamicMeshComponent>(Entity);

    EXPECT_TRUE(TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh).IsEmpty());
    TVector<ECS::FEntity> Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::DynamicMesh);
    ASSERT_EQ(Dirty.Num(), 1);
    EXPECT_EQ(Dirty[0], Entity);

    SDynamicMeshComponent& Component = Registry.Get<ECS::Write<SDynamicMeshComponent>>(Entity);
    Component.ResolvedRenderDataVersion = Component.LoadRenderDataVersion();
    (void)TakeDirty(Registry, Queue, EMeshResolveSource::DynamicMesh);

    // A publish through write access stamps the entity, which is how the queue learns of it.
    Registry.Get<ECS::Write<SDynamicMeshComponent>>(Entity).PublishRenderData(nullptr);
    Dirty = TakeDirty(Registry, Queue, EMeshResolveSource::DynamicMesh);
    ASSERT_EQ(Dirty.Num(), 1);
    EXPECT_EQ(Dirty[0], Entity);
}

TEST(MeshResolveDirty, RendererRequestsFromManyThreadsAreAllQueuedOnce)
{
    ECS::FRegistry Registry;
    FMeshResolveQueue& Queue = MakeSettledQueue(Registry);

    constexpr int32 kThreads = 4;
    constexpr int32 kPerThread = 512;

    TVector<ECS::FEntity> Entities;
    for (int32 i = 0; i < kThreads * kPerThread; ++i)
    {
        Entities.Add(Registry.Create());
    }

    TVector<std::thread> Workers;
    for (int32 t = 0; t < kThreads; ++t)
    {
        Workers.Emplace([&Queue, &Entities, t]()
        {
            for (int32 i = 0; i < kPerThread; ++i)
            {
                Queue.Enqueue(Entities[t * kPerThread + i], EMeshResolveSource::StaticMesh);
                Queue.Enqueue(Entities[t * kPerThread + i], EMeshResolveSource::StaticMesh);
            }
        });
    }
    for (std::thread& Worker : Workers)
    {
        Worker.join();
    }

    EXPECT_EQ(TakeDirty(Registry, Queue, EMeshResolveSource::StaticMesh).Num(), kThreads * kPerThread);
}
