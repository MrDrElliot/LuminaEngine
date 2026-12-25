#include <gtest/gtest.h>

#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"

#include "Scripting/ScriptableTest.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "World/World.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/NetSubsystem.h"
#include "World/Subsystems/SpawnSubsystem.h"
#include "World/Subsystems/WorldSubsystem.h"

using namespace Lumina;

namespace
{
    // Never initialized, so the engine's own subsystems find no world resources and stay inert.
    CWorld& BareWorld()
    {
        static TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        return *World;
    }

    // Flips the gate for one test and puts it back, so discovery in any other test still skips the type.
    struct FCreationGate
    {
        FCreationGate()
        {
            // The harness only starts the object system, so the deferred class pass has to run here.
            RegisterPendingTypes();
            CWorldSubsystemTest::bAllowCreation = true;
        }

        ~FCreationGate() { CWorldSubsystemTest::bAllowCreation = false; }
    };

    CWorldSubsystemTest* FindTestSubsystem(const TVector<TStrongObjectPtr<CWorldSubsystem>>& Subsystems)
    {
        return Cast<CWorldSubsystemTest>(
            WorldSubsystems::Find(Subsystems, CWorldSubsystemTest::StaticClass()));
    }
}

TEST(WorldSubsystem, CreateMissingHonorsShouldCreate)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CWorldSubsystem>> Subsystems;
    WorldSubsystems::CreateMissing(BareWorld(), Subsystems);

    CWorldSubsystemTest* Created = FindTestSubsystem(Subsystems);
    ASSERT_NE(Created, nullptr) << "a subsystem class that wants to exist was not created";

    EXPECT_EQ(Created->GetWorld(), &BareWorld()) << "the owning world is set before OnInitialize runs";

    EXPECT_EQ(WorldSubsystems::Find(Subsystems, CWorldSubsystemDeclineTest::StaticClass()), nullptr)
        << "a class whose ShouldCreate returns false must be skipped";

    WorldSubsystems::DestroyAll(Subsystems);
}

TEST(SpawnSubsystem, AStaticMeshSpawnsPlacedParentedAndInOneMaterial)
{
    RegisterPendingTypes();
    const TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    const TStrongObjectPtr<CStaticMesh> Mesh = NewObject<CStaticMesh>();
    Mesh->Materials.SetNum(2);
    const TStrongObjectPtr<CMaterial> Material = NewObject<CMaterial>();
    CSpawnSubsystem* Spawner = World->EnsureSubsystem<CSpawnSubsystem>();

    const ECS::FEntity Holder = World->ConstructEntity("Holder", FTransform(FVector3(1.0f, 0.0f, 0.0f)));
    const ECS::FEntity Entity = Spawner->SpawnStaticMesh(Mesh.Get(), FTransform(FVector3(3.0f, 4.0f, 5.0f)), Material.Get(), Holder);
    ASSERT_TRUE(World->IsValidEntity(Entity));
    EXPECT_EQ(World->GetParent(Entity), Holder);
    EXPECT_FLOAT_EQ(World->GetEntityLocation(Entity).x, 3.0f) << "the transform is a world one, whatever the parent";

    const SStaticMeshComponent& Component = World->GetEntityRegistry().Get<ECS::Read<SStaticMeshComponent>>(Entity);
    EXPECT_EQ(Component.GetStaticMesh(), Mesh.Get());
    ASSERT_EQ(Component.MaterialOverrides.Num(), 2);
    EXPECT_EQ(Component.MaterialOverrides[1].Get(), Material.Get());

    const ECS::FEntity Plain = Spawner->SpawnStaticMesh(Mesh.Get(), FTransform());
    EXPECT_TRUE(World->GetEntityRegistry().Get<ECS::Read<SStaticMeshComponent>>(Plain).MaterialOverrides.IsEmpty());
    EXPECT_EQ(Spawner->SpawnStaticMesh(nullptr, FTransform()), ECS::NullEntity);
}

