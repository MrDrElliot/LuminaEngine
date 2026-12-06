#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Containers/Name.h"
#include "Core/Object/ObjectCore.h"
#include "Paths/Paths.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Scripting/ScriptableTest.h"
#include "World/ECS/EventQueue.h"
#include "World/Entity/Components/BuoyancyComponent.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/LifetimeComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/EntitySystem.h"
#include "World/World.h"

using namespace Lumina;

namespace ManagedSystemParamTestsInternal
{
    template<typename T>
    uint32 IdOf()
    {
        return static_cast<uint32>(ECS::GetComponentTypeID<T>());
    }

    using FBindFn    = void*(*)(void*);
    using FRunFn     = int32(*)(void*, uint32, uint32, int32*);
    using FReleaseFn = void(*)(void*);
}

using namespace ManagedSystemParamTestsInternal;

class FManagedSystemParamTest : public ::testing::Test
{
public:

    static void SetUpTestSuite()
    {
        Paths::InitializePaths();
        DotNet::Initialize();
    }

    static void TearDownTestSuite()
    {
        if (DotNet::IsInitialized())
        {
            DotNet::Shutdown();
        }
    }

    void SetUp() override
    {
        if (!DotNet::IsInitialized())
        {
            GTEST_SKIP() << "the managed host did not start in this process";
        }
    }
};

TEST_F(FManagedSystemParamTest, CSharpFieldsDeclareBindAndIterateLikeCppMembers)
{
    auto* Bind    = (FBindFn)DotNet::ResolveManagedExport("Test_SystemParamsBind");
    auto* Run     = (FRunFn)DotNet::ResolveManagedExport("Test_SystemParamsRun");
    auto* Release = (FReleaseFn)DotNet::ResolveManagedExport("Test_SystemParamsRelease");
    ASSERT_NE(Bind, nullptr);
    ASSERT_NE(Run, nullptr);
    ASSERT_NE(Release, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ManagedSystemParamWorld"), FGuid::New(), OF_Transient));
    TStrongObjectPtr<CEntitySystemTest> System(NewObject<CEntitySystemTest>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    System->SetOwningWorld(World.Get());
    System->ConfigureSystem();

    void* Managed = Bind(System.Get());
    ASSERT_NE(Managed, nullptr);

    const FSystemAccess& Access = System->GetAccess();
    EXPECT_TRUE(Algo::Contains(Access.Writes, IdOf<STransformComponent>()));
    EXPECT_TRUE(Algo::Contains(Access.Reads, IdOf<SNameComponent>()));
    EXPECT_FALSE(Algo::Contains(Access.Reads, IdOf<SDisabledTag>())) << "an excluded component declares nothing";
    EXPECT_FALSE(Algo::Contains(Access.Reads, IdOf<SLifetimeComponent>())) << "a With component declares nothing";
    EXPECT_FALSE(Algo::Contains(Access.Writes, IdOf<SLifetimeComponent>()));
    EXPECT_TRUE(Algo::Contains(Access.Reads, IdOf<SCharacterJumpedEvent>()));
    const ECS::FComponentTypeID Ping = ECS::FindEventType(FName("cs:LuminaSharp.TestSystemPing"));
    ASSERT_NE(Ping, ECS::InvalidComponentTypeID);
    EXPECT_TRUE(Algo::Contains(Access.SentEvents, static_cast<uint32>(Ping)));
    EXPECT_FALSE(Access.bExclusive);

    EXPECT_FALSE(System->HasWork(SSystemContext())) << "no match and no unread event, so the default skips it";

    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Mover = Registry.Create();
    Registry.Emplace<STransformComponent>(Mover);
    Registry.Emplace<SNameComponent>(Mover);
    Registry.Emplace<SLifetimeComponent>(Mover);
    const ECS::FEntity Disabled = Registry.Create();
    Registry.Emplace<STransformComponent>(Disabled);
    Registry.Emplace<SNameComponent>(Disabled);
    Registry.Emplace<SDisabledTag>(Disabled);
    const ECS::FEntity Unnamed = Registry.Create();
    Registry.Emplace<STransformComponent>(Unnamed);

    EXPECT_TRUE(System->HasWork(SSystemContext())) << "a matching query gives the system work";

    SCharacterJumpedEvent Jump;
    Jump.JumpCount = 3;
    ECS::SendEvent(World->GetEvents(), Jump);
    Jump.JumpCount = 4;
    ECS::SendEvent(World->GetEvents(), Jump);
    World->FlushCommands();

    int32 Results[17] = {};
    ASSERT_EQ(Run(Managed, (uint32)Mover, (uint32)Disabled, Results), 1);
    EXPECT_EQ(Results[0], 1) << "ForEach visits only the entity that has every include, and skips the disabled one by default";
    EXPECT_EQ(Results[1], 1) << "ParallelForEach sees the same matches";
    EXPECT_EQ(Results[2], 7) << "the reader reads the native queue in place";
    EXPECT_EQ(Results[3], 0) << "reading moves the reader's native cursor";
    EXPECT_EQ(Results[4], 1) << "TryGet reaches a component the query names";
    EXPECT_EQ(Results[5], 0) << "Contains honors the default disabled exclude";
    EXPECT_EQ(Results[6], 1) << "TryGet refuses write access the query only grants as read";
    EXPECT_EQ(Results[7], 0);
    EXPECT_EQ(Results[8], 1) << "a With field visits only entities carrying the component";
    EXPECT_EQ(Results[9], 0) << "Contains honours With";
    EXPECT_EQ(Results[10], 1) << "a struct callback walks the same rows and its count comes back through the ref";
    EXPECT_EQ(Results[11], 2) << "Allow walks the disabled entity too";
    EXPECT_EQ(Results[12], 1) << "foreach deconstructs the same single row";
    EXPECT_EQ(Results[13], 1) << "a struct callback's parallel walk sees the same matches";
    EXPECT_EQ(Results[14], 1) << "leaving a foreach early releases its walk";
    EXPECT_EQ(Results[15], 0) << "IsEmpty answers for the whole match, With included";
    EXPECT_EQ(Results[16], 0) << "TryGet refuses an entity the query does not match, though it holds the component";
    EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(Mover).GetLocation().y, 2.0f, 1e-4f) << "a foreach row's Write term writes the pool in place";
    EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(Mover).GetLocation().x, 1.0f, 1e-4f) << "a Write term writes the pool in place";
    EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(Disabled).GetLocation().x, 0.0f, 1e-4f);

    World->FlushCommands();
    const ECS::FEventQueue* Pings = World->GetEvents().Find(Ping);
    ASSERT_NE(Pings, nullptr);
    EXPECT_EQ(Pings->NumUnread(0), 1u) << "the writer's send lands after the flush";

    Release(Managed);
}

