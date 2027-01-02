#include <gtest/gtest.h>

#include <random>

#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/TransformUtils.h"
#include "World/Subsystems/WorldSettings.h"

#include "Components/NetworkComponent.h"
#include "Net/NetReplicationGraph.h"

using namespace Lumina;

namespace
{
    // A second later each time, so nothing waits for its rate.
    void ReadWorld(ECS::FRegistry& Registry, const SDefaultWorldSettings& Settings, FNetRecords& Records)
    {
        NetGraph::UpdateRecords(Registry, Settings, Records, Records.ReadAt + 1.0);
    }

    ECS::FEntity MakeNetworked(ECS::FRegistry& Registry, uint32 NetGuid, const FVector3& At, uint32 OwnerConn = 0)
    {
        const ECS::FEntity Entity = Registry.Create();
        SNetworkComponent& Net = Registry.Emplace<SNetworkComponent>(Entity);
        Net.NetGUID            = SNetGUID{ NetGuid };
        Net.OwningConnectionId = OwnerConn;
        Registry.Emplace<STransformComponent>(Entity).Transform = FTransform(At);
        return Entity;
    }

    SDefaultWorldSettings SmallWorld()
    {
        SDefaultWorldSettings Settings;
        Settings.WorldHalfExtent = 128.0f;
        Settings.GridCellSize    = 64.0f;
        return Settings;
    }

    // Everything a send reads of a record has to be where its group and the lists of groups say it is.
    void ExpectFiledRight(const FNetRecords& Records)
    {
        int32 Filed = 0;
        for (uint32 Index = 0; Index < static_cast<uint32>(Records.Groups.Num()); ++Index)
        {
            const FNetGroup& Group = Records.Groups[Index];
            Filed += Group.Members.Num();
            int32 Heads = 0;
            for (int32 Row = 0; Row < Group.Members.Num(); ++Row)
            {
                const FNetGroup::FMember& Member = Group.Members[Row];
                EXPECT_TRUE(Row == 0 || Group.Members[Row - 1].Guid < Member.Guid);
                EXPECT_EQ(Records[Member.Record].Group, Index);
                EXPECT_EQ(Records[Member.Record].Guid, Member.Guid);
                Heads += Records[Member.Record].Carrier == FNetRecords::None ? 1 : 0;
            }
            EXPECT_EQ(Group.Heads, Heads);
            if (Group.Members.IsEmpty())
            {
                continue;
            }
            const FNetAudience& Audience = Group.Audience;
            const TVector<uint32>* Listed = Audience.bOwnerOnly ? Records.Private.Find(Audience.Owner) : &Records.Grid.Cells[Group.Plot.Cell].Groups;
            ASSERT_NE(Listed, nullptr);
            EXPECT_TRUE(Listed->Contains(Index));
            EXPECT_EQ(Records.Everywhere.Contains(Index), Audience.Reach != ENetReach::Nearby && !Audience.bOwnerOnly);
        }

        for (uint32 Slot = 0; Slot < static_cast<uint32>(Records.Slots.Num()); ++Slot)
        {
            const FNetRecord& Record = Records[Slot];
            if (Record.Entity == ECS::NullEntity || Record.Guid == 0)
            {
                EXPECT_EQ(Record.Group, FNetRecords::None);
                continue;
            }
            EXPECT_EQ(Records.SlotOf(Record.Entity), Slot);
            ASSERT_NE(Record.Group, FNetRecords::None);
            const FNetGroup& Group = Records.Groups[Record.Group];
            if (Record.Carrier != FNetRecords::None)
            {
                EXPECT_EQ(Record.Group, Records[Record.Carrier].Group);
                EXPECT_EQ(Records[Record.Carrier].Entity, Record.Decider);
                EXPECT_EQ(Records[Record.Carrier].Carried[Record.CarriedRow], Slot);
                continue;
            }
            const FVector3 At = Records.Grid.Inside(Record.WorldPos);
            EXPECT_LE(Math::Abs(At.x - Group.Center.x), Group.HalfSize * 1.07f);
            EXPECT_LE(Math::Abs(At.z - Group.Center.z), Group.HalfSize * 1.07f);
            EXPECT_EQ(Group.Audience.Layers, Record.Layers);
            EXPECT_EQ(Group.Audience.bOwnerOnly, (Record.Flags & NETREC_OwnerOnly) != 0);
            EXPECT_EQ(Group.Audience.Hidden == Slot, (Record.Flags & NETREC_Hidden) != 0);
        }
        for (const FNetRecord& Record : Records.Slots) { Filed += Record.Entity != ECS::NullEntity && Record.Guid == 0 ? 1 : 0; }
        EXPECT_EQ(Filed, static_cast<int32>(Records.Num()));
    }
}

