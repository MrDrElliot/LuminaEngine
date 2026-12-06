#include <gtest/gtest.h>

#include "Containers/HashTable.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Log/Log.h"
#include "LogCountTestHelpers.h"

#include "Scripting/ScriptableTest.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/EntitySystem.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    // The driver only stores and hands back the pointer, so a sentinel proves ownership without a world.
    CWorld* const SentinelWorld = reinterpret_cast<CWorld*>(0x5150);

    // The sentinel world has no real context, and these systems read nothing from the one they are handed.
    SSystemContext NoContext() { return SSystemContext(); }

    // Flips the gate for one test and puts it back, so discovery in any other test still skips the types.
    struct FCreationGate
    {
        FCreationGate()
        {
            // The harness only starts the object system, so the deferred class pass has to run here.
            RegisterPendingTypes();
            CEntitySystemTest::bAllowCreation = true;
        }

        ~FCreationGate() { CEntitySystemTest::bAllowCreation = false; }
    };

    THashSet<FName> AllButTestSystems()
    {
        return FWorldTestAccess::AllSystemsExcept({ CEntitySystemTest::StaticClass()->GetName(), CEntitySystemExclusiveTest::StaticClass()->GetName() });
    }

    CEntitySystemTest* FindTestSystem(const TVector<TStrongObjectPtr<CEntitySystem>>& Systems)
    {
        return Cast<CEntitySystemTest>(EntitySystems::Find(Systems, CEntitySystemTest::StaticClass()));
    }

    template<typename TSystem>
    CEntitySystem* AddSystem(CWorld* World)
    {
        CEntitySystem* System = NewObjectUnowned<TSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        System->SetOwningWorld(World);
        System->ConfigureSystem();
        World->Systems.Add(System);
        return System;
    }

    // Both systems write the transform, so only a declared order keeps the pair out of the ambiguity report.
    CWorld* ScheduleTwoTransformWriters(bool bDeclareOrder)
    {
        CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        AddSystem<CEntitySystemTest>(World);
        CEntitySystem* SecondWriter = AddSystem<CEntitySystemTransformReaderTest>(World);

        SecondWriter->DeclareWrite("STransformComponent");
        if (bDeclareOrder)
        {
            SecondWriter->RunsAfter<CEntitySystemTest>();
        }

        Logging::ClearLogQueue();
        FWorldTestAccess::RebuildSystemSchedule(*World);
        return World;
    }

    int32 CountAmbiguityReports()
    {
        return CountLoggedMessages(ELogLevel::Info, "CEntitySystemTest", "CEntitySystemTransformReaderTest", "STransformComponent");
    }
}

TEST(EntitySystem, FirstScheduleWarnsOnceAboutUnorderedWritersOfOneComponent)
{
    FCreationGate Gate;

    CWorld* World = ScheduleTwoTransformWriters(false);
    EXPECT_EQ(CountAmbiguityReports(), 1) << "the pair shares only PrePhysics, so it is reported once";

    Logging::ClearLogQueue();
    FWorldTestAccess::RebuildSystemSchedule(*World);
    EXPECT_EQ(CountAmbiguityReports(), 0) << "a later rebuild must not restate what the first schedule reported";
}

TEST(EntitySystem, ASystemAddedAfterTheFirstScheduleStillReportsItsConflict)
{
    FCreationGate Gate;

    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    AddSystem<CEntitySystemTest>(World);
    AddSystem<CEntitySystemReaderTest>(World);
    FWorldTestAccess::RebuildSystemSchedule(*World);

    AddSystem<CEntitySystemTransformReaderTest>(World)->DeclareWrite("STransformComponent");
    Logging::ClearLogQueue();
    FWorldTestAccess::RebuildSystemSchedule(*World);
    EXPECT_EQ(CountAmbiguityReports(), 1) << "a conflict a later system brings in must be reported on the rebuild that adds it";
}

TEST(EntitySystem, DeclaredOrderSilencesTheAmbiguityWarning)
{
    FCreationGate Gate;

    ScheduleTwoTransformWriters(true);
    EXPECT_EQ(CountAmbiguityReports(), 0);
}

