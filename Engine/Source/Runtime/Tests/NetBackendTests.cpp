#include <gtest/gtest.h>

#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/NetArchive.h"
#include "Networking/INetworkRuntime.h"
#include "Networking/NetBackend.h"
#include "Networking/NetMessages.h"
#include "Paths/Paths.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Scripting/ScriptNet.h"
#include "Scripting/ScriptableTest.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/PersistentComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/PersistentEntities.h"
#include "World/Entity/Systems/NetLookSystem.h"
#include "World/ECS/CommandBus.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/NetSubsystem.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr float FrameDt = 1.0f / 60.0f;

    // A game world on a backend of its own, as the world manager would set one up.
    struct FBackendWorld
    {
        explicit FBackendWorld(ENetMode Mode, CNetBackendTest* Carried = nullptr, bool bWithBackend = true)
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Context.Type    = EWorldType::Game;
            Context.NetMode = Mode;
            FWorldTestAccess::SetWorldType(*World, EWorldType::Game);
            FWorldTestAccess::SetOwningContext(*World, &Context);
            Registry().Ctx().Emplace<CWorld*>(World.Get());
            Net = Cast<CNetSubsystem>(FWorldTestAccess::CreateSubsystem(*World, CNetSubsystem::StaticClass()));

            if (Carried != nullptr || !bWithBackend)
            {
                NetBackends::Attach(*World, Context, Carried);
            }
            else
            {
                const TStrongObjectPtr<CNetBackendTest> Made = NewObject<CNetBackendTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
                NetBackends::Attach(*World, Context, Made.Get());

                // A new backend has no host to have lost, unlike one a level before this handed over.
                Context.NetMode = Mode;
            }
        }

        ~FBackendWorld()
        {
            NetBackends::Stop(Context);
            FWorldTestAccess::DestroySubsystems(*World);
            FWorldTestAccess::SetOwningContext(*World, nullptr);
        }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        CNetBackendTest& Backend() const { return *Cast<CNetBackendTest>(Context.Backend.Get()); }

        void Frame()
        {
            NetBackends::Update(*World, Context, FrameDt);
            World->GetEventQueues().Commit();
        }

        template<typename TScript>
        TScript* AddScript(uint32 NetId, uint32 Owner)
        {
            TScript* Script = NewObjectUnowned<TScript>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            const ECS::FEntity Entity = Registry().Create();
            Registry().Emplace<SEntityScriptComponent>(Entity).Scripts.Add(Script);
            FEntityScriptAccess::SetOwner(*Script, Entity, World.Get());
            Backend().BindEntity(Entity, NetId, Owner);
            return Script;
        }

        TStrongObjectPtr<CWorld> World;
        FWorldContext            Context;
        CNetSubsystem*           Net = nullptr;
    };

    // A host with two clients joined to it, ids 1 and 2.
    struct FBackendSession
    {
        FBackendSession()
        {
            uint32 NextId = 1;
            for (FBackendWorld* Client : { &First, &Second })
            {
                CNetBackendTest& Backend = Client->Backend();
                Backend.Id   = NextId++;
                Backend.Host = &Host.Backend();
                Host.Backend().Peers.Add(&Backend);
            }
            Frame();
            for (FBackendWorld* Client : { &First, &Second })
            {
                Host.Backend().NotifyClientJoined(Client->Backend().Id);
                Client->Backend().NotifyJoinedHost(Client->Backend().Id);
            }
            Frame();
        }

        void Frame()
        {
            Host.Frame();
            First.Frame();
            Second.Frame();
        }

        FBackendWorld Host{ ENetMode::ListenServer };
        FBackendWorld First{ ENetMode::Client };
        FBackendWorld Second{ ENetMode::Client };
    };

    // Moves a world's session into the next level, as travel does.
    TStrongObjectPtr<CNetBackend> Detach(FBackendWorld& World)
    {
        TStrongObjectPtr<CNetBackend> Carried = Move(World.Context.Backend);
        World.Context.Backend = nullptr;
        return Carried;
    }

    TVector<SNetSessionEvent> DrainSession(CWorld& World, ECS::TEventReader<SNetSessionEvent>& Reader)
    {
        TVector<SNetSessionEvent> Out;
        for (const SNetSessionEvent& Event : ECS::ReadEvents(World.GetEvents(), Reader))
        {
            Out.Add(Event);
        }
        return Out;
    }
}

// With no netcode at all a join has to fail out loud and leave a world that still plays, rather than a client waiting on nobody.
TEST(NetBackend, AClientWithNoNetcodeHearsThatTheJoinFailedAndPlaysOnAlone)
{
    FBackendWorld Client(ENetMode::Client, nullptr, false);
    ASSERT_EQ(Client.Context.Backend, nullptr);
    EXPECT_FALSE(NetBackends::IsAvailable());
    ECS::TEventReader<SNetSessionEvent> Reader;
    DrainSession(*Client.World, Reader);

    Client.Frame();
    EXPECT_EQ(Client.World->GetNetMode(), ENetMode::Standalone);
    EXPECT_TRUE(Client.Net->IsHost());
    const TVector<SNetSessionEvent> Events = DrainSession(*Client.World, Reader);
    ASSERT_EQ(Events.Num(), 1);
    EXPECT_EQ(Events[0].Kind, ENetSessionEventKind::LeftHost);
    EXPECT_EQ(Events[0].Reason, ENetLeaveReason::ConnectFailed);

    FBackendWorld Server(ENetMode::ListenServer, nullptr, false);
    Server.Frame();
    EXPECT_EQ(Server.World->GetNetMode(), ENetMode::Standalone);
}