TEST(NetReplicationGraph, EachRecordIsFiledWithWhatStandsAroundIt)
{
    ECS::FRegistry Registry;
    FNetRecords Records;
    const SDefaultWorldSettings Settings = SmallWorld();

    // Four corners of the grid, each falling in a distinct cell.
    const ECS::FEntity Walker = MakeNetworked(Registry, 1, FVector3(-120.0f, 0.0f, -120.0f));
    MakeNetworked(Registry, 2, FVector3( 120.0f, 0.0f, -120.0f));
    MakeNetworked(Registry, 3, FVector3(-120.0f, 0.0f,  120.0f));
    MakeNetworked(Registry, 4, FVector3( 120.0f, 0.0f,  120.0f));

    ReadWorld(Registry, Settings, Records);
    ASSERT_EQ(Records.Grid.DimX, 4);
    ASSERT_EQ(Records.Grid.DimZ, 4);
    EXPECT_EQ(Records.Num(), 4u);
    ExpectFiledRight(Records);

    Registry.Get<ECS::Write<STransformComponent>>(Walker).Transform.SetLocation(FVector3(120.0f, 0.0f, 120.0f));
    ReadWorld(Registry, Settings, Records);
    ExpectFiledRight(Records);
    const FNetPlot Corner = Records.Grid.PlotAt(FVector3(120.0f, 0.0f, 120.0f));
    ASSERT_EQ(Records.Grid.Cells[Corner.Cell].Groups.Num(), 1);
    EXPECT_EQ(Records.Groups[Records.Grid.Cells[Corner.Cell].Groups[0]].Members.Num(), 2) << "it walked up to the other one";

    SDefaultWorldSettings Coarser = Settings;
    Coarser.GridCellSize = 128.0f;
    ReadWorld(Registry, Coarser, Records);
    ASSERT_EQ(Records.Grid.DimX, 2);
    ExpectFiledRight(Records);
}

TEST(NetReplicationGraph, ACrowdedTileSplitsAndMergesAgainOnceItThins)
{
    ECS::FRegistry Registry;
    FNetRecords Records;
    const SDefaultWorldSettings Settings = SmallWorld();
    TVector<ECS::FEntity> Crowd;
    for (uint32 Index = 0; Index < 100; ++Index)
    {
        Crowd.Add(MakeNetworked(Registry, NetGUID_DynamicStart + Index, FVector3(1.0f + 1.5f * static_cast<float>(Index % 10), 0.0f, 1.0f + 1.5f * static_cast<float>(Index / 10))));
    }
    ReadWorld(Registry, Settings, Records);
    ExpectFiledRight(Records);
    const TVector<uint32>& Groups = Records.Grid.Cells[Records.Grid.PlotAt(FVector3(1.0f, 0.0f, 1.0f)).Cell].Groups;
    const auto Standing = [&] { return Algo::CountIf(Groups, [&](uint32 Index) { return !Records.Groups[Index].Members.IsEmpty(); }); };
    EXPECT_EQ(Standing(), FNetGrid::PartsPerSide * FNetGrid::PartsPerSide);

    for (int32 Index = 20; Index < Crowd.Num(); ++Index) { Registry.Destroy(Crowd[Index]); }
    ReadWorld(Registry, Settings, Records);
    ExpectFiledRight(Records);
    EXPECT_EQ(Standing(), 1);

    NetGraph::ForgetTold(Records, Records.Tick, 0);
    EXPECT_EQ(Groups.Num(), 1) << "the empty ones go once everyone has heard";
}

