#include <gtest/gtest.h>

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Components/NetworkComponent.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Networking/INetworkRuntime.h"
#include "SaveGame/WorldSaveState.h"
#include "Systems/NetworkSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/EntityGuidComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Subsystems/LevelStreamingSubsystem.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr uint32 kClient = 7;

    // Routes the streaming hooks to the plugin, as the module's runtime does, without opening a transport.
    struct FHookRuntime final : INetworkRuntime
    {
        void OnLevelInstantiated(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities) override
        {
            NetworkSystemInternal::OnLevelInstantiated(World, Instance, Entities);
        }
        void OnLevelUnloading(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities) override
        {
            NetworkSystemInternal::OnLevelUnloading(World, Instance, Entities);
        }
    };

    TStrongObjectPtr<CWorld> NewBareWorld()
    {
        TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
        World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());
        return World;
    }

    // A level with a networked crate, a networked cart whose wheel inherits its networking, a rock, and a host-only spawner.
    struct FLevelFile
    {
        TStrongObjectPtr<CWorld> World = NewBareWorld();

        FLevelFile()
        {
            Add(FVector3(1.0f, 0.0f, 0.0f), true, true);
            const ECS::FEntity Cart = Add(FVector3(2.0f, 0.0f, 0.0f), true, true);
            const ECS::FEntity Wheel = Add(FVector3(3.0f, 0.0f, 0.0f), false, true);
            Registry().AttachChild(Wheel, Cart);
            Add(FVector3(4.0f, 0.0f, 0.0f), false, false);
            Add(FVector3(5.0f, 0.0f, 0.0f), true, false);
            ECS::Utils::AssignMissingEntityGuids(Registry(), World->GetName().ToString().View());
        }

        ECS::FRegistry& Registry() const { return FWorldTestAccess::PendingRegistry(*World); }

        ECS::FEntity Add(const FVector3& Location, bool bNetworked, bool bOnClients) const
        {
            const ECS::FEntity Entity = Registry().Create();
            Registry().Emplace<STransformComponent>(Entity, FTransform(Location));
            if (bNetworked)
            {
                Registry().Emplace<SNetworkComponent>(Entity).bNetLoadOnClient = bOnClients;
            }
            return Entity;
        }
    };

    // One world of a session, the map already loaded and networking started.
    struct FPeer
    {
        FWorldContext Context;
        TStrongObjectPtr<CWorld> World = NewBareWorld();
        FNetWorldState* State = nullptr;
        CLevelStreamingSubsystem* Streaming = nullptr;
        ECS::FEntity Instance;

        FPeer(ENetMode Mode, const CWorld* Level)
        {
            RegisterPendingTypes();
            Context.NetMode = Mode;
            FWorldTestAccess::SetOwningContext(*World, &Context);
            FWorldTestAccess::SetWorldType(*World, EWorldType::Game);
            Registry().SetDestroyDescendantsWithParent(true);
            Streaming = Cast<CLevelStreamingSubsystem>(FWorldTestAccess::CreateSubsystem(*World, CLevelStreamingSubsystem::StaticClass()));

            // Placed the same way on both peers, as the map file would.
            Instance = Registry().Create();
            Registry().Emplace<STransformComponent>(Instance);
            SLevelInstanceComponent& Component = Registry().Emplace<SLevelInstanceComponent>(Instance);
            Component.Level = Level;
            Component.bLoadOnStart = false;
            SaveGame::RecordLevelEntities(Registry());

            State = &Registry().Ctx().Emplace<FNetWorldState>();
            State->Registry = &Registry();
            Registry().GetSignals<SNetworkComponent>().OnDestroy.Connect<&NetworkSystemInternal::OnNetworkComponentDestroyed>();
            NetworkSystemInternal::AdoptStableNetworkEntities(Registry(), *State, Mode != ENetMode::Client);
            State->bStableEntitiesAdopted = true;
        }

        ~FPeer()
        {
            FWorldTestAccess::DestroySubsystems(*World);
            FWorldTestAccess::SetOwningContext(*World, nullptr);
        }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }

        ECS::FEntity At(ECS::FEntity Of, const FVector3& Location) const
        {
            for (ECS::FEntity Entity : Streaming->GetLevelEntities(Of))
            {
                const STransformComponent* Transform = Registry().IsValid(Entity) ? Registry().TryGet<ECS::Read<STransformComponent>>(Entity) : nullptr;
                if (Transform != nullptr && Transform->Transform.GetLocation() == Location)
                {
                    return Entity;
                }
            }
            return ECS::NullEntity;
        }

        uint32 GuidAt(ECS::FEntity Of, const FVector3& Location) const
        {
            const ECS::FEntity Entity = At(Of, Location);
            const SNetworkComponent* Net = Entity.IsNull() ? nullptr : Registry().TryGet<ECS::Read<SNetworkComponent>>(Entity);
            return Net != nullptr ? Net->NetGUID.Value : 0u;
        }
    };

    // What the host queued for the client, applied there the way the client's network system would.
    void DeliverReliable(FPeer& Host, FPeer& Client)
    {
        FNetClientView& View = Host.State->ClientViews[kClient];
        TVector<uint8> Batch = Move(View.PendingReliable);
        Batch.Append(View.PendingRemovals);
        View.PendingReliable.Reset();
        View.PendingRemovals.Reset();
        Net::ForEachFramedMessage(Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), [&](const uint8* Msg, SIZE_T Size)
        {
            switch (static_cast<ENetMessage>(Msg[0]))
            {
            case ENetMessage::LoadSubLevel:   NetworkSystemInternal::ApplyLoadSubLevel(Client.World.Get(), Client.Registry(), *Client.State, Msg, Size); break;
            case ENetMessage::UnloadSubLevel: NetworkSystemInternal::ApplyUnloadSubLevel(Client.World.Get(), Client.Registry(), *Client.State, Msg, Size); break;
            case ENetMessage::DespawnEntity:  NetworkSystemInternal::ApplyDespawnEntity(Client.Registry(), *Client.State, Msg, Size); break;
            case ENetMessage::TearOffEntity:  NetworkSystemInternal::ApplyTearOff(Client.Registry(), nullptr, *Client.State, Msg, Size); break;
            default: break;
            }
        });

        // The client's queued loads run on its next update.
        Client.Streaming->OnUpdate(0.0f);
    }

    // The client has no transport here, so its report is written by hand.
    void ReportLevelReady(FPeer& Host, uint32 Base)
    {
        TVector<uint8> Ready;
        FNetArchive Writer(Ready);
        uint8 Type = static_cast<uint8>(ENetMessage::SubLevelReady);
        Writer << Type;
        WriteVarUInt(Writer, Base);
        NetworkSystemInternal::ApplySubLevelReady(Host.Registry(), *Host.State, kClient, Ready.GetData(), static_cast<SIZE_T>(Ready.Num()));
    }

    // A host with one joined client, both with the same map, joined by the reliable stream the host queues for that client.
    struct FSession
    {
        FHookRuntime Runtime;
        INetworkRuntime* Previous = nullptr;
        FLevelFile Level;
        FPeer Host{ ENetMode::ListenServer, Level.World.Get() };
        FPeer Client{ ENetMode::Client, Level.World.Get() };

        FSession()
        {
            Previous = SetNetworkRuntime(&Runtime);
            Host.State->ClientViews[kClient].bJoined = true;
        }

        ~FSession() { SetNetworkRuntime(Previous); }

        void Deliver() { DeliverReliable(Host, Client); }
        void ReportReady(uint32 Base) { ReportLevelReady(Host, Base); }
    };

    const FVector3 Crate(1.0f, 0.0f, 0.0f);
    const FVector3 Cart(2.0f, 0.0f, 0.0f);
    const FVector3 Wheel(3.0f, 0.0f, 0.0f);
    const FVector3 Rock(4.0f, 0.0f, 0.0f);
    const FVector3 Spawner(5.0f, 0.0f, 0.0f);
}

