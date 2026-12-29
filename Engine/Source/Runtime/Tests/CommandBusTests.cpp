#include <gtest/gtest.h>

#include <chrono>
#include <thread>

#include "Containers/HashTable.h"
#include "Core/Threading/Thread.h"
#include "TaskSystem/Fork/ForkRuntime.h"
#include "TaskSystem/TaskSystem.h"
#include "World/ECS/CommandBus.h"
#include "World/ECS/Registry.h"
#include "Core/Object/ObjectCore.h"
#include "World/World.h"
#include "World/Entity/Components/LifetimeComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/Subsystems/AnimationSubsystem.h"

using namespace Lumina;

namespace
{
    struct FBusValue
    {
        int32 Value = 0;
    };

    struct FBusTag {};

    void CountCreated(void* Payload, ECS::FRegistry&, ECS::FEntity)
    {
        ++*static_cast<int32*>(Payload);
    }

    void NoteValueAtConstruct(int32& Seen, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        Seen = Registry.Get<FBusValue>(Entity).Value;
    }

    void RecordEntity(void* Payload, ECS::FRegistry&, ECS::FEntity Entity)
    {
        static_cast<TVector<ECS::FEntity>*>(Payload)->Add(Entity);
    }
}

TEST(CommandBus, ReservedEntityBecomesLiveAtFlush)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    int32 Created = 0;
    Registry.OnEntityCreated().Connect(&CountCreated, &Created);

    const ECS::FEntity Entity = Bus.Create();
    Bus.Emplace<FBusValue>(Entity, FBusValue{ 7 });
    EXPECT_FALSE(Registry.IsValid(Entity));
    EXPECT_EQ(Registry.NumEntities(), 0);

    Bus.Flush();

    ASSERT_TRUE(Registry.IsValid(Entity));
    EXPECT_EQ(Created, 1);
    EXPECT_EQ(Registry.Get<FBusValue>(Entity).Value, 7);
    EXPECT_FALSE(Bus.HasPending());
}

TEST(CommandBus, ImmediateCreateNeverReusesAnOutstandingReservation)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    const ECS::FEntity Reserved = Bus.Create();
    const ECS::FEntity Immediate = Registry.Create();
    EXPECT_NE(Reserved.GetIndex(), Immediate.GetIndex());

    Bus.Flush();
    EXPECT_TRUE(Registry.IsValid(Reserved));
    EXPECT_TRUE(Registry.IsValid(Immediate));
    EXPECT_EQ(Registry.NumEntities(), 2);
}

TEST(CommandBus, ReservationReusesAFreedSlotWithANewVersion)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    const ECS::FEntity First = Registry.Create();
    Registry.Destroy(First);

    const ECS::FEntity Reserved = Bus.Create();
    EXPECT_EQ(Reserved.GetIndex(), First.GetIndex());
    EXPECT_NE(Reserved, First);
    EXPECT_FALSE(Registry.IsValid(First));

    Bus.Flush();
    EXPECT_TRUE(Registry.IsValid(Reserved));
    EXPECT_FALSE(Registry.IsValid(First));
}

TEST(CommandBus, DestroyRunsAfterCommandsRecordedBeforeAndAfterIt)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<FBusValue>(Entity, FBusValue{ 1 });

    int32 Seen = 0;
    Bus.Destroy(Entity);
    Bus.Enqueue([&Seen, Entity](ECS::FRegistry& InRegistry)
    {
        Seen = InRegistry.IsValid(Entity) ? InRegistry.Get<FBusValue>(Entity).Value : -1;
    });

    Bus.Flush();
    EXPECT_EQ(Seen, 1);
    EXPECT_FALSE(Registry.IsValid(Entity));
}