TEST(NetBackend, AProjectClassIsFoundOnlyWhileItWantsToBeUsed)
{
    RegisterPendingTypes();
    CNetBackendTest* const Defaults = CNetBackendTest::StaticClass()->GetDefaultObject<CNetBackendTest>();
    Defaults->bCreate = true;
    {
        EXPECT_TRUE(NetBackends::IsAvailable());
        FBackendWorld World(ENetMode::Standalone, nullptr, false);
        EXPECT_NE(World.Context.Backend, nullptr);
    }
    Defaults->bCreate = false;
    EXPECT_FALSE(NetBackends::IsAvailable());
}

TEST(NetBackend, IsAskedOnceForTheRoleItsWorldWasOpenedWith)
{
    FBackendWorld Client(ENetMode::Client);
    Client.Context.NetHost    = "example.test";
    Client.Context.NetPort    = 9000;
    Client.Context.NetOptions = "name=Ada";
    CNetBackendTest& Backend = Client.Backend();
    Client.Frame();
    Client.Frame();
    EXPECT_EQ(Backend.Log, (TVector<FString>{ "start", "connect example.test:9000 Ada" }));
    EXPECT_EQ(Backend.Updates, 2);
    EXPECT_FALSE(Client.Net->IsJoined());

    FBackendWorld Refused(ENetMode::ListenServer);
    Refused.Backend().bAccept = false;
    Refused.Frame();
    EXPECT_EQ(Refused.World->GetNetMode(), ENetMode::Standalone);
}

// A backend may join by itself, as one whose server runs in the cloud does, and the world becomes that host's.
TEST(NetBackend, JoiningByItselfMakesTheWorldAClient)
{
    FBackendWorld World(ENetMode::Standalone);
    World.Frame();
    EXPECT_EQ(World.Backend().Log, (TVector<FString>{ "start" }));
    World.Backend().NotifyJoinedHost(7);
    World.Frame();
    EXPECT_EQ(World.World->GetNetMode(), ENetMode::Client);
    EXPECT_EQ(World.Net->GetLocalConnection(), 7u);
    EXPECT_TRUE(World.Net->IsJoined());
}

TEST(NetBackend, CarriesItsSessionIntoTheNextLevel)
{
    FBackendWorld First(ENetMode::Client);
    First.Frame();
    First.Backend().NotifyJoinedHost(3);
    const ECS::FEntity Old = First.Registry().Create();
    First.Backend().BindEntity(Old, 40, 3);

    const TStrongObjectPtr<CNetBackend> Carried = Detach(First);
    FBackendWorld Next(ENetMode::Standalone, Cast<CNetBackendTest>(Carried.Get()));
    EXPECT_EQ(Next.World->GetNetMode(), ENetMode::Client) << "the player still follows the host";
    Next.Frame();
    EXPECT_EQ(Next.Backend().Log.Last(), FString("world"));
    EXPECT_TRUE(Next.Net->IsJoined());
    EXPECT_EQ(Next.Backend().FindEntity(40), ECS::NullEntity) << "the last level's entities stayed with it";
}

TEST(NetBackend, AHostRpcReachesTheHostWithItsCaller)
{
    FBackendSession Session;
    CEntityScriptRpcTest* OnHost   = Session.Host.AddScript<CEntityScriptRpcTest>(10, 1);
    CEntityScriptRpcTest* OnClient = Session.First.AddScript<CEntityScriptRpcTest>(10, 1);

    OnClient->Ping(4, "four");
    Session.Frame();
    EXPECT_TRUE(OnClient->Received.IsEmpty());
    ASSERT_EQ(OnHost->Received.Num(), 1);
    EXPECT_EQ(OnHost->Received[0], FString("base 4 four"));

    // The second client does not own the entity, so the host refuses it.
    CEntityScriptRpcTest* OnOther = Session.Second.AddScript<CEntityScriptRpcTest>(10, 1);
    OnOther->Ping(5, "five");
    Session.Frame();
    EXPECT_EQ(OnHost->Received.Num(), 1);
    OnOther->Knock(6);
    Session.Frame();
    ASSERT_EQ(OnHost->Received.Num(), 2) << "AnyCaller opens it to every client";
}