TEST(NetSubLevel, AClientStreamsInTheHostsLevelUnderTheSameIds)
{
    FSession Session;
    ASSERT_TRUE(Session.Host.Streaming->LoadLevel(Session.Host.Instance));
    ASSERT_EQ(Session.Host.State->SubLevels.Num(), 1);
    const uint32 Base = Session.Host.State->SubLevels[0].Base;

    const uint32 CrateGuid = Session.Host.GuidAt(Session.Host.Instance, Crate);
    EXPECT_GE(CrateGuid, Base);
    EXPECT_LT(CrateGuid, NetGUID_DynamicStart) << "a level's entities are stable, so neither peer spawns them";
    EXPECT_NE(Session.Host.GuidAt(Session.Host.Instance, Wheel), 0u) << "the wheel inherits the cart's networking";
    EXPECT_EQ(Session.Host.GuidAt(Session.Host.Instance, Spawner), 0u) << "a host-only entity is never numbered";
    EXPECT_FALSE(Session.Host.State->HoldsEntity(kClient, CrateGuid)) << "nothing of the level reaches a client before it has the level";

    EXPECT_FALSE(Session.Client.Streaming->LoadLevel(Session.Client.Instance)) << "a client streams only as the host does";
    Session.Deliver();
    ASSERT_EQ(Session.Client.Streaming->GetLevelState(Session.Client.Instance), ELevelState::Loaded);
    for (const FVector3& Spot : { Crate, Cart, Wheel })
    {
        const uint32 Guid = Session.Host.GuidAt(Session.Host.Instance, Spot);
        EXPECT_EQ(Session.Client.GuidAt(Session.Client.Instance, Spot), Guid);
        EXPECT_EQ(Session.Client.State->GuidTable.Find(SNetGUID{ Guid }), Session.Client.At(Session.Client.Instance, Spot));
    }
    EXPECT_FALSE(Session.Client.At(Session.Client.Instance, Rock).IsNull());
    EXPECT_TRUE(Session.Client.At(Session.Client.Instance, Spawner).IsNull()) << "what only the host runs is dropped, as with the map";

    Session.ReportReady(Base);
    EXPECT_TRUE(Session.Host.State->HoldsEntity(kClient, CrateGuid));
}