TEST(EntitySystem, RunsAfterASetOrdersAfterEveryMember)
{
    FCreationGate Gate;

    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CEntitySystem* Writer = NewObjectUnowned<CEntitySystemTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CEntitySystem* TransformReader = NewObjectUnowned<CEntitySystemTransformReaderTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CEntitySystem* Reader = NewObjectUnowned<CEntitySystemReaderTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    for (CEntitySystem* System : { Writer, TransformReader, Reader })
    {
        System->SetOwningWorld(World);
        System->ConfigureSystem();
    }

    const FName SetName = "EntitySystemTestSet";
    Writer->JoinSet(SetName);
    TransformReader->JoinSet(SetName);
    Reader->RunsAfterSystem(SetName);

    const CWorld::FStageSchedule Stage = SystemSchedule::OrderStage({ Reader, Writer, TransformReader }, EUpdateStage::PrePhysics);
    ASSERT_EQ(Stage.Systems.Num(), 3);

    const int32 ReaderIndex = Stage.Systems.Find(Reader);
    EXPECT_EQ(ReaderIndex, 2) << "a system ordered after a set runs after every member";
    EXPECT_TRUE(Stage.MustPrecede(Stage.Systems.Find(Writer), ReaderIndex));
    EXPECT_TRUE(Stage.MustPrecede(Stage.Systems.Find(TransformReader), ReaderIndex));
}

TEST(EntitySystem, AnOrderNameNoSystemHasIsWarnedAboutOnce)
{
    FCreationGate Gate;

    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CEntitySystem* System = AddSystem<CEntitySystemTest>(World);
    System->RunsAfterSystem("SEntitySystemRenamedAway");
    System->RunsAfter<CEntitySystemReaderTest>();

    Logging::ClearLogQueue();
    FWorldTestAccess::RebuildSystemSchedule(*World);
    EXPECT_EQ(CountLoggedMessages(ELogLevel::Warn, "SEntitySystemRenamedAway"), 1) << "a name no system has orders nothing, so it must not pass silently";
    EXPECT_EQ(CountLoggedMessages(ELogLevel::Warn, "CEntitySystemReaderTest"), 0) << "a real system class is a valid target even with no instance in this world";

    Logging::ClearLogQueue();
    FWorldTestAccess::RebuildSystemSchedule(*World);
    EXPECT_EQ(CountLoggedMessages(ELogLevel::Warn, "SEntitySystemRenamedAway"), 0) << "a rebuild must not restate a warning already given";
}

TEST(EntitySystem, TheFullScheduleListsIdleSystemsInDeclaredOrder)
{
    FCreationGate Gate;

    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CEntitySystem* Writer = AddSystem<CEntitySystemTest>(World);
    AddSystem<CEntitySystemReaderTest>(World);
    Writer->RunsAfter<CEntitySystemReaderTest>();
    FWorldTestAccess::RebuildSystemSchedule(*World);

    TVector<FSystemScheduleEntry> Live;
    World->GetSystemSchedule(Live);
    EXPECT_TRUE(Live.IsEmpty()) << "nothing has ticked, so no system has work to batch yet";

    TVector<FSystemScheduleEntry> All;
    World->GetSystemSchedule(All, true);
    auto FindPrePhysics = [&All](const CClass* Class) -> const FSystemScheduleEntry*
    {
        for (const FSystemScheduleEntry& Entry : All)
        {
            if (Entry.Name == Class->GetName() && Entry.Stage == (uint8)EUpdateStage::PrePhysics)
            {
                return &Entry;
            }
        }
        return nullptr;
    };
    const FSystemScheduleEntry* WriterEntry = FindPrePhysics(CEntitySystemTest::StaticClass());
    const FSystemScheduleEntry* ReaderEntry = FindPrePhysics(CEntitySystemReaderTest::StaticClass());
    ASSERT_NE(WriterEntry, nullptr);
    ASSERT_NE(ReaderEntry, nullptr);
    EXPECT_FALSE(WriterEntry->bHasWork || ReaderEntry->bHasWork);
    EXPECT_LT(ReaderEntry->Order, WriterEntry->Order) << "an idle system keeps its declared place, ahead of the system that runs after it";
}