TEST(CommandBus, PatchAndRemoveSkipEntitiesThatLostTheComponent)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<FBusValue>(Entity, FBusValue{ 2 });
    Registry.Emplace<FBusTag>(Entity);

    Bus.Patch<FBusValue>(Entity, [](FBusValue& Value) { Value.Value *= 10; });
    Bus.Remove<FBusTag>(Entity);
    Bus.Remove<FBusValue>(Entity);
    Bus.Patch<FBusValue>(Entity, [](FBusValue& Value) { Value.Value = -1; });
    Bus.Flush();

    EXPECT_FALSE(Registry.HasAny<FBusValue>(Entity));
    EXPECT_FALSE(Registry.HasAny<FBusTag>(Entity));
    EXPECT_TRUE(Registry.IsValid(Entity));
}

TEST(CommandBus, RemoveTakesSeveralComponentsAtOnce)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Both = Registry.Create();
    Registry.Emplace<FBusValue>(Both, FBusValue{ 1 });
    Registry.Emplace<FBusTag>(Both);
    const ECS::FEntity OnlyTag = Registry.Create();
    Registry.Emplace<FBusTag>(OnlyTag);
    const ECS::FEntity Neither = Registry.Create();

    EXPECT_TRUE((Registry.Remove<FBusValue, FBusTag>(Both)));
    EXPECT_FALSE((Registry.HasAny<FBusValue, FBusTag>(Both)));
    EXPECT_TRUE((Registry.Remove<FBusValue, FBusTag>(OnlyTag)));
    EXPECT_FALSE((Registry.HasAny<FBusTag>(OnlyTag)));
    EXPECT_FALSE((Registry.Remove<FBusValue, FBusTag>(Neither)));

    ECS::FCommandBus Bus(Registry);
    Registry.Emplace<FBusValue>(Both, FBusValue{ 2 });
    Registry.Emplace<FBusTag>(Both);
    Bus.Remove<FBusValue, FBusTag>(Both);
    EXPECT_TRUE((Registry.HasAll<FBusValue, FBusTag>(Both)));
    EXPECT_TRUE(Bus.HasPending());
    Bus.Flush();
    EXPECT_FALSE((Registry.HasAny<FBusValue, FBusTag>(Both)));
    EXPECT_TRUE(Registry.IsValid(Both));

    void (CWorld::*RemoveBoth)(ECS::FEntity) = &CWorld::RemoveComponent<FBusValue, FBusTag>;
    EXPECT_NE(RemoveBoth, nullptr);
}

TEST(CommandBus, CommandsRecordedWhileFlushingRunInTheSameFlush)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    int32 Order = 0;
    int32 Inner = 0;
    Bus.Enqueue([&]()
    {
        Bus.Enqueue([&]() { Inner = ++Order; });
        ++Order;
    });

    Bus.Flush();
    EXPECT_EQ(Inner, 2);
    EXPECT_FALSE(Bus.HasPending());
}

TEST(CommandBus, DiscardReturnsReservationsAndDropsCommands)
{
    ECS::FRegistry Registry;
    int32 Ran = 0;
    ECS::FEntity Reserved;
    {
        ECS::FCommandBus Bus(Registry);
        Reserved = Bus.Create();
        Bus.Enqueue([&Ran]() { ++Ran; });
        Bus.Discard();
        EXPECT_FALSE(Bus.HasPending());
    }

    EXPECT_EQ(Ran, 0);
    EXPECT_EQ(Registry.NumEntities(), 0);

    const ECS::FEntity Next = Registry.Create();
    EXPECT_EQ(Next.GetIndex(), Reserved.GetIndex());
}

TEST(CommandBus, ManyThreadsRecordCreatesAndComponentsTogether)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    constexpr uint32 Count = 20000;
    TVector<ECS::FEntity> Entities(Count);

    Jobs::ParallelFor(Count, [&](uint32 Index)
    {
        const ECS::FEntity Entity = Bus.Create();
        Entities[Index] = Entity;
        Bus.Emplace<FBusValue>(Entity, FBusValue{ static_cast<int32>(Index) });
    }, 64);

    Bus.Flush();

    ASSERT_EQ(Registry.NumEntities(), Count);
    THashSet<uint32> Indices;
    for (uint32 Index = 0; Index < Count; ++Index)
    {
        const ECS::FEntity Entity = Entities[Index];
        ASSERT_TRUE(Registry.IsValid(Entity));
        EXPECT_EQ(Registry.Get<FBusValue>(Entity).Value, static_cast<int32>(Index));
        Indices.Add(Entity.GetIndex());
    }
    EXPECT_EQ(Indices.Num(), Count);
}