TEST(NetSubLevel, AnUnloadRetiresTheIdsWithoutADespawnForEach)
{
    FSession Session;
    Session.Host.Streaming->LoadLevel(Session.Host.Instance);
    Session.Deliver();
    const uint32 Base = Session.Host.State->SubLevels[0].Base;
    Session.ReportReady(Base);

    const uint32 CrateGuid = Session.Host.GuidAt(Session.Host.Instance, Crate);
    Session.Host.Streaming->UnloadLevel(Session.Host.Instance);
    EXPECT_TRUE(Session.Host.State->SubLevels.IsEmpty());
    EXPECT_EQ(Session.Host.State->GuidTable.Find(SNetGUID{ CrateGuid }), ECS::NullEntity);
    EXPECT_FALSE(Session.Host.State->HoldsEntity(kClient, CrateGuid));

    NetworkSystemInternal::ReplicateMapDespawns(*Session.Host.State);
    EXPECT_TRUE(Session.Host.State->ClientViews[kClient].PendingRemovals.IsEmpty());
    EXPECT_TRUE(Session.Host.State->MapRemovals.IsEmpty());

    Session.Deliver();
    EXPECT_EQ(Session.Client.Streaming->GetLevelState(Session.Client.Instance), ELevelState::Unloaded);
    EXPECT_TRUE(Session.Client.State->SubLevels.IsEmpty());

    // A reload is a new block, so nothing still in flight for the old ids can land on the new entities.
    Session.Host.Streaming->LoadLevel(Session.Host.Instance);
    Session.Deliver();
    EXPECT_GT(Session.Host.State->SubLevels[0].Base, Base);
    EXPECT_EQ(Session.Client.GuidAt(Session.Client.Instance, Crate), Session.Host.GuidAt(Session.Host.Instance, Crate));
}

TEST(NetSubLevel, AnEntityDestroyedBeforeAClientHasTheLevelIsDespawnedThereOnceItDoes)
{
    FSession Session;
    Session.Host.Streaming->LoadLevel(Session.Host.Instance);
    const uint32 CrateGuid = Session.Host.GuidAt(Session.Host.Instance, Crate);
    Session.Host.World->DestroyEntity(Session.Host.At(Session.Host.Instance, Crate));

    NetworkSystemInternal::ReplicateMapDespawns(*Session.Host.State);
    EXPECT_TRUE(Session.Host.State->MapRemovals.IsEmpty()) << "a joiner loading the map has no copy of it";
    ASSERT_FALSE(Session.Host.State->SubLevels[0].Removals.IsEmpty());

    Session.Deliver();
    EXPECT_FALSE(Session.Client.At(Session.Client.Instance, Crate).IsNull()) << "the client copied the level as authored";
    Session.ReportReady(Session.Host.State->SubLevels[0].Base);
    Session.Deliver();
    EXPECT_EQ(Session.Client.State->GuidTable.Find(SNetGUID{ CrateGuid }), ECS::NullEntity);
    EXPECT_TRUE(Session.Client.At(Session.Client.Instance, Crate).IsNull());
}

