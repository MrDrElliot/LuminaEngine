#include <gtest/gtest.h>

#include "World/ECS/Registry.h"

using namespace Lumina;

namespace ECSViewFilterGrowthTestsInternal
{
    struct FFilterDriver { int32 Value = 0; };
    struct FFilterSecond { int32 Value = 0; };
    struct FFilterExcluded {};
    struct FFilterRequired {};
    struct FFilterGroupA { int32 Value = 0; };
    struct FFilterGroupB { int32 Value = 0; };

    // Seed sits on sparse page 0 and Target and Trigger on page 1, so an emplace onto Target grows a pool that only held Seed.
    struct FPagedEntities
    {
        ECS::FEntity Seed = ECS::NullEntity;
        ECS::FEntity Target = ECS::NullEntity;
        ECS::FEntity Trigger = ECS::NullEntity;
    };

    FPagedEntities MakePagedEntities(ECS::FRegistry& Registry)
    {
        FPagedEntities Out;
        Out.Seed = Registry.Create();
        while (Out.Target == ECS::NullEntity)
        {
            const ECS::FEntity Entity = Registry.Create();
            if (Entity.GetIndex() == ECS::FSparseSet::SparsePageSize)
            {
                Out.Target = Entity;
            }
        }
        Out.Trigger = Registry.Create();
        return Out;
    }

    // Trigger is emplaced last, so a backward walk reaches it before Target.
    FPagedEntities MakeDrivenScene(ECS::FRegistry& Registry)
    {
        const FPagedEntities Scene = MakePagedEntities(Registry);
        Registry.Emplace<FFilterExcluded>(Scene.Seed);
        Registry.Emplace<FFilterDriver>(Scene.Target);
        Registry.Emplace<FFilterDriver>(Scene.Trigger);
        return Scene;
    }
}

using namespace ECSViewFilterGrowthTestsInternal;

TEST(ECSViewFilterGrowth, RangeForSeesAnExcludeThatGrewItsPoolMidWalk)
{
    ECS::FRegistry Registry;
    const FPagedEntities Scene = MakeDrivenScene(Registry);

    bool bVisitedTarget = false;
    for (ECS::FEntity Entity : Registry.View<FFilterDriver>(ECS::TExclude<FFilterExcluded>{}))
    {
        if (Entity == Scene.Trigger)
        {
            Registry.Emplace<FFilterExcluded>(Scene.Target);
        }
        bVisitedTarget |= Entity == Scene.Target;
    }
    EXPECT_FALSE(bVisitedTarget);
}

TEST(ECSViewFilterGrowth, EachSeesAnExcludeThatGrewItsPoolMidWalk)
{
    ECS::FRegistry Registry;
    const FPagedEntities Scene = MakeDrivenScene(Registry);

    bool bVisitedTarget = false;
    const auto View = Registry.View<FFilterDriver>(ECS::TExclude<FFilterExcluded>{});
    for (auto [Entity, Driver] : View.Each())
    {
        if (Entity == Scene.Trigger)
        {
            Registry.Emplace<FFilterExcluded>(Scene.Target);
        }
        bVisitedTarget |= Entity == Scene.Target;
    }
    EXPECT_FALSE(bVisitedTarget);
}

TEST(ECSViewFilterGrowth, DirectScanSeesAnExcludeThatGrewItsPoolMidWalk)
{
    ECS::FRegistry Registry;
    const FPagedEntities Scene = MakeDrivenScene(Registry);

    bool bVisitedTarget = false;
    Registry.View<const FFilterDriver>(ECS::TExclude<FFilterExcluded>{}).ForEach([&](ECS::FEntity Entity, const FFilterDriver&)
    {
        if (Entity == Scene.Trigger)
        {
            Registry.Emplace<FFilterExcluded>(Scene.Target);
        }
        bVisitedTarget |= Entity == Scene.Target;
    });
    EXPECT_FALSE(bVisitedTarget);
}

TEST(ECSViewFilterGrowth, ForEachEntitySeesAnExcludeThatGrewItsPoolMidWalk)
{
    ECS::FRegistry Registry;
    const FPagedEntities Scene = MakeDrivenScene(Registry);

    bool bVisitedTarget = false;
    Registry.View<FFilterDriver>(ECS::TExclude<FFilterExcluded>{}).ForEachEntity([&](ECS::FEntity Entity)
    {
        if (Entity == Scene.Trigger)
        {
            Registry.Emplace<FFilterExcluded>(Scene.Target);
        }
        bVisitedTarget |= Entity == Scene.Target;
    });
    EXPECT_FALSE(bVisitedTarget);
}

