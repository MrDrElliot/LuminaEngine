#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Core/Object/ObjectCore.h"
#include "Scripting/ScriptableTest.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Systems/EntitySystem.h"
#include "World/World.h"

using namespace Lumina;

namespace SystemParamTestsInternal
{
    template<typename T>
    uint32 IdOf()
    {
        return static_cast<uint32>(ECS::GetComponentTypeID<T>());
    }
}

using namespace SystemParamTestsInternal;

TEST(SystemParams, MembersDeclareTheirAccessByExisting)
{
    TStrongObjectPtr<CSystemParamTest> System(NewObject<CSystemParamTest>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    System->ConfigureSystem();

    const FSystemAccess& Access = System->GetAccess();
    EXPECT_TRUE(Algo::Contains(Access.Writes, IdOf<STransformComponent>()));
    EXPECT_TRUE(Algo::Contains(Access.Reads, IdOf<SNameComponent>()));
    EXPECT_TRUE(Algo::Contains(Access.TrackedPools, ECS::GetComponentTypeID<STransformComponent>()));
    EXPECT_TRUE(Algo::Contains(Access.SentEvents, IdOf<FSystemParamTestEvent>()));
    EXPECT_TRUE(Algo::Contains(Access.Reads, IdOf<FSystemParamTestEvent>()));
    EXPECT_TRUE(Algo::Contains(Access.Writes, IdOf<FSystemParamTestState>()));
    EXPECT_FALSE(Algo::Contains(Access.Pools, ECS::GetComponentTypeID<FSystemParamTestState>())) << "a resource never gets a pool";
    EXPECT_FALSE(Algo::Contains(Access.Reads, IdOf<FSystemParamTestMarker>())) << "With tests membership without reading";
    EXPECT_FALSE(Algo::Contains(Access.Writes, IdOf<FSystemParamTestMarker>()));
    EXPECT_TRUE(Algo::Contains(Access.Pools, ECS::GetComponentTypeID<FSystemParamTestMarker>())) << "With's pool is made up front, never by a worker";

    bool bNameReadIsScoped = false;
    for (const FComponentAccess& Entry : Access.ComponentAccesses)
    {
        if (Entry.Id == IdOf<SNameComponent>() && Entry.Membership != Constants::kIndexNone
            && Algo::Contains(Access.Memberships[Entry.Membership].With, IdOf<FSystemParamTestMarker>()))
        {
            bNameReadIsScoped = true;
        }
    }
    EXPECT_TRUE(bNameReadIsScoped) << "a query's accesses carry its membership, With included";

    for (const FComponentAccess& Entry : Access.ComponentAccesses)
    {
        if (Entry.Id == IdOf<STransformComponent>())
        {
            EXPECT_EQ(Entry.Membership, Constants::kIndexNone) << "a transform reaches its parents, so no filter scopes it";
        }
    }
    EXPECT_FALSE(Access.bExclusive);
}

TEST(SystemParams, ALookupDeclaresItsAccessAndNeverCountsAsWork)
{
    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    TStrongObjectPtr<CSystemParamTest> System(NewObject<CSystemParamTest>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    System->SetOwningWorld(World.Get());
    System->ConfigureSystem();

    const FSystemAccess& Access = System->GetAccess();
    EXPECT_TRUE(Access.DeclaresWrite(IdOf<SVisibilityComponent>()));
    EXPECT_TRUE(Access.DeclaresRead(IdOf<SEntityGuidComponent>()));
    EXPECT_FALSE(Access.DeclaresWrite(IdOf<SEntityGuidComponent>()));

    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SVisibilityComponent>(Entity);
    EXPECT_FALSE(System->HasWork(SSystemContext())) << "only the queries and readers decide whether there is work";

    EXPECT_TRUE(System->Others.Contains<SVisibilityComponent>(Entity));
    EXPECT_FALSE(System->Others.Contains<SEntityGuidComponent>(Entity));
    EXPECT_EQ(System->Others.TryGet<SEntityGuidComponent>(Entity), nullptr);

    Registry.TrackChanges<SVisibilityComponent>();
    const uint32 Since = ECS::FSparseSet::AdvanceChangeTick();
    const ECS::FSparseSet* Pool = Registry.FindStorage(ECS::GetComponentTypeID<SVisibilityComponent>());
    EXPECT_NE(System->Others.TryRead<SVisibilityComponent>(Entity), nullptr);
    EXPECT_FALSE(Pool->HasChangedSince(Entity, Since)) << "TryRead leaves the component unmarked";
    (void)System->Others.Get<SVisibilityComponent>(Entity);
    EXPECT_TRUE(Pool->HasChangedSince(Entity, Since));
}

TEST(SystemParams, AQueryBuiltOutsideTheSystemNeverJoinsIt)
{
    TStrongObjectPtr<CSystemParamTest> System(NewObject<CSystemParamTest>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    ECS::TQuery<ECS::Write<SDisabledTag>> Stray;
    System->ConfigureSystem();

    EXPECT_FALSE(Algo::Contains(System->GetAccess().Writes, IdOf<SDisabledTag>()));
}

// Bevy's Res and ResMut change detection, measured from the end of the system's last run.
TEST(SystemParams, AResourceReportsChangesSinceTheSystemsLastRun)
{
    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    TStrongObjectPtr<CSystemParamTest> System(NewObject<CSystemParamTest>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    System->SetOwningWorld(World.Get());
    System->ConfigureSystem();

    EXPECT_TRUE(System->State.IsAdded()) << "binding creates the resource, which is new to the first run";
    System->CompleteParamRuns();
    EXPECT_FALSE(System->State.IsAdded());
    EXPECT_FALSE(System->State.IsChanged());

    EXPECT_EQ(System->State.Read().Value, 0);
    EXPECT_FALSE(System->State.SetIfChanged(&FSystemParamTestState::Value, 0));
    EXPECT_FALSE(System->State.IsChanged()) << "a read, or a write of the value already there, is no change";

    System->State->Value = 3;
    EXPECT_TRUE(System->State.IsChanged());
    System->CompleteParamRuns();
    EXPECT_FALSE(System->State.IsChanged()) << "the next run does not see its own last write";

    World->GetEntityRegistry().Ctx().MarkChanged<FSystemParamTestState>();
    EXPECT_TRUE(System->State.IsChanged()) << "a raw writer outside any system stamps by hand";
}

TEST(SystemParams, RunIfGatesTheSystemOnEveryCondition)
{
    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    TStrongObjectPtr<CEntitySystemTest> System(NewObject<CEntitySystemTest>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    System->SetOwningWorld(World.Get());
    System->ConfigureSystem();
    World->GetEntityRegistry().Ctx().Emplace<FSystemParamTestState>();

    const SSystemContext Context;
    EXPECT_TRUE(System->ShouldRun(Context)) << "no condition leaves only HasWork";

    System->RunIf(RunConditions::ResourceChanged<FSystemParamTestState>());
    EXPECT_TRUE(System->ShouldRun(Context)) << "a resource made since the last run counts as changed";
    System->CompleteParamRuns();
    EXPECT_FALSE(System->ShouldRun(Context));
    EXPECT_FALSE(System->ShouldRun(Context)) << "asking twice without a run changes nothing";

    World->GetEntityRegistry().Ctx().MarkChanged<FSystemParamTestState>();
    EXPECT_TRUE(System->ShouldRun(Context));

    const FRunConditionContext Probe{ World->GetEntityRegistry(), 0 };
    const FRunCondition Yes = [](const FRunConditionContext&) { return true; };
    const FRunCondition No  = [](const FRunConditionContext&) { return false; };
    EXPECT_FALSE(RunConditions::Not(Yes)(Probe));
    EXPECT_FALSE(RunConditions::And(Yes, No)(Probe));
    EXPECT_TRUE(RunConditions::Or(No, Yes)(Probe));
    EXPECT_TRUE(RunConditions::ResourceExists<FSystemParamTestState>()(Probe));
}