TEST(NetSubLevel, AnEntityTornOffBeforeAClientHasTheLevelIsTornOffThereOnceItDoes)
{
    FSession Session;
    Session.Host.Streaming->LoadLevel(Session.Host.Instance);
    const uint32 CrateGuid = Session.Host.GuidAt(Session.Host.Instance, Crate);
    Session.Host.State->PendingTearOffs.Add(Session.Host.At(Session.Host.Instance, Crate));
    NetworkSystemInternal::ProcessTearOffs(nullptr, Session.Host.Registry(), *Session.Host.State);

    Session.Deliver();
    Session.ReportReady(Session.Host.State->SubLevels[0].Base);
    Session.Deliver();
    const ECS::FEntity Kept = Session.Client.At(Session.Client.Instance, Crate);
    ASSERT_FALSE(Kept.IsNull()) << "the client keeps its copy";
    EXPECT_FALSE(Session.Client.Registry().HasAll<SNetworkComponent>(Kept));
    EXPECT_EQ(Session.Client.State->GuidTable.Find(SNetGUID{ CrateGuid }), ECS::NullEntity);
}

// Each report costs the host the level's whole state, so only the first one counts.
TEST(NetSubLevel, AClientReportsALevelReadyOnlyOnce)
{
    FSession Session;
    Session.Host.Streaming->LoadLevel(Session.Host.Instance);
    Session.Deliver();
    const uint32 Base = Session.Host.State->SubLevels[0].Base;
    Session.ReportReady(Base);
    Session.Deliver();
    Session.ReportReady(Base);
    EXPECT_TRUE(Session.Host.State->ClientViews[kClient].PendingReliable.IsEmpty());
}

TEST(NetSubLevel, ALevelTheHostPlacesAtRuntimeIsPlacedOnTheClientToo)
{
    FSession Session;
    const FTransform Where(FVector3(50.0f, 0.0f, 10.0f));
    const ECS::FEntity HostInstance = Session.Host.Streaming->SpawnLevelInstance(TSoftObjectPtr<CWorld>(Session.Level.World.Get()), Where);
    ASSERT_EQ(Session.Host.Streaming->GetLevelState(HostInstance), ELevelState::Loaded);

    Session.Deliver();
    ASSERT_EQ(Session.Client.State->SubLevels.Num(), 1);
    const ECS::FEntity ClientInstance = Session.Client.State->SubLevels[0].Instance;
    EXPECT_NE(ClientInstance, Session.Client.Instance);
    EXPECT_EQ(Session.Client.Streaming->GetLevelState(ClientInstance), ELevelState::Loaded);
    EXPECT_EQ(Session.Client.Registry().Get<STransformComponent>(ClientInstance).Transform.GetLocation(), Where.GetLocation());
    EXPECT_EQ(Session.Client.GuidAt(ClientInstance, Crate), Session.Host.GuidAt(HostInstance, Crate));

    Session.Host.World->DestroyEntity(HostInstance);
    Session.Host.Streaming->OnUpdate(0.0f);
    Session.Deliver();
    EXPECT_FALSE(Session.Client.Registry().IsValid(ClientInstance)) << "the instance the client placed for the host goes with the level";
}