TEST(CommandBus, RecordOrderBeatsWhichThreadRecorded)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    constexpr uint32 Count = 256;
    TVector<ECS::FEntity> Doomed(Count);
    for (ECS::FEntity& Entity : Doomed)
    {
        Entity = Registry.Create();
    }

    TVector<uint32> Ran;
    TVector<ECS::FEntity> Created(Count);
    TVector<ECS::FEntity> CreatedOrder;
    TVector<ECS::FEntity> DestroyedOrder;
    Registry.OnEntityCreated().Connect(&RecordEntity, &CreatedOrder);
    Registry.OnEntityDestroyed().Connect(&RecordEntity, &DestroyedOrder);

    // Recorded in reverse, so record order and thread scheduling both disagree with the expected result.
    Jobs::ParallelFor(Count, [&](uint32 Item)
    {
        const uint32 Order = Count - 1 - Item;
        const ECS::FCommandBus::FDeferScope Scope(true, Order);
        Created[Order] = Bus.Create();
        Bus.Enqueue([&Ran, Order]() { Ran.Add(Order); });
        Bus.Destroy(Doomed[Order]);
    }, 1);

    Bus.Flush();

    ASSERT_EQ(Ran.Num(), Count);
    ASSERT_EQ(CreatedOrder.Num(), Count);
    ASSERT_EQ(DestroyedOrder.Num(), Count);
    for (uint32 Index = 0; Index < Count; ++Index)
    {
        EXPECT_EQ(Ran[Index], Index);
        EXPECT_EQ(CreatedOrder[Index], Created[Index]);
        EXPECT_EQ(DestroyedOrder[Index], Doomed[Index]);
    }
}

TEST(CommandBus, WorkerThreadsAlwaysDefer)
{
    std::atomic<uint32> WorkerItems{ 0 };
    std::atomic<uint32> Deferring{ 0 };
    Jobs::ParallelFor(64, [&](uint32)
    {
        // The caller could otherwise drain every item itself, so it holds here until a worker has run one.
        if (Threading::IsMainThread())
        {
            const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (WorkerItems.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < Deadline)
            {
                std::this_thread::yield();
            }
            return;
        }

        WorkerItems.fetch_add(1, std::memory_order_release);
        if (ECS::FCommandBus::ShouldDefer())
        {
            Deferring.fetch_add(1, std::memory_order_relaxed);
        }
    }, 1);

    ASSERT_GT(WorkerItems.load(), 0u);
    EXPECT_EQ(Deferring.load(), WorkerItems.load());
    EXPECT_FALSE(ECS::FCommandBus::ShouldDefer());
    {
        const ECS::FCommandBus::FDeferScope Scope(true);
        EXPECT_TRUE(ECS::FCommandBus::ShouldDefer());
    }
}

// A thread outside the job scheduler, such as a .NET pool thread, records whenever it likes, including mid flush.
TEST(CommandBus, ThreadOutsideTheSchedulerRecordsWhileTheMainThreadFlushes)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);

    constexpr uint32 Count = 200000;
    uint32 Ran = 0;
    uint64 Checksum = 0;
    std::atomic<bool> bDone{ false };

    std::thread Recorder([&]
    {
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            // Wide enough that blocks fill and roll over while the flush is detaching them.
            uint32 Padding[48] = {};
            Padding[47] = Index;
            Bus.Enqueue([&Ran, &Checksum, Padding]() { ++Ran; Checksum += Padding[47]; });
            if ((Index & 15) == 0)
            {
                Bus.Destroy(Bus.Create());
            }
        }
        bDone.store(true, std::memory_order_release);
        Jobs::ReleaseThreadSlot();
    });

    while (!bDone.load(std::memory_order_acquire))
    {
        Bus.Flush();
    }
    Recorder.join();
    Bus.Flush();

    EXPECT_EQ(Ran, Count);
    EXPECT_EQ(Checksum, uint64(Count) * (Count - 1) / 2);
    EXPECT_EQ(Registry.NumEntities(), 0);
}