TEST(WorldSubsystem, InitializeRunsBeforeWorldReady)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CWorldSubsystem>> Subsystems;
    WorldSubsystems::CreateMissing(BareWorld(), Subsystems);

    CWorldSubsystemTest* Created = FindTestSubsystem(Subsystems);
    ASSERT_NE(Created, nullptr);

    EXPECT_EQ(Created->InitializeCount, 1);
    EXPECT_EQ(Created->ReadyCount, 1);
    EXPECT_TRUE(Created->bReadySawInitialize) << "OnWorldReady must run after every OnInitialize";

    WorldSubsystems::DestroyAll(Subsystems);
}

TEST(WorldSubsystem, CreateMissingIsIdempotent)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CWorldSubsystem>> Subsystems;
    const int32 First = WorldSubsystems::CreateMissing(BareWorld(), Subsystems);
    ASSERT_GT(First, 0);

    CWorldSubsystemTest* Created = FindTestSubsystem(Subsystems);
    ASSERT_NE(Created, nullptr);

    const int32 CountAfterFirst = Subsystems.Num();

    EXPECT_EQ(WorldSubsystems::CreateMissing(BareWorld(), Subsystems), 0)
        << "a second pass must not duplicate a subsystem that already exists";
    EXPECT_EQ(Subsystems.Num(), CountAfterFirst);
    EXPECT_EQ(Created->InitializeCount, 1) << "an existing subsystem must not be initialized twice";

    WorldSubsystems::DestroyAll(Subsystems);
}

TEST(WorldSubsystem, UpdateAndTeardownReachEverySubsystem)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CWorldSubsystem>> Subsystems;
    WorldSubsystems::CreateMissing(BareWorld(), Subsystems);

    CWorldSubsystemTest* Created = FindTestSubsystem(Subsystems);
    ASSERT_NE(Created, nullptr);

    WorldSubsystems::Update(Subsystems, 0.25f);
    WorldSubsystems::Update(Subsystems, 0.25f);

    EXPECT_EQ(Created->UpdateCount, 2);
    EXPECT_FLOAT_EQ(Created->AccumulatedTime, 0.5f);

    WorldSubsystems::DestroyAll(Subsystems);

    EXPECT_EQ(Created->TeardownCount, 1);
    EXPECT_EQ(Created->GetWorld(), nullptr) << "teardown must unlink the world it no longer belongs to";
    EXPECT_TRUE(Subsystems.IsEmpty());
}

TEST(WorldSubsystem, DropScriptedLeavesNativeSubsystemsAlone)
{
    FCreationGate Gate;

    TVector<TStrongObjectPtr<CWorldSubsystem>> Subsystems;
    WorldSubsystems::CreateMissing(BareWorld(), Subsystems);

    const int32 Before = Subsystems.Num();
    ASSERT_GT(Before, 0u);

    // Nothing here is backed by a script class, so a reload rebuild must not disturb the native ones.
    WorldSubsystems::DropScripted(Subsystems);

    EXPECT_EQ(Subsystems.Num(), Before);
    EXPECT_NE(FindTestSubsystem(Subsystems), nullptr);

    WorldSubsystems::DestroyAll(Subsystems);
}