TEST(NetSubLevel, ALateJoinerIsToldEachLevelAndANestedOneWaitsForItsOuterLevel)
{
    FHookRuntime Runtime;
    INetworkRuntime* const Previous = SetNetworkRuntime(&Runtime);
    {
        FLevelFile Inner;
        FLevelFile Outer;
        const ECS::FEntity Nested = Outer.Registry().Create();
        Outer.Registry().Emplace<STransformComponent>(Nested, FTransform(FVector3(9.0f, 0.0f, 0.0f)));
        Outer.Registry().Emplace<SLevelInstanceComponent>(Nested).Level = Inner.World.Get();
        ECS::Utils::AssignMissingEntityGuids(Outer.Registry(), Outer.World->GetName().ToString().View());

        FPeer Host(ENetMode::ListenServer, Outer.World.Get());
        FPeer Client(ENetMode::Client, Outer.World.Get());
        Host.Streaming->LoadLevel(Host.Instance);
        ASSERT_EQ(Host.State->SubLevels.Num(), 2) << "the nested level streams in with its outer one";

        // What a joiner's baseline carries, delivered before the client loads anything.
        Host.State->ClientViews[kClient].bJoined = true;
        TVector<uint8> Batch;
        for (const FNetSubLevel& Level : Host.State->SubLevels)
        {
            Net::AppendFramedMessage(Batch, Level.LoadMessage.GetData(), static_cast<SIZE_T>(Level.LoadMessage.Num()));
        }
        Net::ForEachFramedMessage(Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), [&](const uint8* Msg, SIZE_T Size)
        {
            NetworkSystemInternal::ApplyLoadSubLevel(Client.World.Get(), Client.Registry(), *Client.State, Msg, Size);
        });
        EXPECT_EQ(Client.State->SubLevelRequests.Num(), 1) << "the nested level waits for the level that places it";

        Client.Streaming->OnUpdate(0.0f);
        EXPECT_TRUE(Client.State->SubLevelRequests.IsEmpty());
        ASSERT_EQ(Client.State->SubLevels.Num(), 2);
        for (const FNetSubLevel& Level : Client.State->SubLevels)
        {
            EXPECT_EQ(Client.Streaming->GetLevelState(Level.Instance), ELevelState::Loaded);
        }

        const ECS::FEntity HostNested = Host.State->SubLevels[1].Instance;
        const ECS::FEntity ClientNested = Client.State->SubLevels[1].Instance;
        EXPECT_EQ(Client.GuidAt(ClientNested, Crate), Host.GuidAt(HostNested, Crate));
    }
    SetNetworkRuntime(Previous);
}

namespace
{
    // Places Inner in Outer, the way a level holding another one is authored.
    void Nest(FLevelFile& Outer, const CWorld* Inner, float X)
    {
        const ECS::FEntity Nested = Outer.Registry().Create();
        Outer.Registry().Emplace<STransformComponent>(Nested, FTransform(FVector3(X, 0.0f, 0.0f)));
        Outer.Registry().Emplace<SLevelInstanceComponent>(Nested).Level = Inner;
        ECS::Utils::AssignMissingEntityGuids(Outer.Registry(), Outer.World->GetName().ToString().View());
    }

    // The instance a peer streamed in for the level one deeper than Of.
    ECS::FEntity NestedIn(const FPeer& Peer, ECS::FEntity Of)
    {
        for (ECS::FEntity Entity : Peer.Streaming->GetLevelEntities(Of))
        {
            if (Peer.Registry().IsValid(Entity) && Peer.Registry().HasAll<SLevelInstanceComponent>(Entity))
            {
                return Entity;
            }
        }
        return ECS::NullEntity;
    }
}