// A parallel system attaching or reparenting would relink the hierarchy under other readers, so the edit waits for the flush.
TEST(CommandBus, AttachDetachAndReparentFromAParallelSystemWaitForTheFlush)
{
    RegisterPendingTypes();
    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CAnimationSubsystem* Animation = NewObjectUnowned<CAnimationSubsystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Animation->SetOwningWorld(World);

    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Parent = Registry.Create();
    const ECS::FEntity Child  = Registry.Create();
    const ECS::FEntity Other  = Registry.Create();
    for (const ECS::FEntity Entity : { Parent, Child, Other })
    {
        Registry.Emplace<STransformComponent>(Entity);
    }

    {
        const ECS::FCommandBus::FDeferScope Scope(true);
        Animation->AttachEntityToSocket(Child, Parent, FName("Hand"));
        World->SetParent(Other, Parent);
    }
    EXPECT_FALSE(Registry.HasAll<SSocketAttachmentComponent>(Child));
    EXPECT_EQ(World->GetParent(Child), ECS::NullEntity);
    EXPECT_EQ(World->GetParent(Other), ECS::NullEntity);

    World->FlushCommands();
    ASSERT_TRUE(Registry.HasAll<SSocketAttachmentComponent>(Child));
    EXPECT_EQ(Registry.Get<SSocketAttachmentComponent>(Child).SocketName, FName("Hand"));
    EXPECT_EQ(World->GetParent(Child), Parent);
    EXPECT_EQ(World->GetParent(Other), Parent);

    {
        const ECS::FCommandBus::FDeferScope Scope(true);
        Animation->DetachEntityFromSocket(Child);
    }
    EXPECT_TRUE(Registry.HasAll<SSocketAttachmentComponent>(Child));

    World->FlushCommands();
    EXPECT_FALSE(Registry.HasAll<SSocketAttachmentComponent>(Child));
    EXPECT_EQ(World->GetParent(Child), ECS::NullEntity);
}

TEST(CommandBus, AStagedComponentIsFilledInBeforeTheFlushLandsIt)
{
    ECS::FRegistry Registry;
    ECS::FCommandBus Bus(Registry);
    int32 SeenAtConstruct = 0;
    Registry.GetSignals<FBusValue>().OnConstruct.Connect<&NoteValueAtConstruct>(&SeenAtConstruct);

    const ECS::FEntity Entity = Registry.Create();
    FBusValue& First = Bus.Emplace<FBusValue>(Entity);
    // Enough commands to open more blocks, which must not move what is already staged.
    TVector<FBusValue*> Staged;
    TVector<ECS::FEntity> Others;
    for (int32 Index = 0; Index < 5000; ++Index)
    {
        Others.Add(Bus.Create());
        Staged.Add(&Bus.Emplace<FBusValue>(Others.Last()));
    }
    First.Value = 9;
    for (int32 Index = 0; Index < Staged.Num(); ++Index)
    {
        Staged[Index]->Value = Index;
    }

    Bus.Flush();
    EXPECT_EQ(Registry.Get<FBusValue>(Entity).Value, 9);
    EXPECT_EQ(Registry.Get<FBusValue>(Others[4321]).Value, 4321);
    EXPECT_EQ(SeenAtConstruct, 4999) << "the construct signal sees the value filled in";
}

