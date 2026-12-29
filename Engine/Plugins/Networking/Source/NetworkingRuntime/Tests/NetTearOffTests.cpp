#include <gtest/gtest.h>

#include "Components/NetworkComponent.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Net/NetworkSystemInternal.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "Systems/NetworkSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/World.h"

using namespace Lumina;

namespace
{
    constexpr uint32 kClientConnection = 7u;

    uint32 GuidOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return Registry.Get<ECS::Read<SNetworkComponent>>(Entity).NetGUID.Value;
    }
}

// A body left to ragdoll stops replicating, and the host and the client each keep their own copy rather than despawning it.
TEST(NetTearOff, ATornOffHierarchyLivesOnLocallyOnEveryPeer)
{
    ECS::FRegistry Server;
    FNetWorldState ServerState;

    const ECS::FEntity Body = Server.Create();
    Server.Emplace<STransformComponent>(Body);
    Server.Emplace<SNetworkComponent>(Body);
    const ECS::FEntity Weapon = Server.Create();
    Server.Emplace<STransformComponent>(Weapon);
    Server.AttachChild(Weapon, Body);
    NetworkSystemInternal::MaintainDynamicLifetime(Server, ServerState);

    const uint32 BodyGuid   = GuidOf(Server, Body);
    const uint32 WeaponGuid = GuidOf(Server, Weapon);
    ASSERT_NE(BodyGuid, 0u);
    ASSERT_NE(WeaponGuid, 0u);

    ECS::FRegistry Client;
    FNetWorldState& ClientState = Client.Ctx().Emplace<FNetWorldState>();
    FNetClientView& View = ServerState.ClientViews[kClientConnection];
    View.bJoined = true;
    for (const ECS::FEntity Entity : { Body, Weapon })
    {
        TVector<uint8> Msg;
        NetworkSystemInternal::WriteSpawnMessage(Server, ServerState, Entity, GuidOf(Server, Entity), 0, FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), Msg);
        NetworkSystemInternal::ApplySpawnEntity(Client, ClientState, Msg.GetData(), static_cast<SIZE_T>(Msg.Num()));
        View.Relevant[GuidOf(Server, Entity)] = FRelevantEntry{ .bDynamic = true };
    }
    const ECS::FEntity ClientBody   = ClientState.GuidTable.Find(SNetGUID{ BodyGuid });
    const ECS::FEntity ClientWeapon = ClientState.GuidTable.Find(SNetGUID{ WeaponGuid });
    ASSERT_NE(ClientBody, ECS::NullEntity);
    ASSERT_NE(ClientWeapon, ECS::NullEntity);

    ServerState.PendingTearOffs.Add(Body);
    NetworkSystemInternal::ProcessTearOffs(nullptr, Server, ServerState);

    for (const ECS::FEntity Entity : { Body, Weapon })
    {
        EXPECT_TRUE(Server.IsValid(Entity)) << "the host keeps its copy";
        EXPECT_FALSE(Server.HasAll<SNetworkComponent>(Entity));
    }
    EXPECT_EQ(ServerState.GuidTable.Find(SNetGUID{ BodyGuid }), ECS::NullEntity);
    EXPECT_TRUE(View.Relevant.IsEmpty()) << "the client view forgets them without owing a despawn";
    ASSERT_FALSE(View.PendingRemovals.IsEmpty());

    int32 Messages = 0;
    Net::ForEachFramedMessage(View.PendingRemovals.GetData(), static_cast<SIZE_T>(View.PendingRemovals.Num()), [&](const uint8* Msg, SIZE_T Size)
    {
        ++Messages;
        NetworkSystemInternal::ApplyTearOff(Client, nullptr, ClientState, Msg, Size);
    });
    EXPECT_EQ(Messages, 2) << "one for the body and one for what it carried";

    for (const ECS::FEntity Entity : { ClientBody, ClientWeapon })
    {
        EXPECT_TRUE(Client.IsValid(Entity)) << "the client keeps simulating its copy";
        EXPECT_FALSE(Client.HasAll<SNetworkComponent>(Entity));
    }
    EXPECT_EQ(ClientState.GuidTable.Find(SNetGUID{ BodyGuid }), ECS::NullEntity);
    EXPECT_EQ(Client.GetHierarchy().GetParent(ClientWeapon), ClientBody) << "the hierarchy survives the tear-off";
}