// A relayed call is checked before it goes out, since every other client trusts whatever its host passes on.
TEST(NetBackend, AClientCannotBroadcastOnAnEntityItDoesNotOwn)
{
    FBackendSession Session;
    CEntityScriptBroadcastTest* OnHost  = Session.Host.AddScript<CEntityScriptBroadcastTest>(10, 1);
    CEntityScriptBroadcastTest* OnFirst = Session.First.AddScript<CEntityScriptBroadcastTest>(10, 1);
    CEntityScriptBroadcastTest* OnOther = Session.Second.AddScript<CEntityScriptBroadcastTest>(10, 1);

    OnOther->Shout(1);
    Session.Frame();
    EXPECT_EQ(OnHost->Shouts, 0);
    EXPECT_EQ(OnFirst->Shouts, 0) << "the host relayed a call it would have refused itself";

    OnOther->Shouts = 0;
    OnFirst->Shout(1);
    Session.Frame();
    EXPECT_EQ(OnHost->Shouts, 1);
    EXPECT_EQ(OnOther->Shouts, 1);
}

TEST(NetBackend, SyncFieldsAndOwnersReachEveryClient)
{
    FBackendSession Session;
    CEntityScriptSyncTest* OnHost   = Session.Host.AddScript<CEntityScriptSyncTest>(10, 0);
    CEntityScriptSyncTest* OnClient = Session.First.AddScript<CEntityScriptSyncTest>(10, 0);
    const ECS::FEntity HostEntity   = OnHost->GetOwningEntity();
    const ECS::FEntity ClientEntity = OnClient->GetOwningEntity();
    EXPECT_TRUE(Session.First.Registry().HasAny<SNetProxyTag>(ClientEntity));

    OnHost->Health = 40;
    Session.Host.Net->MarkEntityDirty(HostEntity);
    Session.Host.Net->MarkEntityDirty(HostEntity);
    Session.Host.Backend().Sent.Reset();
    Session.Frame();
    EXPECT_EQ(Session.Host.Backend().Sent.Num(), 1) << "marking twice sends once";
    EXPECT_EQ(OnClient->Health, 40);
    ASSERT_EQ(OnClient->Changes.Num(), 1);
    EXPECT_EQ(OnClient->Changes[0], FString("100 40"));

    EXPECT_FALSE(Session.First.Net->SetOwner(ClientEntity, 1)) << "only the host hands out ownership";
    EXPECT_TRUE(Session.Host.Net->SetOwner(HostEntity, 1));
    Session.Frame();
    EXPECT_TRUE(Session.First.Net->IsOwner(ClientEntity));
    EXPECT_FALSE(Session.First.Registry().HasAny<SNetProxyTag>(ClientEntity));
    EXPECT_FALSE(Session.Host.Net->IsOwner(HostEntity));
    EXPECT_EQ(OnClient->Changes.Num(), 1) << "an unchanged field runs no handler";
}

TEST(NetBackend, KickAndTransferReachOnlyTheNamedClient)
{
    FBackendSession Session;
    EXPECT_FALSE(Session.First.Net->TransferClient(2, "10.0.0.2:7778")) << "only a host moves players";
    EXPECT_FALSE(Session.Host.Net->TransferClient(9, "10.0.0.2:7778"));
    Session.Host.Backend().Sent.Reset();
    EXPECT_TRUE(Session.Host.Net->TransferClient(2, "10.0.0.2:7778?ticket=abc"));
    ASSERT_EQ(Session.Host.Backend().Sent.Num(), 1);
    EXPECT_EQ(Session.Host.Backend().Sent[0].Target, ENetMessageTarget::Client);
    EXPECT_EQ(Session.Host.Backend().Sent[0].Connection, 2u);

    EXPECT_TRUE(Session.Host.Net->Kick(1));
    TVector<uint32> Connections;
    Session.Host.Net->GetConnections(Connections);
    EXPECT_EQ(Connections, (TVector<uint32>{ 2 }));
    EXPECT_FALSE(Session.Host.Net->Kick(1));
}

TEST(NetBackend, AClientOfAnotherBuildIsRefusedAndHearsWhy)
{
    FBackendSession Session;
    EXPECT_EQ(Session.Host.Backend().GetBuildHash(), Session.First.Backend().GetBuildHash());
    TVector<uint8> Hello = Session.First.Backend().Sent[0].Bytes;
    Session.Host.Backend().Receive(1, Hello);
    EXPECT_FALSE(Session.Host.Backend().Log.Contains(FString("kick 1"))) << "the same build is welcome";

    ECS::TEventReader<SNetSessionEvent> Reader;
    DrainSession(*Session.First.World, Reader);
    Hello.Last() ^= 0xFF;
    Session.Host.Backend().Receive(1, Hello);
    EXPECT_TRUE(Session.Host.Backend().Log.Contains(FString("kick 1")));
    Session.First.Backend().NotifyLeftHost(ENetLeaveReason::HostClosed);
    Session.Frame();
    const TVector<SNetSessionEvent> Events = DrainSession(*Session.First.World, Reader);
    ASSERT_EQ(Events.Num(), 1);
    EXPECT_EQ(Events[0].Reason, ENetLeaveReason::ProtocolMismatch);
}