TEST(ECSViewFilterGrowth, WithSeesARequiredComponentAddedOnANewPageMidWalk)
{
    ECS::FRegistry Registry;
    const FPagedEntities Scene = MakePagedEntities(Registry);
    Registry.Emplace<FFilterRequired>(Scene.Seed);
    Registry.Emplace<FFilterDriver>(Scene.Target);
    Registry.Emplace<FFilterDriver>(Scene.Seed);

    // Seed is the only holder, so its pool spans page 0 alone until the walk adds Target on page 1.
    bool bVisitedTarget = false;
    Registry.View<ECS::Read<FFilterDriver>, ECS::With<FFilterRequired>>().ForEach([&](ECS::FEntity Entity, const FFilterDriver&)
    {
        if (Entity == Scene.Seed)
        {
            Registry.Emplace<FFilterRequired>(Scene.Target);
        }
        bVisitedTarget |= Entity == Scene.Target;
    });
    EXPECT_TRUE(bVisitedTarget);
}

TEST(ECSViewFilterGrowth, AnExcludedPoolThatStartsEmptyStillFilters)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Target = Registry.Create();
    const ECS::FEntity Trigger = Registry.Create();
    Registry.Emplace<FFilterDriver>(Target);
    Registry.Emplace<FFilterSecond>(Target);
    Registry.Emplace<FFilterDriver>(Trigger);
    Registry.Emplace<FFilterSecond>(Trigger);

    bool bVisitedTarget = false;
    Registry.View<FFilterDriver, FFilterSecond>(ECS::TExclude<FFilterExcluded>{}).ForEach([&](ECS::FEntity Entity, FFilterDriver&, FFilterSecond&)
    {
        if (Entity == Trigger)
        {
            Registry.Emplace<FFilterExcluded>(Target);
        }
        bVisitedTarget |= Entity == Target;
    });
    EXPECT_FALSE(bVisitedTarget);
}

TEST(ECSViewFilterGrowth, AClearedExcludedPoolStillFiltersSingleIncludeWalks)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Target = Registry.Create();
    const ECS::FEntity Trigger = Registry.Create();
    Registry.Emplace<FFilterExcluded>(Target);
    Registry.Remove<FFilterExcluded>(Target);
    Registry.Emplace<FFilterDriver>(Target);
    Registry.Emplace<FFilterDriver>(Trigger);

    bool bVisitedTarget = false;
    Registry.View<FFilterDriver>(ECS::TExclude<FFilterExcluded>{}).ForEachEntity([&](ECS::FEntity Entity)
    {
        if (Entity == Trigger)
        {
            Registry.Emplace<FFilterExcluded>(Target);
        }
        bVisitedTarget |= Entity == Target;
    });
    EXPECT_FALSE(bVisitedTarget);
}

TEST(ECSViewFilterGrowth, GroupedWalkSeesAnExcludeThatGrewItsPoolMidWalk)
{
    ECS::FRegistry Registry;
    Registry.DeclareGroup<FFilterGroupA, FFilterGroupB>();
    const FPagedEntities Scene = MakePagedEntities(Registry);
    Registry.Emplace<FFilterExcluded>(Scene.Seed);
    for (const ECS::FEntity Entity : { Scene.Target, Scene.Trigger })
    {
        Registry.Emplace<FFilterGroupA>(Entity);
        Registry.Emplace<FFilterGroupB>(Entity);
    }

    const auto View = Registry.View<FFilterGroupA, FFilterGroupB>(ECS::TExclude<FFilterExcluded>{});
    ASSERT_TRUE(View.IsGrouped());

    bool bVisitedTarget = false;
    View.ForEach([&](ECS::FEntity Entity, FFilterGroupA&, FFilterGroupB&)
    {
        if (Entity == Scene.Trigger)
        {
            Registry.Emplace<FFilterExcluded>(Scene.Target);
        }
        bVisitedTarget |= Entity == Scene.Target;
    });
    EXPECT_FALSE(bVisitedTarget);
}
