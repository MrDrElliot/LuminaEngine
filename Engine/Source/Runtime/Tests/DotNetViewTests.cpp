#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "World/World.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/Component.h"

using namespace Lumina;

extern "C" void* LuminaSharp_QueryWalkBegin(void* Reuse, uint64 World, const void* const* IncludeOps, int NInc, uint32 WriteMask, const void* const* ExcludeOps, int NExc,
                                            const void* const* RequireOps, int NReq, const void* const* FilterOps, int NFilter, uint32 AddedMask, uint32 Since,
                                            int bSnapshot, void* OutWalk, void* OutProbes, int MaxProbes);
extern "C" void LuminaSharp_ViewEnd(void* StatePtr);

namespace DotNetViewTestsInternal
{
    struct FViewPosition
    {
        int32 Value = 0;
    };

    struct FViewVelocity
    {
        int32 Value = 0;
    };

    // The layouts QueryWalk.cs reads a walk through, kept here as its C# mirrors keep them.
    struct FWalkHeader
    {
        const uint32* Entities;
        const uint32* Generation;
        int32 Count;
        int32 DriverInclude;
        uint32 StampTick;
        uint32 SeenGeneration;
        int32 NumProbes;
        int32 NumExcludes;
        int32 NumRequires;
        int32 Pad;
    };

    struct FRowProbe
    {
        const ECS::FEntity* const* Pages;
        uint64 PageCount;
        uint8* const* PayloadPages;
        uint8* Packed;
        uint32* TickBase;
        const uint32* EpochSlot;
        uint32 ElementSize;
        uint32 PageShift;
        uint32 PageMask;
        uint32 TickStride;
        uint32 bPaged;
        uint32 Epoch;
    };
}

using namespace DotNetViewTestsInternal;

// Both filters changed is the only match, and each include's probe resolves a row to the entity's own payload and tick slot.
TEST(DotNetView, WriteTrackedFilteredQueryHandsOutEachRowsOwnSlots)
{
    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    Registry.TrackChanges<FViewPosition>();
    Registry.TrackChanges<FViewVelocity>();

    ECS::FEntity Entities[4];
    for (ECS::FEntity& Entity : Entities)
    {
        Entity = Registry.Create();
        Registry.Emplace<FViewPosition>(Entity);
        Registry.Emplace<FViewVelocity>(Entity);
    }
    const ECS::FEntity PositionOnly = Registry.Create();
    Registry.Emplace<FViewPosition>(PositionOnly);

    const uint32 Since = ECS::FSparseSet::AdvanceChangeTick();
    for (const ECS::FEntity Entity : { Entities[0], Entities[2], Entities[3], PositionOnly })
    {
        Registry.Get<ECS::Write<FViewPosition>>(Entity).Value = 1;
    }
    for (const ECS::FEntity Entity : { Entities[0], Entities[1], Entities[3] })
    {
        Registry.Get<ECS::Write<FViewVelocity>>(Entity).Value = 1;
    }

    const void* Ops[] = { &Meta::GetComponentOps<FViewPosition>(), &Meta::GetComponentOps<FViewVelocity>() };
    FWalkHeader Walk{};
    FRowProbe Probes[4]{};
    void* View = LuminaSharp_QueryWalkBegin(nullptr, reinterpret_cast<uint64>(World), Ops, 2, 0b11, nullptr, 0, nullptr, 0, Ops, 2, 0, Since, 1, &Walk, Probes, 4);
    ASSERT_NE(View, nullptr);

    ASSERT_EQ(Walk.Count, 2) << "only the rows whose position and velocity both changed match";
    ASSERT_EQ(Walk.NumProbes, 2);
    EXPECT_EQ(Walk.DriverInclude, -1) << "a filtered walk's entities are not any pool's dense array";
    EXPECT_NE(Walk.StampTick, 0u);

    ECS::FSparseSet* Pools[] = { Registry.FindStorage(ECS::GetComponentTypeID<FViewPosition>()), Registry.FindStorage(ECS::GetComponentTypeID<FViewVelocity>()) };
    for (int Row = 0; Row < Walk.Count; ++Row)
    {
        const ECS::FEntity Entity = static_cast<ECS::FEntity>(Walk.Entities[Row]);
        EXPECT_TRUE(Entity == Entities[0] || Entity == Entities[3]);
        for (int k = 0; k < 2; ++k)
        {
            const FRowProbe& Probe = Probes[k];
            const uint32 DenseIndex = Pools[k]->FindLiveDense(Entity);
            EXPECT_EQ(Probe.PayloadPages[DenseIndex >> Probe.PageShift] + static_cast<size_t>(DenseIndex & Probe.PageMask) * Probe.ElementSize, Pools[k]->GetRaw(Entity));
            EXPECT_EQ(Probe.TickBase + static_cast<size_t>(DenseIndex) * Probe.TickStride, Pools[k]->GetChangeTickData() + DenseIndex) << "a written include hands out the row's own change-tick slot";
        }
    }
    EXPECT_NE(Walk.Entities[0], Walk.Entities[1]);

    // A state handed back walks again, here unfiltered and in place over the smaller pool.
    FWalkHeader Again{};
    void* Reused = LuminaSharp_QueryWalkBegin(View, reinterpret_cast<uint64>(World), Ops, 2, 0, nullptr, 0, nullptr, 0, nullptr, 0, 0, 0, 0, &Again, Probes, 4);
    EXPECT_EQ(Reused, View);
    EXPECT_EQ(Again.Count, static_cast<int32>(Pools[1]->GetDenseSize()));
    EXPECT_EQ(Again.DriverInclude, 1);
    EXPECT_EQ(Again.Entities, reinterpret_cast<const uint32*>(Pools[1]->GetDenseData()));
    LuminaSharp_ViewEnd(Reused);
}