// A client that skips the check, or garbles it, gets no further than one that fails it.
TEST(NetBackend, NothingIsReadFromAClientUntilItsBuildIsKnown)
{
    FBackendSession Session;
    CEntityScriptRpcTest* Hosted = Session.Host.AddScript<CEntityScriptRpcTest>(10, 1);
    CEntityScriptRpcTest* Owned  = Session.First.AddScript<CEntityScriptRpcTest>(10, 1);
    const TVector<uint8> Hello = Session.First.Backend().Sent[0].Bytes;
    Owned->Ping(1, "one");
    const TVector<uint8> Rpc = Session.First.Backend().Sent.Last().Bytes;
    Session.Frame();
    ASSERT_EQ(Hosted->Received.Num(), 1);

    CNetBackendTest& Host = Session.Host.Backend();
    Host.NotifyClientLeft(1);
    Host.NotifyClientJoined(1);
    Host.Receive(1, Rpc);
    Session.Frame();
    EXPECT_EQ(Hosted->Received.Num(), 1);

    Host.BindEntity(Hosted->GetOwningEntity(), 10, 1);
    Host.Receive(1, Hello);
    Host.Receive(1, Rpc);
    Session.Frame();
    EXPECT_EQ(Hosted->Received.Num(), 2);

    TVector<uint8> Cut = Hello;
    Cut.SetNum(Hello.Num() / 2);
    Host.Receive(1, Cut);
    EXPECT_TRUE(Host.Log.Contains(FString("kick 1")));
}

// The backend only sees its connection close, so the host's reason has to come from the engine.
TEST(NetBackend, AKickedPlayerHearsWhetherItWasBanned)
{
    FBackendSession Session;
    ECS::TEventReader<SNetSessionEvent> FirstReader;
    ECS::TEventReader<SNetSessionEvent> SecondReader;
    DrainSession(*Session.First.World, FirstReader);
    DrainSession(*Session.Second.World, SecondReader);
    EXPECT_TRUE(Session.Host.Net->Kick(1));
    EXPECT_TRUE(Session.Host.Net->Kick(2, true));
    Session.First.Backend().NotifyLeftHost(ENetLeaveReason::HostClosed);
    Session.Second.Backend().NotifyLeftHost(ENetLeaveReason::HostClosed);
    Session.Frame();
    const TVector<SNetSessionEvent> Kicked = DrainSession(*Session.First.World, FirstReader);
    const TVector<SNetSessionEvent> Banned = DrainSession(*Session.Second.World, SecondReader);
    ASSERT_EQ(Kicked.Num(), 1);
    ASSERT_EQ(Banned.Num(), 1);
    EXPECT_EQ(Kicked[0].Reason, ENetLeaveReason::Kicked);
    EXPECT_EQ(Banned[0].Reason, ENetLeaveReason::Banned);
}

// Scripts are only half of what a game syncs, and a component comes and goes besides changing.
TEST(NetBackend, SyncedComponentsArriveChangeAndLeave)
{
    SNameComponent::StaticStruct();
    FBackendSession Session;
    const ECS::FEntity OnHost   = Session.Host.Registry().Create();
    const ECS::FEntity OnClient = Session.First.Registry().Create();
    Session.Host.Backend().BindEntity(OnHost, 10);
    Session.First.Backend().BindEntity(OnClient, 10);
    Session.Frame();

    Session.Host.Registry().Emplace<SNameComponent>(OnHost, FName("Goron"));
    Session.Frame();
    ASSERT_TRUE(Session.First.Registry().HasAll<SNameComponent>(OnClient));
    EXPECT_EQ(Session.First.Registry().Get<ECS::Read<SNameComponent>>(OnClient).Name, FName("Goron"));

    Session.Host.Registry().Get<SNameComponent>(OnHost).Name = FName("Zora");
    Session.Frame();
    EXPECT_EQ(Session.First.Registry().Get<ECS::Read<SNameComponent>>(OnClient).Name, FName("Zora"));

    Session.Host.Backend().Sent.Reset();
    Session.Frame();
    EXPECT_TRUE(Session.Host.Backend().Sent.IsEmpty()) << "nothing changed, so nothing goes out";

    Session.Host.Registry().Remove<SNameComponent>(OnHost);
    Session.Frame();
    EXPECT_FALSE(Session.First.Registry().HasAll<SNameComponent>(OnClient));
}