TEST(NetReplicationGraph, TheGridWidensItsCellsPastMaxDim)
{
    SDefaultWorldSettings Settings;
    const float Half = 8192.0f;
    Settings.WorldHalfExtent = Half;
    Settings.GridCellSize    = 1.0f; // (2*Half)/1 = 16384 cells per axis, past FNetGrid::MaxDim

    FNetGrid Grid;
    EXPECT_TRUE(Grid.Fit(Settings));
    EXPECT_FALSE(Grid.Fit(Settings)) << "the same settings leave it alone";

    EXPECT_EQ(Grid.DimX, FNetGrid::MaxDim);
    EXPECT_EQ(Grid.DimZ, FNetGrid::MaxDim);
    EXPECT_GE(Grid.CellSize * static_cast<float>(FNetGrid::MaxDim), 2.0f * Half);
}

// Records kept from tick to tick have to say the same as ones read from scratch, whatever happened to the world in between.
TEST(NetReplicationGraph, KeptRecordsMatchFreshOnesThroughAnyChange)
{
    ECS::FRegistry Registry;
    ECS::Utils::PropagateTransforms(Registry);
    FNetRecords Kept;
    const SDefaultWorldSettings Settings = SmallWorld();
    std::mt19937 Rng(11);
    const auto Pick = [&](uint32 Below) { return static_cast<uint32>(Rng() % Below); };
    const auto Somewhere = [&] { return FVector3(static_cast<float>(Pick(240)) - 120.0f, 0.0f, static_cast<float>(Pick(240)) - 120.0f); };

    TVector<ECS::FEntity> Alive;
    uint32 NextGuid = NetGUID_DynamicStart;
    for (int32 Tick = 0; Tick < 400; ++Tick)
    {
        for (uint32 Change = Pick(6); Change > 0; --Change)
        {
            if (Alive.Num() < 40 || Pick(8) == 0)
            {
                Alive.Add(MakeNetworked(Registry, ++NextGuid, Somewhere(), Pick(4)));
                continue;
            }
            const int32 Index = static_cast<int32>(Pick(static_cast<uint32>(Alive.Num())));
            const ECS::FEntity Entity = Alive[Index];
            const bool bNetworked = Registry.HasAll<SNetworkComponent>(Entity);
            switch (Pick(16))
            {
            case 0: Registry.Destroy(Entity); Alive.RemoveAtSwap(Index); break;
            case 1:
            case 2: Registry.Get<ECS::Write<STransformComponent>>(Entity).Transform.SetLocation(Somewhere()); break;
            case 3: Registry.AttachChild(Entity, Alive[static_cast<int32>(Pick(static_cast<uint32>(Alive.Num())))]); break;
            case 4: Registry.DetachFromParent(Entity); break;
            case 5: if (bNetworked) { SNetworkComponent& Net = Registry.Get<ECS::Write<SNetworkComponent>>(Entity); Net.bReplicates = !Net.bReplicates; } break;
            case 6: if (bNetworked) { Registry.Get<ECS::Write<SNetworkComponent>>(Entity).OwningConnectionId = Pick(4); } break;
            case 7: if (bNetworked) { SNetworkComponent& Net = Registry.Get<ECS::Write<SNetworkComponent>>(Entity); Net.bAlwaysRelevant = !Net.bAlwaysRelevant; } break;
            case 8: if (bNetworked) { Registry.Remove<SNetworkComponent>(Entity); } else { Registry.Emplace<SNetworkComponent>(Entity).NetGUID = SNetGUID{ ++NextGuid }; } break;
            case 13: if (bNetworked) { SNetworkComponent& Net = Registry.Get<ECS::Write<SNetworkComponent>>(Entity); Net.bOnlyForOwner = !Net.bOnlyForOwner; } break;
            case 14: if (bNetworked) { Registry.Get<ECS::Write<SNetworkComponent>>(Entity).VisibilityLayers = 1u << Pick(3); } break;
            case 15: if (bNetworked) { NetGraph::SetVisibleTo(Registry, Entity, 1 + Pick(3), Pick(2) == 0); } break;
            case 11:
            case 12: if (bNetworked) { SNetworkComponent& Net = Registry.Get<ECS::Write<SNetworkComponent>>(Entity); Net.bInherited = !Net.bInherited; } break;
            case 9: if (Registry.HasAll<SSocketAttachmentComponent>(Entity)) { Registry.Remove<SSocketAttachmentComponent>(Entity); } else { Registry.Emplace<SSocketAttachmentComponent>(Entity); } break;
            case 10: if (Registry.HasAll<SCharacterControllerComponent>(Entity)) { Registry.Remove<SCharacterControllerComponent>(Entity); } else { Registry.Emplace<SCharacterControllerComponent>(Entity).LookInput.y = 30.0f; } break;
            }
        }
        if (Pick(3) == 0) { ECS::Utils::PropagateTransforms(Registry); }

        // Long gaps between updates outlive what the pools remember of their removals.
        if (Pick(4) != 0) { ReadWorld(Registry, Settings, Kept); }
        else              { Registry.RotateRemovals(); continue; }
        Registry.RotateRemovals();

        FNetRecords Fresh;
        ReadWorld(Registry, Settings, Fresh);
        if (Pick(2) == 0) { NetGraph::ForgetTold(Kept, Kept.Tick, 0); }
        ExpectFiledRight(Kept);
        ASSERT_EQ(Kept.Num(), Fresh.Num()) << "tick " << Tick;
        ASSERT_EQ(Kept.OwnerToRecord.Num(), Fresh.OwnerToRecord.Num()) << "tick " << Tick;
        for (const auto& [Owner, Slot] : Fresh.OwnerToRecord)
        {
            const uint32* Anchor = Kept.OwnerToRecord.Find(Owner);
            ASSERT_NE(Anchor, nullptr) << "tick " << Tick;
            EXPECT_EQ(Kept[*Anchor].Entity, Fresh[Slot].Entity) << "tick " << Tick;
        }
        for (const FNetRecord& Expected : Fresh.Slots)
        {
            const uint32 Slot = Kept.SlotOf(Expected.Entity);
            ASSERT_NE(Slot, FNetRecords::None) << "tick " << Tick;
            const FNetRecord& Record = Kept[Slot];
            EXPECT_EQ(Record.Guid, Expected.Guid);
            EXPECT_EQ(Record.OwnerConn, Expected.OwnerConn);
            EXPECT_EQ(Record.Flags, Expected.Flags) << "tick " << Tick;
            EXPECT_EQ(Record.Pitch, Expected.Pitch);
            EXPECT_LT(Math::Distance(Record.Pos, Expected.Pos), 0.001f) << "tick " << Tick;
            EXPECT_EQ(Record.Decider, Expected.Decider) << "tick " << Tick;
            EXPECT_EQ(Kept[Kept.CarrierOf(Slot)].Entity, Fresh[Fresh.CarrierOf(Fresh.SlotOf(Expected.Entity))].Entity) << "tick " << Tick;
            EXPECT_LT(Math::Distance(Kept.PlaceOf(Slot), Fresh.PlaceOf(Fresh.SlotOf(Expected.Entity))), 0.001f) << "tick " << Tick;
        }
        if (HasFailure()) { return; }
    }
}