// Session events reach CNetSubsystem's delegates when the world dispatches them, in send order and once each.
TEST(WorldSubsystem, NetSessionEventsBroadcastThroughDelegates)
{
    RegisterPendingTypes();
    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CNetSubsystem* Net = NewObjectUnowned<CNetSubsystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Net->SetOwningWorld(World);

    FString Log;
    Net->OnClientJoined.AddLambda([&Log](uint32 ConnectionId) { Log += Lumina::Format("C{} ", ConnectionId); });
    Net->OnClientLeft.AddLambda([&Log](uint32 ConnectionId) { Log += Lumina::Format("D{} ", ConnectionId); });
    Net->OnJoinedHost.AddLambda([&Log]() { Log += "J "; });
    Net->OnLeftHost.AddLambda([&Log](ENetLeaveReason Reason) { Log += Lumina::Format("L{} ", (uint32)Reason); });

    const ENetSessionEventKind Kinds[] = { ENetSessionEventKind::ClientJoined, ENetSessionEventKind::ClientLeft,
                                           ENetSessionEventKind::JoinedHost, ENetSessionEventKind::LeftHost };
    for (const ENetSessionEventKind Kind : Kinds)
    {
        SNetSessionEvent Event;
        Event.Kind         = Kind;
        Event.ConnectionId = 3;
        Event.Reason       = ENetLeaveReason::HostClosed;
        ECS::SendEvent(World->GetEventQueues(), Event);
    }

    Net->DispatchSessionEvents();
    EXPECT_TRUE(Log.IsEmpty()) << "an event is only readable once its queue committed";

    World->GetEventQueues().Commit();
    Net->DispatchSessionEvents();
    EXPECT_EQ(Log, FString("C3 D3 J L3 "));

    Net->DispatchSessionEvents();
    EXPECT_EQ(Log, FString("C3 D3 J L3 ")) << "each event is told once";
}

// The network runtime only sends these events while someone reads them, so the dispatch itself has to register that interest.
TEST(WorldSubsystem, NetEntityEventsBroadcastThroughDelegates)
{
    RegisterPendingTypes();
    CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CNetSubsystem* Net = NewObjectUnowned<CNetSubsystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Net->SetOwningWorld(World);

    FString Log;
    Net->OnOwnershipChanged.AddLambda([&Log](SNetOwnershipChangedEvent E) { Log += Lumina::Format("O{}:{}>{} ", E.Entity.Value, E.PreviousOwner, E.OwningConnectionId); });
    Net->OnEntitySpawned.AddLambda([&Log](SNetEntitySpawnedEvent E) { Log += Lumina::Format("S{}:{} ", E.Entity.Value, E.NetGUID); });
    Net->OnEntityDespawned.AddLambda([&Log](SNetEntityDespawnedEvent E) { Log += Lumina::Format("D{} ", E.NetGUID); });
    Net->OnEntityTornOff.AddLambda([&Log](SNetEntityTornOffEvent E) { Log += Lumina::Format("T{} ", E.Entity.Value); });
    Net->OnPredictedSpawnResolved.AddLambda([&Log](SNetPredictedSpawnEvent E) { Log += Lumina::Format("P{}:{} ", E.Key, E.bConfirmed ? 1 : 0); });
    Net->DispatchSessionEvents();

    ECS::FEventQueues* Queues = &World->GetEventQueues();
    SNetOwnershipChangedEvent Owned;
    Owned.Entity             = ECS::FEntity(7);
    Owned.OwningConnectionId = 2;
    ECS::SendEventIfRead(Queues, Owned);

    SNetEntitySpawnedEvent Spawned;
    Spawned.Entity  = ECS::FEntity(8);
    Spawned.NetGUID = 40;
    ECS::SendEventIfRead(Queues, Spawned);

    SNetEntityDespawnedEvent Despawned;
    Despawned.NetGUID = 41;
    ECS::SendEventIfRead(Queues, Despawned);

    SNetEntityTornOffEvent TornOff;
    TornOff.Entity = ECS::FEntity(9);
    ECS::SendEventIfRead(Queues, TornOff);

    SNetPredictedSpawnEvent Predicted;
    Predicted.Key        = 5;
    Predicted.bConfirmed = true;
    ECS::SendEventIfRead(Queues, Predicted);

    Queues->Commit();
    Net->DispatchSessionEvents();
    EXPECT_EQ(Log, FString("O7:0>2 S8:40 D41 T9 P5:1 "));

    Net->DispatchSessionEvents();
    EXPECT_EQ(Log, FString("O7:0>2 S8:40 D41 T9 P5:1 ")) << "each event is told once";
}