// A proxy's body is frozen while the host drives it, and a torn-off one has to fall on its own again.
TEST(NetTearOff, ATornOffProxyBodySimulatesAgain)
{
    RegisterPendingTypes();
    if (Physics::GetPhysicsContext() == nullptr)
    {
        Physics::Initialize();
    }
    const TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, FName("TearOffTestWorld"), FGuid::New(), OF_Transient);
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    Registry.Ctx().Emplace<CWorld*>(World.Get());
    World->EnsurePhysicsScene();

    FNetWorldState State;
    const ECS::FEntity Crate = Registry.Create();
    Registry.Emplace<STransformComponent>(Crate);
    SRigidBodyComponent& Authored = Registry.Emplace<SRigidBodyComponent>(Crate);
    Authored.BodyType = EBodyType::Dynamic;
    Authored.Mass = 7.0f;
    Authored.bOverrideMass = true;
    Authored.bLockTranslationX = true;
    Registry.Emplace<SBoxColliderComponent>(Crate);
    Registry.Emplace<SNetworkComponent>(Crate);
    NetworkSystemInternal::MaintainDynamicLifetime(Registry, State);
    Registry.Get<SNetworkComponent>(Crate).LocalRole = ENetRole::SimulatedProxy;

    const auto Step = [&] { World->GetPhysicsScene()->Update(1.0 / 60.0); };
    Step();
    NetworkSystemInternal::ConfigureProxyPhysics(Registry, World.Get());
    Step();
    ASSERT_TRUE(Registry.Get<SNetworkComponent>(Crate).bProxyPhysicsConfigured);
    ASSERT_EQ(Registry.Get<SRigidBodyComponent>(Crate).BodyType, EBodyType::Kinematic);

    // A change while frozen rebuilds the body as a kinematic one, which has no use for the axis lock.
    Registry.Patch<SRigidBodyComponent>(Crate);
    Step();

    State.PendingTearOffs.Add(Crate);
    NetworkSystemInternal::ProcessTearOffs(World.Get(), Registry, State);
    Step();
    EXPECT_FALSE(Registry.HasAll<SNetworkComponent>(Crate));
    EXPECT_EQ(Registry.Get<SRigidBodyComponent>(Crate).BodyType, EBodyType::Dynamic);

    Physics::IPhysicsScene& Scene = *World->GetPhysicsScene();
    EXPECT_NEAR(Scene.GetBodyMass(Crate), 7.0f, 1e-3f);
    Scene.SetLinearVelocity(Crate, FVector3(5.0f, 0.0f, 0.0f));
    for (int32 Frame = 0; Frame < 30; ++Frame)
    {
        Step();
    }
    EXPECT_LT(Scene.GetBodyPosition(Crate).y, -0.5f) << "it falls on its own again";
    EXPECT_NEAR(Scene.GetBodyPosition(Crate).x, 0.0f, 0.05f) << "still held to the axis it was authored with";
}

// Frames outrun physics steps, so a tear-off can land while the freeze is still waiting for one.
TEST(NetTearOff, TearingOffBeforeTheFreezeAppliesStillLeavesTheBodyFree)
{
    RegisterPendingTypes();
    if (Physics::GetPhysicsContext() == nullptr)
    {
        Physics::Initialize();
    }
    const TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, FName("TearOffQueuedWorld"), FGuid::New(), OF_Transient);
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    Registry.Ctx().Emplace<CWorld*>(World.Get());
    World->EnsurePhysicsScene();

    FNetWorldState State;
    const ECS::FEntity Crate = Registry.Create();
    Registry.Emplace<STransformComponent>(Crate);
    Registry.Emplace<SRigidBodyComponent>(Crate).BodyType = EBodyType::Dynamic;
    Registry.Emplace<SBoxColliderComponent>(Crate);
    Registry.Emplace<SNetworkComponent>(Crate);
    NetworkSystemInternal::MaintainDynamicLifetime(Registry, State);
    Registry.Get<SNetworkComponent>(Crate).LocalRole = ENetRole::SimulatedProxy;
    World->GetPhysicsScene()->Update(1.0 / 60.0);

    NetworkSystemInternal::ConfigureProxyPhysics(Registry, World.Get());
    State.PendingTearOffs.Add(Crate);
    NetworkSystemInternal::ProcessTearOffs(World.Get(), Registry, State);
    for (int32 Frame = 0; Frame < 30; ++Frame)
    {
        World->GetPhysicsScene()->Update(1.0 / 60.0);
    }
    EXPECT_EQ(Registry.Get<SRigidBodyComponent>(Crate).BodyType, EBodyType::Dynamic);
    EXPECT_LT(World->GetPhysicsScene()->GetBodyPosition(Crate).y, -0.5f);
}

// A joiner loads the map with the entity still networked, so it is told what the clients already here were.
TEST(NetTearOff, AMapEntityTornOffIsRememberedForWhoeverJoinsLater)
{
    ECS::FRegistry Server;
    FNetWorldState State;
    const ECS::FEntity Crate = Server.Create();
    Server.Emplace<STransformComponent>(Crate);
    Server.Emplace<SNetworkComponent>(Crate);
    NetworkSystemInternal::AdoptStableNetworkEntities(Server, State, true);
    const uint32 Guid = GuidOf(Server, Crate);
    ASSERT_LT(Guid, State.SubLevelStart);
    FNetClientView& Here = State.ClientViews[kClientConnection];
    Here.bJoined = true;

    State.PendingTearOffs.Add(Crate);
    NetworkSystemInternal::ProcessTearOffs(nullptr, Server, State);
    EXPECT_FALSE(Here.PendingRemovals.IsEmpty()) << "a client that never had it in range still loaded it with the map";
    EXPECT_EQ(State.MapRemovals.Num(), Here.PendingRemovals.Num());
}

// The step runs every host tick, so without a request it must leave every networked entity as it was.
TEST(NetTearOff, NothingPendingTouchesNothing)
{
    ECS::FRegistry Server;
    FNetWorldState ServerState;
    const ECS::FEntity Crate = Server.Create();
    Server.Emplace<SNetworkComponent>(Crate);
    NetworkSystemInternal::MaintainDynamicLifetime(Server, ServerState);

    NetworkSystemInternal::ProcessTearOffs(nullptr, Server, ServerState);
    EXPECT_TRUE(Server.HasAll<SNetworkComponent>(Crate));
    EXPECT_NE(ServerState.GuidTable.Find(SNetGUID{ GuidOf(Server, Crate) }), ECS::NullEntity);
}