TEST(EntitySystem, TeardownOnlyRunsForASystemThatStarted)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CEntitySystem>> Systems;
    EntitySystems::CreateMissing(*SentinelWorld, AllButTestSystems(), Systems);

    CEntitySystemTest* Created = FindTestSystem(Systems);
    ASSERT_NE(Created, nullptr);

    EntitySystems::DestroyAll(NoContext(), Systems);

    EXPECT_EQ(Created->TeardownCount, 0) << "a system that never started must not be torn down";
}

TEST(EntitySystem, ConfigureDeclaresStagesAndAccess)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CEntitySystem>> Systems;
    EntitySystems::CreateMissing(*SentinelWorld, AllButTestSystems(), Systems);

    CEntitySystemTest* Created = FindTestSystem(Systems);
    ASSERT_NE(Created, nullptr) << "a system class that is not disabled was not created";

    EXPECT_EQ(Created->GetOwningWorldForTest(), SentinelWorld) << "the owning world is set before Configure runs";
    EXPECT_EQ(Created->ConfigureCount, 1);

    EXPECT_TRUE(Created->RunsInStage(EUpdateStage::PrePhysics));
    EXPECT_TRUE(Created->RunsInStage(EUpdateStage::FrameEnd));
    EXPECT_FALSE(Created->RunsInStage(EUpdateStage::PostPhysics));
    EXPECT_TRUE(Created->GetRunsAfter().IsEmpty() && Created->GetRunsBefore().IsEmpty()) << "nothing orders a system that declares no dependency";

    // The typed declaration and the name keyed one a script uses must reach the same set.
    const FSystemAccess& Access = Created->GetAccess();
    EXPECT_FALSE(Access.bExclusive) << "a system that declared access must not fall back to exclusive";
    EXPECT_TRUE(Access.DeclaresWrite((uint32)ECS::GetComponentTypeID<STransformComponent>()));
    EXPECT_TRUE(Access.DeclaresRead((uint32)ECS::GetComponentTypeID<SStaticMeshComponent>()));
    EXPECT_FALSE(Access.DeclaresWrite((uint32)ECS::GetComponentTypeID<SStaticMeshComponent>()));

    // Without one per declared type the lazy assure rehashes the shared pool map inside a parallel batch.
    EXPECT_EQ(Access.Pools.Num(), 2) << "a name keyed declaration must carry its pool too";

    EntitySystems::DestroyAll(NoContext(), Systems);
}

TEST(EntitySystem, AnExclusiveSystemRunsAlone)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CEntitySystem>> Systems;
    EntitySystems::CreateMissing(*SentinelWorld, AllButTestSystems(), Systems);

    CEntitySystem* Exclusive = EntitySystems::Find(Systems, CEntitySystemExclusiveTest::StaticClass());
    ASSERT_NE(Exclusive, nullptr);

    EXPECT_TRUE(Exclusive->GetAccess().bExclusive) << "an exclusive system conflicts with every other";
    EXPECT_TRUE(FSystemAccess::Conflicts(Exclusive->GetAccess(), FindTestSystem(Systems)->GetAccess()));

    EntitySystems::DestroyAll(NoContext(), Systems);
}

TEST(EntitySystem, CreateMissingIsIdempotent)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CEntitySystem>> Systems;
    const THashSet<FName> Disabled = AllButTestSystems();

    EXPECT_EQ(EntitySystems::CreateMissing(*SentinelWorld, Disabled, Systems), 2);
    const int32 CountAfterFirst = Systems.Num();

    CEntitySystemTest* Created = FindTestSystem(Systems);
    ASSERT_NE(Created, nullptr);

    EXPECT_EQ(EntitySystems::CreateMissing(*SentinelWorld, Disabled, Systems), 0)
        << "a second pass must not duplicate a system that already exists";
    EXPECT_EQ(Systems.Num(), CountAfterFirst);
    EXPECT_EQ(Created->ConfigureCount, 1) << "an existing system must not be configured twice";

    EntitySystems::DestroyAll(NoContext(), Systems);
}