TEST(NetBackend, SpawnsDespawnsAndTearOffsAreAnnouncedToTheClient)
{
    FBackendSession Session;
    ECS::TEventReader<SNetEntitySpawnedEvent>   Spawned;
    ECS::TEventReader<SNetEntityDespawnedEvent> Despawned;
    ECS::TEventReader<SNetEntityTornOffEvent>   TornOff;
    const auto Count = [&](auto& Reader)
    {
        int32 Num = 0;
        for ([[maybe_unused]] const auto& Event : ECS::ReadEvents(Session.First.World->GetEvents(), Reader))
        {
            ++Num;
        }
        return Num;
    };
    Count(Spawned);
    Count(Despawned);
    Count(TornOff);

    const ECS::FEntity OnHost = Session.Host.Registry().Create();
    const ECS::FEntity Kept   = Session.First.Registry().Create();
    const ECS::FEntity Gone   = Session.First.Registry().Create();
    Session.Host.Backend().BindEntity(OnHost, 10);
    Session.First.Backend().BindEntity(Kept, 10);
    Session.First.Backend().BindEntity(Gone, 11);
    Session.First.Backend().UnbindEntity(Gone);
    Session.Host.Net->TearOff(OnHost);
    Session.Frame();
    EXPECT_EQ(Count(Spawned), 2);
    EXPECT_EQ(Count(Despawned), 1);
    EXPECT_EQ(Count(TornOff), 1);
    EXPECT_TRUE(Session.First.Registry().IsValid(Kept)) << "a torn off entity lives on";
    EXPECT_FALSE(Session.First.Net->IsEntityNetworked(Kept));
}

TEST(NetBackend, OwnershipOutlivesTheHostButNotThePlayer)
{
    FBackendSession Session;
    const ECS::FEntity OnHost   = Session.Host.Registry().Create();
    const ECS::FEntity OnClient = Session.First.Registry().Create();
    Session.Host.Backend().BindEntity(OnHost, 10, 1);
    Session.First.Backend().BindEntity(OnClient, 10, 1);
    ASSERT_TRUE(Session.First.Net->IsOwner(OnClient));

    Session.First.Backend().NotifyLeftHost(ENetLeaveReason::HostClosed);
    EXPECT_TRUE(Session.First.Net->IsOwner(OnClient)) << "losing the host does not take the player's own character away";

    Session.Host.Backend().NotifyClientLeft(1);
    EXPECT_EQ(Session.Host.Net->GetOwner(OnHost), 1u) << "whoever reads the leave event can still see what the player held";
    Session.Frame();
    Session.Frame();
    EXPECT_EQ(Session.Host.Net->GetOwner(OnHost), 0u);
}

// What the host keeps reaches the clients that are here and each that joins later, who can tell it from something happening now.
TEST(NetBackend, AKeptMessageReachesWhoeverJoinsLater)
{
    FBackendSession Session;
    ECS::TEventReader<SNetLookMessage> Here;
    ECS::TEventReader<SNetLookMessage> Late;
    for (const uint32 Buttons : { 1u, 2u })
    {
        SNetLookMessage Message;
        Message.Buttons = Buttons;
        EXPECT_TRUE(Session.Host.Net->Keep(Message, 5));
    }
    EXPECT_FALSE(Session.First.Net->Keep(SNetLookMessage(), 5)) << "only a host keeps anything";
    Session.Frame();
    TVector<uint32> Heard;
    for (const SNetLookMessage& Message : ECS::ReadEvents(Session.First.World->GetEvents(), Here))
    {
        EXPECT_FALSE(Message.bKept);
        Heard.Add(Message.Buttons);
    }
    EXPECT_EQ(Heard, (TVector<uint32>{ 1u, 2u }));

    for (const SNetLookMessage& Message : ECS::ReadEvents(Session.Second.World->GetEvents(), Late)) { (void)Message; }
    Session.Host.Backend().NotifyClientJoined(2);
    Session.Frame();
    Session.Host.Net->DispatchSessionEvents();
    Session.Frame();
    Heard.Reset();
    for (const SNetLookMessage& Message : ECS::ReadEvents(Session.Second.World->GetEvents(), Late))
    {
        EXPECT_TRUE(Message.bKept);
        Heard.Add(Message.Buttons);
    }
    EXPECT_EQ(Heard, (TVector<uint32>{ 2u })) << "only the newest of the key";
}

// Systems that run at once finish in any order, and what they send still arrives in the order they were scheduled.
TEST(NetBackend, WhatParallelSystemsSendGoesOutAtTheFlushInScheduleOrder)
{
    FBackendSession Session;
    const auto SendAs = [&](uint32 Order, uint32 Buttons)
    {
        const ECS::FCommandBus::FDeferScope Defer(true, Order);
        SNetLookMessage Message;
        Message.Buttons = Buttons;
        EXPECT_TRUE(Session.Host.Net->Send(ENetMessageTarget::Everyone, Message));
    };
    SendAs(2, 2);
    SendAs(1, 1);
    Session.Frame();
    ECS::TEventReader<SNetLookMessage> Here;
    ECS::TEventReader<SNetLookMessage> There;
    EXPECT_TRUE(ECS::ReadEvents(Session.First.World->GetEvents(), There).IsEmpty()) << "nothing leaves before the flush";

    Session.Host.World->FlushCommands();
    Session.Frame();
    for (const auto& [World, Reader] : { TPair<CWorld*, ECS::TEventReader<SNetLookMessage>*>{ Session.Host.World.Get(), &Here }, TPair<CWorld*, ECS::TEventReader<SNetLookMessage>*>{ Session.First.World.Get(), &There } })
    {
        TVector<uint32> Heard;
        for (const SNetLookMessage& Message : ECS::ReadEvents(World->GetEvents(), *Reader))
        {
            Heard.Add(Message.Buttons);
        }
        EXPECT_EQ(Heard, (TVector<uint32>{ 1u, 2u }));
    }
}