TEST(NetReplicationGraph, OnlyWhatMovedCountsAsMoved)
{
    ECS::FRegistry Registry;
    FNetRecords Records;
    const SDefaultWorldSettings Settings = SmallWorld();
    const ECS::FEntity Cart = MakeNetworked(Registry, 1, FVector3(10.0f, 0.0f, 0.0f));
    const ECS::FEntity Rock = MakeNetworked(Registry, 2, FVector3(20.0f, 0.0f, 0.0f));
    ReadWorld(Registry, Settings, Records);
    const FNetChangeSeq CartBefore = Records[Records.SlotOf(Cart)].Seq;
    const FNetChangeSeq RockBefore = Records[Records.SlotOf(Rock)].Seq;

    Registry.Get<ECS::Write<STransformComponent>>(Cart).Transform.SetLocation(FVector3(12.0f, 0.0f, 0.0f));
    Registry.Get<ECS::Write<STransformComponent>>(Rock).Transform.SetLocation(FVector3(20.0f, 0.0f, 0.0f));
    ReadWorld(Registry, Settings, Records);
    EXPECT_NE(Records[Records.SlotOf(Cart)].Seq.Pose, CartBefore.Pose);
    EXPECT_EQ(Records[Records.SlotOf(Cart)].Seq.Scale, CartBefore.Scale);
    EXPECT_EQ(Records[Records.SlotOf(Rock)].Seq, RockBefore) << "written with where it already was";
}