TEST(EntitySystem, StartupRunsOnceAndTeardownFollows)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CEntitySystem>> Systems;
    EntitySystems::CreateMissing(*SentinelWorld, AllButTestSystems(), Systems);

    CEntitySystemTest* Created = FindTestSystem(Systems);
    ASSERT_NE(Created, nullptr);
    EXPECT_EQ(Created->StartupCount, 0) << "creating a system must not start it";

    EntitySystems::StartupPending(NoContext(), Systems);
    EntitySystems::StartupPending(NoContext(), Systems);
    EXPECT_EQ(Created->StartupCount, 1) << "a system already started must not start again";

    EntitySystems::DestroyAll(NoContext(), Systems);

    EXPECT_EQ(Created->TeardownCount, 1);
    EXPECT_EQ(Created->GetOwningWorldForTest(), nullptr) << "teardown must unlink the world it no longer belongs to";
    EXPECT_TRUE(Systems.IsEmpty());
}

TEST(EntitySystem, DropDisabledRemovesOnlyTheNamedSystem)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CEntitySystem>> Systems;
    EntitySystems::CreateMissing(*SentinelWorld, AllButTestSystems(), Systems);

    EntitySystems::StartupPending(NoContext(), Systems);

    CEntitySystemTest* Created = FindTestSystem(Systems);
    ASSERT_NE(Created, nullptr);

    THashSet<FName> Disabled;
    Disabled.Add(CEntitySystemTest::StaticClass()->GetName());
    EntitySystems::DropDisabled(NoContext(), Disabled, Systems);

    EXPECT_EQ(FindTestSystem(Systems), nullptr);
    EXPECT_EQ(Created->TeardownCount, 1) << "a disabled system tears down rather than being dropped";
    EXPECT_NE(EntitySystems::Find(Systems, CEntitySystemExclusiveTest::StaticClass()), nullptr);

    EntitySystems::DestroyAll(NoContext(), Systems);
}

TEST(EntitySystem, DropScriptedLeavesNativeSystemsAlone)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CEntitySystem>> Systems;
    EntitySystems::CreateMissing(*SentinelWorld, AllButTestSystems(), Systems);

    const int32 Before = Systems.Num();
    ASSERT_GT(Before, 0u);

    // Nothing here is backed by a script class, so a reload rebuild must not disturb the native ones.
    EntitySystems::DropScripted(NoContext(), Systems);

    EXPECT_EQ(Systems.Num(), Before);
    EXPECT_NE(FindTestSystem(Systems), nullptr);

    EntitySystems::DestroyAll(NoContext(), Systems);
}

// Every wrapper below forwards a signal that lives in the registry, so a deduced value would drop the connect.
static_assert(std::is_reference_v<decltype(std::declval<CWorld&>().OnConstruct<SStaticMeshComponent>())>,
    "CWorld::OnConstruct must hand back the registry's signal, not a copy of it.");
static_assert(std::is_reference_v<decltype(std::declval<CWorld&>().OnDestroy<SStaticMeshComponent>())>,
    "CWorld::OnDestroy must hand back the registry's signal, not a copy of it.");
static_assert(std::is_reference_v<decltype(std::declval<CWorld&>().OnUpdate<SStaticMeshComponent>())>,
    "CWorld::OnUpdate must hand back the registry's signal, not a copy of it.");
static_assert(std::is_reference_v<decltype(std::declval<CWorld&>().OnEntityConstruct())>,
    "CWorld::OnEntityConstruct must hand back the registry's signal, not a copy of it.");
static_assert(std::is_reference_v<decltype(std::declval<CWorld&>().OnEntityDestroy())>,
    "CWorld::OnEntityDestroy must hand back the registry's signal, not a copy of it.");