TEST(NetBackend, AParallelSystemMayHandOverAnEntityAndKeepOrForgetAMessage)
{
    FBackendSession Session;
    const ECS::FEntity OnHost = Session.Host.Registry().Create();
    Session.Host.Backend().BindEntity(OnHost, 10);
    {
        const ECS::FCommandBus::FDeferScope Defer(true, 1);
        EXPECT_TRUE(Session.Host.Net->SetOwner(OnHost, 1));
        Session.Host.Net->Keep(SNetLookMessage(), 5);
        Session.Host.Net->Keep(SNetLookMessage(), 6);
        Session.Host.Net->Forget<SNetLookMessage>(5);
    }
    EXPECT_EQ(Session.Host.Net->GetOwner(OnHost), 0u);
    Session.Host.World->FlushCommands();
    EXPECT_EQ(Session.Host.Net->GetOwner(OnHost), 1u);
    EXPECT_FALSE(Session.Host.Net->Forget<SNetLookMessage>(5));
    EXPECT_TRUE(Session.Host.Net->Forget<SNetLookMessage>(6));
}

TEST(NetBackend, AMessageSentNearSomewhereReachesOnlyTheClientsThere)
{
    FBackendSession Session;
    const auto Place = [&](uint32 NetId, uint32 Owner, float Along)
    {
        const ECS::FEntity Pawn = Session.Host.Registry().Create();
        Session.Host.Registry().Emplace<STransformComponent>(Pawn);
        Session.Host.World->SetEntityTransform(Pawn, FTransform(FVector3(Along, 0.0f, 0.0f)));
        Session.Host.Backend().BindEntity(Pawn, NetId, Owner);
    };
    Place(10, 1, 20.0f);
    Place(11, 2, 200.0f);
    Session.Host.Backend().Sent.Reset();
    EXPECT_TRUE(Session.Host.Net->SendNear(SNetLookMessage(), FVector3(0.0f), 100.0f, ENetFlags::Unreliable));
    ASSERT_EQ(Session.Host.Backend().Sent.Num(), 1);
    EXPECT_EQ(Session.Host.Backend().Sent[0].Connection, 1u);
    EXPECT_FALSE(Session.Host.Backend().Sent[0].bReliable);
}

// A seated player's look and buttons have no moves to ride along with, so the look system carries them to the host.
TEST(NetBackend, ASeatedPlayersLookAndButtonsReachTheHost)
{
    FBackendSession Session;
    const ECS::FEntity OnHost   = Session.Host.Registry().Create();
    const ECS::FEntity OnClient = Session.First.Registry().Create();
    Session.Host.Backend().BindEntity(OnHost, 10, 1);
    Session.First.Backend().BindEntity(OnClient, 10, 1);
    Session.Host.Registry().Emplace<SCharacterControllerComponent>(OnHost);
    SCharacterControllerComponent& Held = Session.First.Registry().Emplace<SCharacterControllerComponent>(OnClient);
    Held.SetLook(40.0f, 5.0f);
    Held.Buttons = 6;

    const auto Run = [](FBackendWorld& In)
    {
        const TStrongObjectPtr<CNetLookSystem> System = NewObject<CNetLookSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        System->SetOwningWorld(In.World.Get());
        System->ConfigureSystem();
        const SSystemContext& Context = FWorldTestAccess::SystemContext(*In.World);
        ASSERT_TRUE(System->HasWork(Context)) << "a world with a controller is never skipped";
        System->OnUpdate(Context);
    };
    Run(Session.First);
    Session.Frame();
    Run(Session.Host);

    const SCharacterControllerComponent& Seen = std::as_const(Session.Host.Registry()).Get<SCharacterControllerComponent>(OnHost);
    EXPECT_FLOAT_EQ(Seen.LookInput.x, 40.0f);
    EXPECT_FLOAT_EQ(Seen.LookInput.y, 5.0f);
    EXPECT_EQ(Seen.Buttons, 6u);
}

TEST(NetBackend, EveryLevelIsToldWhoIsAlreadyHere)
{
    FBackendWorld First(ENetMode::ListenServer);
    First.Frame();
    First.Backend().NotifyClientJoined(4);
    const TStrongObjectPtr<CNetBackend> Carried = Detach(First);
    FBackendWorld Next(ENetMode::ListenServer, Cast<CNetBackendTest>(Carried.Get()));
    ECS::TEventReader<SNetSessionEvent> Reader;
    DrainSession(*Next.World, Reader);
    Next.Frame();
    const TVector<SNetSessionEvent> Events = DrainSession(*Next.World, Reader);
    ASSERT_EQ(Events.Num(), 1);
    EXPECT_EQ(Events[0].Kind, ENetSessionEventKind::ClientJoined);
    EXPECT_EQ(Events[0].ConnectionId, 4u);
}