// The same calls an exclusive system makes on the world, which a parallel system may now make too.
TEST(CommandBus, WorldEditsFromAParallelSystemWaitForTheFlush)
{
    RegisterPendingTypes();
    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Bare = World->ConstructEntity("Bare");
    const ECS::FEntity Holder = World->ConstructEntity("Holder");
    World->EmplaceComponent<SSocketAttachmentComponent>(Holder).SocketName = FName("Old");
    World->EmplaceComponent<SLifetimeComponent>(Holder);

    ECS::FEntity Made;
    {
        const ECS::FCommandBus::FDeferScope Scope(true);
        Made = World->ConstructEntity("Made", FTransform(FVector3(1.0f, 2.0f, 3.0f)));
        World->EmplaceComponent<SSocketAttachmentComponent>(Made).SocketName = FName("Hand");
        World->EmplaceComponent<SStaticMeshComponent>(Made).bCastShadow = false;
        World->SetEntityTransform(Made, FTransform(FVector3(4.0f, 5.0f, 6.0f)));
        World->SetEntityLifetime(Made, 3.0f);
        World->SetEntityVisibility(Made, EVisibility::Hidden);
        World->SetParent(Bare, Made);

        World->GetOrEmplaceComponent<SSocketAttachmentComponent>(Holder).SocketName = FName("New");
        EXPECT_EQ(Registry.Get<SSocketAttachmentComponent>(Holder).SocketName, FName("New")) << "a component already there is written in place";
        World->RemoveComponent<SLifetimeComponent>(Holder);
        World->GetOrEmplaceComponent<SLifetimeComponent>(Bare).Lifetime = 2.0f;
        World->PatchComponent<STransformComponent>(Holder, [](STransformComponent& Transform) { Transform.SetLocation(FVector3(7.0f, 0.0f, 0.0f)); });
    }
    EXPECT_FALSE(Registry.IsValid(Made));
    EXPECT_TRUE(Registry.HasAll<SLifetimeComponent>(Holder));
    EXPECT_FALSE(Registry.HasAll<SLifetimeComponent>(Bare));
    EXPECT_EQ(World->GetEntityLocation(Holder).x, 0.0f);

    World->FlushCommands();
    ASSERT_TRUE(Registry.IsValid(Made));
    EXPECT_EQ(Registry.Get<SNameComponent>(Made).Name, FName("Made"));
    EXPECT_EQ(Registry.Get<SSocketAttachmentComponent>(Made).SocketName, FName("Hand"));
    EXPECT_FALSE(Registry.Get<SStaticMeshComponent>(Made).bCastShadow);
    EXPECT_EQ(World->GetEntityLocation(Made), FVector3(4.0f, 5.0f, 6.0f));
    EXPECT_EQ(Registry.Get<SLifetimeComponent>(Made).Lifetime, 3.0f);
    EXPECT_FALSE(World->IsEntityVisible(Made));
    EXPECT_EQ(World->GetParent(Bare), Made);
    EXPECT_FALSE(Registry.HasAll<SLifetimeComponent>(Holder));
    EXPECT_EQ(Registry.Get<SLifetimeComponent>(Bare).Lifetime, 2.0f);
    EXPECT_EQ(World->GetEntityLocation(Holder).x, 7.0f);
}

TEST(CommandBus, AContextMovesAnEntityAtTheFlushAndAtOnceWhenAlone)
{
    RegisterPendingTypes();
    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    const SSystemContext Context(World);
    const ECS::FEntity Mover = World->ConstructEntity("Mover");
    const FVector3 There(1.0f, 2.0f, 3.0f);
    ECS::FEntity Fresh;
    {
        const ECS::FCommandBus::FDeferScope Scope(true);
        Fresh = Context.Create("Fresh");
        Context.SetEntityTransform(Fresh, FTransform(There));
        Context.SetEntityTransform(Mover, FTransform(There));
    }
    EXPECT_EQ(World->GetEntityLocation(Mover), FVector3(0.0f));

    World->FlushCommands();
    EXPECT_EQ(World->GetEntityLocation(Mover), There);
    EXPECT_EQ(World->GetEntityLocation(Fresh), There);

    Context.SetEntityTransform(Mover, FTransform(There * 2.0f));
    EXPECT_EQ(World->GetEntityLocation(Mover), There * 2.0f);
}