TEST(NetReplicationGraph, MultiOwnedConnectionAnchorIsStableAcrossUnrelatedChurn)
{
    ECS::FRegistry Registry;
    constexpr uint32 OwnerConn = 7;
    const ECS::FEntity Churn = MakeNetworked(Registry, NetGUID_DynamicStart + 3, FVector3(0.0f));
    MakeNetworked(Registry, NetGUID_DynamicStart + 1, FVector3(0.0f), OwnerConn);
    MakeNetworked(Registry, NetGUID_DynamicStart + 2, FVector3(0.0f), OwnerConn);

    FNetRecords Records;
    ReadWorld(Registry, SDefaultWorldSettings{}, Records);

    const uint32* Rec = Records.OwnerToRecord.Find(OwnerConn);
    ASSERT_NE(Rec, nullptr);
    const uint32 AnchorGuid = Records[*Rec].Guid;

    // Swap-removing the front slot moves the last owned entity ahead of the other one.
    Registry.Destroy(Churn);

    ReadWorld(Registry, SDefaultWorldSettings{}, Records);
    Rec = Records.OwnerToRecord.Find(OwnerConn);
    ASSERT_NE(Rec, nullptr);
    EXPECT_EQ(Records[*Rec].Guid, AnchorGuid) << "the anchor must not flip with no change to either owned entity";
}

TEST(NetReplicationGraph, SingleOwnedEntityIsAlwaysItsConnectionsAnchor)
{
    ECS::FRegistry Registry;
    constexpr uint32 OwnerConn = 3;
    MakeNetworked(Registry, NetGUID_DynamicStart + 1, FVector3(0.0f), OwnerConn);

    FNetRecords Records;
    ReadWorld(Registry, SDefaultWorldSettings{}, Records);

    const uint32* Rec = Records.OwnerToRecord.Find(OwnerConn);
    ASSERT_NE(Rec, nullptr);
    EXPECT_EQ(Records[*Rec].Guid, NetGUID_DynamicStart + 1);
}

TEST(NetReplicationGraph, TierForDistanceSqBoundaries)
{
    SDefaultWorldSettings Settings;
    Settings.TierNearDistance = 30.0f;
    Settings.TierMidDistance  = 80.0f;
    Settings.AOILeaveRadius   = 150.0f;

    EXPECT_EQ(NetGraph::TierForDistanceSq(Settings.TierNearDistance * Settings.TierNearDistance, Settings), ENetLODTier::Near);
    EXPECT_EQ(NetGraph::TierForDistanceSq(Settings.TierNearDistance * Settings.TierNearDistance + 1.0f, Settings), ENetLODTier::Mid);
    EXPECT_EQ(NetGraph::TierForDistanceSq(Settings.TierMidDistance * Settings.TierMidDistance, Settings), ENetLODTier::Mid);
    EXPECT_EQ(NetGraph::TierForDistanceSq(Settings.TierMidDistance * Settings.TierMidDistance + 1.0f, Settings), ENetLODTier::Far);
    EXPECT_EQ(NetGraph::TierForDistanceSq(Settings.AOILeaveRadius * Settings.AOILeaveRadius, Settings), ENetLODTier::Far);
    EXPECT_EQ(NetGraph::TierForDistanceSq(Settings.AOILeaveRadius * Settings.AOILeaveRadius + 1.0f, Settings), ENetLODTier::Cull);
}