// A client keeps what is its own from one level to the next, and leaves what the host will send it again.
TEST(NetBackend, AClientCarriesOnlyItsOwnPersistentEntities)
{
    STransformComponent::StaticStruct();
    SPersistentComponent::StaticStruct();
    FBackendWorld From(ENetMode::Client);
    From.Frame();
    From.Backend().NotifyJoinedHost(1);
    const auto Persistent = [&]
    {
        const ECS::FEntity Entity = From.Registry().Create();
        From.Registry().Emplace<STransformComponent>(Entity);
        From.Registry().Emplace<SPersistentComponent>(Entity);
        return Entity;
    };
    Persistent();
    From.Backend().BindEntity(Persistent(), 10, 1);

    FPersistentCarry Carry;
    Carry.Lift(From.World.Get());
    FBackendWorld To(ENetMode::Standalone);
    Carry.Land(To.World.Get());
    EXPECT_EQ(To.Registry().NumEntities(), 1);
}

// Bytes from the network are whatever someone sent, so none of them may be trusted to be whole.
TEST(NetBackend, DamagedPacketsAreDropped)
{
    FBackendSession Session;
    CEntityScriptSyncTest* OnHost   = Session.Host.AddScript<CEntityScriptSyncTest>(10, 0);
    CEntityScriptSyncTest* OnClient = Session.First.AddScript<CEntityScriptSyncTest>(10, 0);
    CEntityScriptRpcTest*  Owned    = Session.First.AddScript<CEntityScriptRpcTest>(11, 1);
    CEntityScriptRpcTest*  Hosted   = Session.Host.AddScript<CEntityScriptRpcTest>(11, 1);
    OnHost->Health = 40;
    Owned->Ping(1, "one");
    Session.Host.Backend().SendEntityState(OnHost->GetOwningEntity(), 2);
    const TVector<uint8> Rpc   = Session.First.Backend().Sent.Last().Bytes;
    const TVector<uint8> State = Session.Host.Backend().Sent.Last().Bytes;

    for (int32 Size = 0; Size < State.Num(); ++Size)
    {
        TVector<uint8> Cut = State;
        Cut.SetNum(Size);
        Session.First.Backend().Receive(0, Cut);
        ASSERT_TRUE(OnClient->Health == 100 || OnClient->Health == 40) << "a field lands whole or not at all";
    }
    for (int32 Byte = 0; Byte < Rpc.Num(); ++Byte)
    {
        TVector<uint8> Bent = Rpc;
        Bent[Byte] ^= 0xFF;
        Session.Host.Backend().Receive(1, Bent);
    }
    Session.Host.Backend().Receive(99, Rpc);
    Session.Frame();
    EXPECT_GE(Hosted->Received.Num(), 1) << "the whole one still ran";

    Session.First.Backend().Receive(0, State);
    Session.Frame();
    EXPECT_EQ(OnClient->Health, 40);
}

// A long session binds and destroys far more entities than it ever holds at once.
TEST(NetBackend, ForgetsTheIdsOfDestroyedEntities)
{
    FBackendWorld World(ENetMode::ListenServer);
    ECS::FRegistry& Registry = World.Registry();
    for (uint32 NetId = 1; NetId <= 5000; ++NetId)
    {
        const ECS::FEntity Entity = Registry.Create();
        World.Backend().BindEntity(Entity, NetId);
        ASSERT_EQ(World.Net->NetIdToEntity(NetId), Entity);
        Registry.Destroy(Entity);
        ASSERT_EQ(World.Net->NetIdToEntity(NetId), ECS::NullEntity);
    }
    EXPECT_LT(World.Backend().GetNumBound(), 600);
}

TEST(NetRemoteMovement, FeedsPosesAndIgnoresAnEntityThisPeerOwns)
{
    FBackendWorld World(ENetMode::Client);
    World.Frame();
    World.Backend().NotifyJoinedHost(1);
    ECS::FRegistry& Registry = World.Registry();

    // Netcode that never binds its entities still gets smoothing.
    const ECS::FEntity Loose = Registry.Create();
    Registry.Emplace<STransformComponent>(Loose);
    World.Net->AddRemotePose(Loose, 1.0, FVector3(1.0f, 0.0f, 0.0f), FQuat::Identity());
    World.Net->AddRemotePose(Loose, 0.9, FVector3(9.0f, 0.0f, 0.0f), FQuat::Identity());
    ASSERT_TRUE(Registry.HasAll<FNetInterpolation>(Loose));
    EXPECT_EQ(Registry.Get<FNetInterpolation>(Loose).Ring.Count, 1) << "a pose from the past is dropped";
    EXPECT_TRUE(Registry.HasAny<SNetDrivenTransformTag>(Loose));
    EXPECT_DOUBLE_EQ(Registry.Ctx().Get<FNetInterpClock>().LatestServerTime, 1.0);

    const ECS::FEntity Mine = Registry.Create();
    Registry.Emplace<STransformComponent>(Mine);
    World.Backend().BindEntity(Mine, 5, 1);
    World.Net->AddRemotePose(Mine, 1.0, FVector3(1.0f, 0.0f, 0.0f), FQuat::Identity());
    EXPECT_FALSE(Registry.HasAll<FNetInterpolation>(Mine)) << "the server's echo of this peer's own movement";

    World.Net->StopRemoteMovement(Loose);
    EXPECT_FALSE(Registry.HasAll<FNetInterpolation>(Loose));
    EXPECT_FALSE(Registry.HasAny<SNetDrivenTransformTag>(Loose));
}