TEST(NetSubLevel, UnloadingAnOuterLevelTakesItsNestedLevelsOnBothPeersWithoutADespawnForAny)
{
    FHookRuntime Runtime;
    INetworkRuntime* const Previous = SetNetworkRuntime(&Runtime);
    {
        FLevelFile Inner;
        FLevelFile Middle;
        FLevelFile Outer;
        Nest(Middle, Inner.World.Get(), 8.0f);
        Nest(Outer, Middle.World.Get(), 9.0f);

        FPeer Host(ENetMode::ListenServer, Outer.World.Get());
        FPeer Client(ENetMode::Client, Outer.World.Get());
        Host.State->ClientViews[kClient].bJoined = true;
        const uint32 ClientBefore = Client.Registry().NumEntities();

        ASSERT_TRUE(Host.Streaming->LoadLevel(Host.Instance));
        ASSERT_EQ(Host.State->SubLevels.Num(), 3);
        DeliverReliable(Host, Client);
        ASSERT_EQ(Client.State->SubLevels.Num(), 3) << "each nested level follows the one that places it";
        for (const FNetSubLevel& Level : Host.State->SubLevels)
        {
            ReportLevelReady(Host, Level.Base);
        }
        DeliverReliable(Host, Client);

        const ECS::FEntity HostDeep = NestedIn(Host, NestedIn(Host, Host.Instance));
        const ECS::FEntity ClientDeep = NestedIn(Client, NestedIn(Client, Client.Instance));
        const uint32 DeepCrate = Host.GuidAt(HostDeep, Crate);
        ASSERT_NE(DeepCrate, 0u);
        EXPECT_EQ(Client.GuidAt(ClientDeep, Crate), DeepCrate);
        const uint32 FirstBase = Host.State->SubLevels[0].Base;

        // Checked before the next update, the window in which the network system runs between the unload and the streaming flush.
        Host.Streaming->UnloadLevel(Host.Instance);
        EXPECT_TRUE(Host.State->SubLevels.IsEmpty()) << "the nested levels unload with the outer one";
        EXPECT_EQ(Host.State->GuidTable.Find(SNetGUID{ DeepCrate }), ECS::NullEntity);
        EXPECT_FALSE(Host.State->HoldsEntity(kClient, DeepCrate));

        NetworkSystemInternal::ReplicateMapDespawns(*Host.State);
        EXPECT_TRUE(Host.State->ClientViews[kClient].PendingRemovals.IsEmpty()) << "a nested level taken along is unloaded, not despawned one entity at a time";
        EXPECT_TRUE(Host.State->MapRemovals.IsEmpty());
        Host.Streaming->OnUpdate(0.0f);

        int32 Unloads = 0;
        int32 Others = 0;
        const TVector<uint8>& Queued = Host.State->ClientViews[kClient].PendingReliable;
        Net::ForEachFramedMessage(Queued.GetData(), static_cast<SIZE_T>(Queued.Num()), [&](const uint8* Msg, SIZE_T)
        {
            (static_cast<ENetMessage>(Msg[0]) == ENetMessage::UnloadSubLevel ? Unloads : Others) += 1;
        });
        EXPECT_EQ(Unloads, 3) << "one unload a level";
        EXPECT_EQ(Others, 0) << "and no despawn for anything inside them";

        DeliverReliable(Host, Client);
        EXPECT_TRUE(Client.State->SubLevels.IsEmpty());
        EXPECT_TRUE(Client.State->SubLevelRequests.IsEmpty());
        EXPECT_EQ(Client.Registry().NumEntities(), ClientBefore) << "nothing of any of the three levels is left on the client";

        ASSERT_TRUE(Host.Streaming->LoadLevel(Host.Instance));
        DeliverReliable(Host, Client);
        ASSERT_EQ(Client.State->SubLevels.Num(), 3);
        EXPECT_GT(Host.State->SubLevels[0].Base, FirstBase) << "the reload takes fresh ids";
        const ECS::FEntity HostAgain = NestedIn(Host, NestedIn(Host, Host.Instance));
        const ECS::FEntity ClientAgain = NestedIn(Client, NestedIn(Client, Client.Instance));
        EXPECT_EQ(Client.GuidAt(ClientAgain, Crate), Host.GuidAt(HostAgain, Crate));
        EXPECT_NE(Host.GuidAt(HostAgain, Crate), DeepCrate);
    }
    SetNetworkRuntime(Previous);
}