// Rows removed mid-walk are skipped, rows added are not visited, and Write terms on later rows land in live memory after the written pool grew.
TEST_F(FManagedSystemParamTest, CSharpQuerySurvivesMidWalkStructuralChanges)
{
    using FMutateFn = int32(*)(void*, void*, uint32*, int32, uint32*, int32, uint32*, int32, uint32*, double*);
    auto* Mutate = (FMutateFn)DotNet::ResolveManagedExport("Test_QueryMutatesMidWalk");
    ASSERT_NE(Mutate, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ManagedQueryMutationWorld"), FGuid::New(), OF_Transient));
    TStrongObjectPtr<CEntitySystemTest> System(NewObject<CEntitySystemTest>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    System->SetOwningWorld(World.Get());
    System->ConfigureSystem();
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    Registry.TrackChanges<STransformComponent>();

    constexpr int32 kMembers = 64;
    TVector<uint32> Members;
    for (int32 i = 0; i < kMembers; ++i)
    {
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<STransformComponent>(Entity);
        Registry.Emplace<SBuoyancyComponent>(Entity).Buoyancy = (float)(i + 1);
        Members.Add((uint32)Entity);
    }

    TVector<uint32> Joiners;
    for (int32 i = 0; i < 256; ++i)
    {
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<STransformComponent>(Entity);
        Joiners.Add((uint32)Entity);
    }

    // Bare and far past the first sparse page, so giving them transforms mid-walk moves that pool's page table, ticks and payload.
    constexpr int32 kSparsePagesToCross = 3;
    TVector<uint32> Spawned;
    while (Registry.Create().GetIndex() < (uint32)(ECS::FSparseSet::SparsePageSize * kSparsePagesToCross))
    {
    }
    for (int32 i = 0; i < 1024; ++i)
    {
        Spawned.Add((uint32)Registry.Create());
    }

    TVector<uint32> Doomed;
    for (int32 i = 0; i < kMembers; i += 4)
    {
        Doomed.Add(Members[i]);
    }

    uint32 First = 0;
    double Sum = 0.0;
    const int32 Visited = Mutate(System.Get(), World.Get(), Doomed.GetData(), Doomed.Num(), Joiners.GetData(), Joiners.Num(), Spawned.GetData(), Spawned.Num(), &First, &Sum);

    double Expected = 0.0;
    int32 ExpectedVisits = 0;
    for (int32 i = 0; i < kMembers; ++i)
    {
        const bool bDoomed = (i % 4) == 0 && Members[i] != First;
        if (bDoomed)
        {
            continue;
        }
        Expected += (double)(i + 1);
        ++ExpectedVisits;
        if (Members[i] != First)
        {
            EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(ECS::FEntity(Members[i])).GetLocation().x, 7.0f, 1e-4f) << "a Write term after the pool grew must reach live memory";
        }
    }

    EXPECT_EQ(Visited, ExpectedVisits);
    EXPECT_DOUBLE_EQ(Sum, Expected);
    EXPECT_TRUE(Registry.Get<ECS::Read<STransformComponent>>(ECS::FEntity(Spawned[0])).GetLocation().x == 0.0f) << "an entity the walk never matched is untouched";
}

// A cached probe that outlived a pool's growth, a removal or a pool made later would read stale memory or a stale answer.
TEST_F(FManagedSystemParamTest, CSharpQueryLookupFollowsItsPoolsBetweenCalls)
{
    using FLookupFn = void(*)(void*, void*, uint32, uint32*, int32, int32*);
    auto* Lookup = (FLookupFn)DotNet::ResolveManagedExport("Test_QueryLookupFollowsItsPools");
    ASSERT_NE(Lookup, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ManagedQueryLookupWorld"), FGuid::New(), OF_Transient));
    TStrongObjectPtr<CEntitySystemTest> System(NewObject<CEntitySystemTest>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    System->SetOwningWorld(World.Get());
    System->ConfigureSystem();
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    ASSERT_EQ(Registry.FindStorage(ECS::GetComponentTypeID<SLifetimeComponent>()), nullptr) << "the With pool has to be missing when the first lookup caches its probes";

    const ECS::FEntity Probe = Registry.Create();
    Registry.Emplace<STransformComponent>(Probe).SetLocation(FVector3(3.0f, 0.0f, 0.0f));
    Registry.Emplace<SNameComponent>(Probe);

    // Bare and far past the first sparse page, so giving them transforms moves that pool's page table and payload.
    constexpr int32 kSparsePagesToCross = 3;
    while (Registry.Create().GetIndex() < (uint32)(ECS::FSparseSet::SparsePageSize * kSparsePagesToCross))
    {
    }
    TVector<uint32> Spawned;
    for (int32 i = 0; i < 1024; ++i)
    {
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<SNameComponent>(Entity);
        Spawned.Add((uint32)Entity);
    }

    int32 Results[9] = {};
    Lookup(System.Get(), World.Get(), (uint32)Probe, Spawned.GetData(), Spawned.Num(), Results);
    EXPECT_EQ(Results[0], 0) << "no entity matches while the With pool does not exist";
    EXPECT_EQ(Results[1], 3) << "a read lookup reaches the entity's own row";
    EXPECT_EQ(Results[2], 1) << "a pool made after the probes were cached is found";
    EXPECT_EQ(Results[3], 3) << "the row is read from where the pool moved to";
    EXPECT_EQ(Results[4], 0) << "an include removed since the last lookup ends the match";
    EXPECT_EQ(Results[5], 0);
    EXPECT_EQ(Results[6], 1) << "and adding it back restores it";
    EXPECT_EQ(Results[7], 0) << "disabling the entity takes it out of a default query";
    EXPECT_EQ(Results[8], 1) << "while Allow still reaches it";
    EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(ECS::FEntity(Spawned[0])).GetLocation().x, 9.0f, 1e-4f) << "a write lookup lands in the grown pool";
}

// A world lookup resolves a pool once and then reads it in place, so growth, removal, tracking starting and a registry swap all have to reach it.
TEST_F(FManagedSystemParamTest, CSharpWorldLookupsFollowTheirPools)
{
    using FLookupFn = void(*)(void*, uint32, uint32*, int32, int32, int32*);
    auto* Lookup = (FLookupFn)DotNet::ResolveManagedExport("Test_WorldLookupsFollowTheirPools");
    ASSERT_NE(Lookup, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ManagedWorldLookupWorld"), FGuid::New(), OF_Transient));
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    ASSERT_EQ(Registry.FindStorage(ECS::GetComponentTypeID<SLifetimeComponent>()), nullptr);

    const ECS::FEntity Probe = Registry.Create();
    Registry.Emplace<STransformComponent>(Probe).SetLocation(FVector3(3.0f, 0.0f, 0.0f));
    Registry.Emplace<SNameComponent>(Probe);

    constexpr int32 kSparsePagesToCross = 3;
    while (Registry.Create().GetIndex() < (uint32)(ECS::FSparseSet::SparsePageSize * kSparsePagesToCross))
    {
    }
    TVector<uint32> Spawned;
    for (int32 i = 0; i < 1024; ++i)
    {
        Spawned.Add((uint32)Registry.Create());
    }

    int32 Results[9] = {};
    Lookup(World.Get(), (uint32)Probe, Spawned.GetData(), Spawned.Num(), 0, Results);
    EXPECT_EQ(Results[0], 0) << "no entity has a component whose pool does not exist";
    EXPECT_EQ(Results[1], 3);
    EXPECT_EQ(Results[2], 1) << "a pool made after the first lookup is found";
    EXPECT_EQ(Results[3], 3) << "the row is read from where the pool moved to";
    EXPECT_EQ(Results[4], 3) << "a kept reference finds the moved row";
    EXPECT_EQ(Results[5], 0) << "a removal is seen by the next lookup";
    EXPECT_EQ(Results[6], 0);
    EXPECT_EQ(Results[7], 0);
    EXPECT_EQ(Results[8], 1) << "a tag's pool answers too";
    EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(ECS::FEntity(Spawned[0])).GetLocation().x, 9.0f, 1e-4f) << "a write lands in the grown pool";

    // Tracking starts after the lookup resolved the pool as untracked, and the next write still has to stamp.
    ECS::FSparseSet* Transforms = Registry.FindStorage(ECS::GetComponentTypeID<STransformComponent>());
    Registry.TrackChanges<STransformComponent>();
    const uint32 StampBefore = Transforms->GetChangeTickData()[Transforms->FindLiveDense(Probe)];
    ECS::FSparseSet::AdvanceChangeTick();
    Lookup(World.Get(), (uint32)Probe, Spawned.GetData(), Spawned.Num(), 1, Results);
    EXPECT_EQ(Results[0], 5);
    EXPECT_NE(Transforms->GetChangeTickData()[Transforms->FindLiveDense(Probe)], StampBefore) << "a write through a pool that began tracking is stamped";

    // The swapped-out pools stay alive here, so only the swap itself can tell the lookup to resolve again.
    ECS::FRegistry Loaded;
    ECS::FEntity Twin = Loaded.Create();
    while (Twin != Probe)
    {
        Twin = Loaded.Create();
    }
    Loaded.Emplace<STransformComponent>(Twin).SetLocation(FVector3(7.0f, 0.0f, 0.0f));
    Registry.Swap(Loaded);
    Lookup(World.Get(), (uint32)Probe, Spawned.GetData(), Spawned.Num(), 2, Results);
    EXPECT_EQ(Results[0], 7) << "a lookup made before a registry swap reads the swapped-in pool";
    Registry.Swap(Loaded);
}