// Physics would drag a crate down between the poses it is given, and takes it over again when it is let go.
TEST(NetRemoteMovement, HoldsTheBodyStillAndGivesItBack)
{
    if (Physics::GetPhysicsContext() == nullptr)
    {
        Physics::Initialize();
    }
    FBackendWorld World(ENetMode::Client);
    ECS::FRegistry& Registry = World.Registry();
    World.World->EnsurePhysicsScene();
    const ECS::FEntity Crate = Registry.Create();
    Registry.Emplace<STransformComponent>(Crate);
    Registry.Emplace<SRigidBodyComponent>(Crate).BodyType = EBodyType::Dynamic;
    Registry.Emplace<SBoxColliderComponent>(Crate);

    const auto Step = [&]
    {
        World.Net->DispatchSessionEvents();
        World.World->GetPhysicsScene()->Update(FrameDt);
    };
    World.Net->AddRemotePose(Crate, 1.0, FVector3(0.0f), FQuat::Identity());
    for (int32 Frame = 0; Frame < 30; ++Frame)
    {
        Step();
    }
    EXPECT_EQ(Registry.Get<SRigidBodyComponent>(Crate).BodyType, EBodyType::Kinematic);
    EXPECT_NEAR(World.World->GetPhysicsScene()->GetBodyPosition(Crate).y, 0.0f, 0.02f);

    World.Net->StopRemoteMovement(Crate);
    for (int32 Frame = 0; Frame < 30; ++Frame)
    {
        Step();
    }
    EXPECT_EQ(Registry.Get<SRigidBodyComponent>(Crate).BodyType, EBodyType::Dynamic);
    EXPECT_LT(World.World->GetPhysicsScene()->GetBodyPosition(Crate).y, -0.5f) << "it falls on its own again";
}

// The same rules through C#, where a message is raw bytes and a callback finds its world by what it was called on.
class FManagedNetTest : public ::testing::Test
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

// Naming it anew on the way proves the receiver read it, rather than the number the name goes by in this process.
TEST_F(FManagedNetTest, ACSharpMessageCrossesFieldByField)
{
    auto* Fill    = (int32(*)(uint32*, uint8*, int32))DotNet::ResolveManagedExport("Test_NetMessageTypes");
    auto* Arrived = (int32(*)(const void*, uint32, const FName*))DotNet::ResolveManagedExport("Test_NetMessageArrived");
    ASSERT_NE(Fill, nullptr);
    ASSERT_NE(Arrived, nullptr);
    uint32 Types[2] = {};
    alignas(16) uint8 Message[64] = {};
    ASSERT_GT(Fill(Types, Message, sizeof(Message)), 0);

    TVector<uint8> Bytes;
    FNetArchive Writer(Bytes);
    Writer.NameToNetIndex  = [](const FName& Name) { return Name == FName("NetProbe.Label") ? 1u : 0u; };
    Writer.EntityToNetGUID = [](uint32 Entity) { return Entity == ECS::NullEntity.Value ? 0u : Entity; };
    ASSERT_TRUE(NetMessages::Write(Writer, static_cast<ECS::FComponentTypeID>(Types[0]), Message));
    EXPECT_LE(Writer.TellBits(), 32 + 3 + 8 + 8 + 1 + 4 + 3 + 5 + 8 + 32 + 24);

    ECS::FRegistry Registry;
    ECS::FEventQueues Events(Registry);
    FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
    Reader.NetIndexToName  = [](uint32 Index, FName& Out) { Out = Index == 1u ? FName("SetProbe.Label") : FName(); };
    Reader.NetGUIDToEntity = [](uint32 Guid) { return Guid; };
    NetMessages::Read(Reader, Events, 7);
    Events.Commit();
    uint64 Cursor = 0;
    const ECS::FEventRuns Runs = Events.Get(static_cast<ECS::FComponentTypeID>(Types[0])).Read(Cursor);
    ASSERT_EQ(Runs.Num(), 1u);
    const FName Label("SetProbe.Label");
    EXPECT_EQ(Arrived(Runs.First.Data, 7, &Label), 0);

    TVector<uint8> Nothing;
    FNetArchive Refused(Nothing);
    EXPECT_FALSE(NetMessages::Write(Refused, static_cast<ECS::FComponentTypeID>(Types[1]), Message));
}

TEST_F(FManagedNetTest, ACSharpBackendSeesTheWorldItRunsFor)
{
    auto* Sees = (int32(*)(void*, void*))DotNet::ResolveManagedExport("Test_BackendSeesItsWorld");
    ASSERT_NE(Sees, nullptr);
    FBackendWorld World(ENetMode::Standalone);
    EXPECT_EQ(Sees(&World.Backend(), World.World.Get()), 1);
}