TEST(NetSubLevel, APrefabInALevelGetsTheSameIdsOnBothPeersForTheNodesItGainedSince)
{
    FHookRuntime Runtime;
    INetworkRuntime* const Previous = SetNetworkRuntime(&Runtime);
    {
        TStrongObjectPtr<CPrefab> Prefab(NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient));
        auto AddNode = [&](const char* StableID, ECS::FEntity Parent)
        {
            const ECS::FEntity Node = Prefab->Registry.Create();
            Prefab->Registry.Emplace<SPrefabComponent>(Node).StableID = FName(StableID);
            Prefab->Registry.Emplace<STransformComponent>(Node);
            Prefab->Registry.Emplace<SNetworkComponent>(Node).bNetLoadOnClient = true;
            if (!Parent.IsNull())
            {
                Prefab->Registry.AttachChild(Node, Parent);
            }
            return Node;
        };
        const ECS::FEntity PrefabRoot = AddNode("root", ECS::NullEntity);

        FLevelFile Level;
        const ECS::FEntity Placed = Level.Registry().Create();
        Level.Registry().Emplace<STransformComponent>(Placed);
        SPrefabInstanceComponent& Stamp = Level.Registry().Emplace<SPrefabInstanceComponent>(Placed);
        Stamp.SourcePrefab = Prefab.Get();
        Stamp.StableID = FName("root");
        Stamp.bIsRoot = true;
        ECS::Utils::AssignMissingEntityGuids(Level.Registry(), Level.World->GetName().ToString().View());

        // Gained after the level was saved, so both peers spawn them in the refresh.
        AddNode("lamp", PrefabRoot);
        AddNode("bell", PrefabRoot);

        FPeer Host(ENetMode::ListenServer, Level.World.Get());
        FPeer Client(ENetMode::Client, Level.World.Get());
        Host.State->ClientViews[kClient].bJoined = true;
        ASSERT_TRUE(Host.Streaming->LoadLevel(Host.Instance));
        DeliverReliable(Host, Client);
        ASSERT_EQ(Client.Streaming->GetLevelState(Client.Instance), ELevelState::Loaded);

        auto GuidOf = [](const FPeer& Peer, const char* StableID) -> uint32
        {
            for (ECS::FEntity Entity : Peer.Streaming->GetLevelEntities(Peer.Instance))
            {
                const SPrefabInstanceComponent* Node = Peer.Registry().IsValid(Entity) ? Peer.Registry().TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity) : nullptr;
                if (Node != nullptr && Node->StableID == FName(StableID))
                {
                    const SNetworkComponent* Net = Peer.Registry().TryGet<ECS::Read<SNetworkComponent>>(Entity);
                    return Net != nullptr ? Net->NetGUID.Value : 0u;
                }
            }
            return 0u;
        };
        for (const char* StableID : { "root", "lamp", "bell" })
        {
            const uint32 Guid = GuidOf(Host, StableID);
            EXPECT_NE(Guid, 0u) << StableID << " is numbered on the host";
            EXPECT_EQ(GuidOf(Client, StableID), Guid) << StableID << " has the host's id on the client";
        }
    }
    SetNetworkRuntime(Previous);
}

TEST(NetSubLevel, AHostWithoutASkyAndAClientWithOneStillAgreeOnEveryId)
{
    FSession Session;
    ECS::FRegistry& Template = Session.Level.Registry();
    const ECS::FEntity Sky = Template.Create();
    Template.Emplace<SEnvironmentComponent>(Sky);
    const FVector3 Lantern(6.0f, 0.0f, 0.0f);
    Session.Level.Add(Lantern, true, true);
    ECS::Utils::AssignMissingEntityGuids(Template, Session.Level.World->GetName().ToString().View());
    Session.Client.Registry().Emplace<SEnvironmentComponent>(Session.Client.Registry().Create());

    ASSERT_TRUE(Session.Host.Streaming->LoadLevel(Session.Host.Instance));
    Session.Deliver();
    ASSERT_EQ(Session.Client.Streaming->GetLevelState(Session.Client.Instance), ELevelState::Loaded);
    const uint32 HostId = Session.Host.GuidAt(Session.Host.Instance, Lantern);
    ASSERT_NE(HostId, 0u);
    EXPECT_EQ(Session.Client.GuidAt(Session.Client.Instance, Lantern), HostId);
}

TEST(NetSubLevel, AClientWhoseCopyOfALevelDiffersIsNotLinkedToTheWrongEntities)
{
    FSession Session;
    ASSERT_TRUE(Session.Host.Streaming->LoadLevel(Session.Host.Instance));

    // The same level, edited on one side only.
    Session.Level.Add(FVector3(7.0f, 0.0f, 0.0f), true, true);
    ECS::Utils::AssignMissingEntityGuids(Session.Level.Registry(), Session.Level.World->GetName().ToString().View());
    Session.Deliver();
    ASSERT_EQ(Session.Client.Streaming->GetLevelState(Session.Client.Instance), ELevelState::Loaded);
    EXPECT_EQ(Session.Client.GuidAt(Session.Client.Instance, Crate), 0u);
}
