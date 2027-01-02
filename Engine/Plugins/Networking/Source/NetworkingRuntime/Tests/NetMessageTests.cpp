#include <gtest/gtest.h>

#include <bit>
#include <limits>

#include "Components/NetworkComponent.h"
#include "Core/Serialization/NetArchive.h"
#include "Memory/Memcpy.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Net/NetworkSystemInternal.h"
#include "Net/ScriptRepState.h"
#include "SaveGame/SaveGameEvents.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "Systems/NetworkSystem.h"
#include "World/ECS/EventQueue.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/NetLookSystem.h"
#include "World/Subsystems/WorldSettings.h"

using namespace Lumina;

namespace
{
    // Laid out the way a C# struct with a Connection Sender, an FEntity and a uint is.
    struct FScriptPing
    {
        uint32 Sender  = 0;
        uint32 Target  = 0;
        uint32 Payload = 0;
    };

    constexpr uint32 kSenderOffset = offsetof(FScriptPing, Sender);
    constexpr uint32 kTargetOffset = offsetof(FScriptPing, Target);
    constexpr uint32 kClientConnection = 5u;

    FScriptNetMessageLayout PingLayout()
    {
        FScriptNetMessageLayout Layout{ .SenderOffset = kSenderOffset };
        Layout.Fields.Add({ kTargetOffset, 4u, EScriptNetField::Entity });
        Layout.Fields.Add({ offsetof(FScriptPing, Payload), 4u, EScriptNetField::Unsigned });
        return Layout;
    }

    uint32 GuidOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return Registry.Get<ECS::Read<SNetworkComponent>>(Entity).NetGUID.Value;
    }

    TVector<FScriptPing> ReadPings(ECS::FEventQueues& Events, ECS::FComponentTypeID TypeID)
    {
        Events.Commit();
        uint64 Cursor = 0;
        const ECS::FEventRuns Runs = Events.Get(TypeID).Read(Cursor);
        TVector<FScriptPing> Out;
        for (const ECS::FEventRun& Run : { Runs.First, Runs.Second })
        {
            for (uint32 Index = 0; Index < Run.Count; ++Index)
            {
                FScriptPing Ping;
                Memory::Memcpy(&Ping, static_cast<const uint8*>(Run.Data) + Index * Runs.Stride, sizeof(FScriptPing));
                Out.Add(Ping);
            }
        }
        return Out;
    }

    class NetSyncChanges : public testing::Test
    {
    protected:

        // The engine binds every component type at startup, which a test run on its own has not done.
        static void SetUpTestSuite()
        {
            SNameComponent::StaticStruct();
            SNetworkComponent::StaticStruct();
            SCharacterControllerComponent::StaticStruct();
        }

        ECS::FEntity CreateNetworked()
        {
            const ECS::FEntity Entity = Server.Create();
            Server.Emplace<SNetworkComponent>(Entity).NetGUID = State.GuidTable.AllocateDynamic();
            return Entity;
        }

        // Spawns it on some client, after which its changes are news.
        void Tell(ECS::FEntity Entity)
        {
            NetworkSystemInternal::MarkSyncChanges(Server, State);
            TVector<uint8> Spawn;
            NetworkSystemInternal::WriteSpawnMessage(Server, State, Entity,
                FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), ENetRecipient::Anyone, Spawn);
        }

        template<typename T>
        uint32 WireOf() const
        {
            return static_cast<uint32>(State.ReplTypes.TypeIdToIndex[static_cast<int32>(ECS::GetComponentTypeID<T>())]);
        }

        // Whether the last send told of the component as a whole, and as gone.
        template<typename T>
        bool SentWhole(ECS::FEntity Entity) const
        {
            const FRepFieldSnapshot* Snapshot = Server.Get<ECS::Read<FComponentRepState>>(Entity).LastSent.Find(WireOf<T>());
            return Snapshot != nullptr && Snapshot->WholeAt == State.PropertyChange;
        }
        template<typename T>
        bool SentRemoved(ECS::FEntity Entity) const
        {
            return Algo::AnyOf(Server.Get<ECS::Read<FComponentRepState>>(Entity).Removed,
                [this](const FComponentRepState::FRemoved& Lost) { return Lost.WireIndex == WireOf<T>() && Lost.At == State.PropertyChange; });
        }

        // One host tick, returning how many entities it had news of.
        int32 Send()
        {
            NetworkSystemInternal::MarkSyncChanges(Server, State);
            NetworkSystemInternal::ReplicateDirtyProperties(Server, State);
            return State.ChangedGuids.Num();
        }

        ECS::FRegistry Server;
        FNetWorldState State;
    };
}

// A pure ECS game writes its replicated components like any others, and the host still finds what to resend.
TEST_F(NetSyncChanges, AWriteToASyncFieldMarksItsEntityDirty)
{
    const ECS::FEntity Networked = CreateNetworked();
    Server.Emplace<SNameComponent>(Networked);
    const ECS::FEntity LocalOnly = Server.Create();
    Server.Emplace<SNameComponent>(LocalOnly);

    NetworkSystemInternal::MarkSyncChanges(Server, State);
    Server.Patch<SNameComponent>(Networked);
    NetworkSystemInternal::MarkSyncChanges(Server, State);
    EXPECT_FALSE(Server.HasAll<FNetDirty>(Networked)) << "no client has it yet, and its spawn carries it all";

    Tell(Networked);
    NetworkSystemInternal::MarkSyncChanges(Server, State);
    EXPECT_FALSE(Server.HasAll<FNetDirty>(Networked)) << "nothing was written since the spawn";

    Server.Patch<SNameComponent>(LocalOnly);
    NetworkSystemInternal::MarkSyncChanges(Server, State);
    EXPECT_FALSE(Server.HasAll<FNetDirty>(LocalOnly)) << "an entity without SNetworkComponent never replicates";

    Server.Patch<SNameComponent>(Networked);
    NetworkSystemInternal::MarkSyncChanges(Server, State);
    EXPECT_TRUE(Server.HasAll<FNetDirty>(Networked));
}

// The host reads every networked entity each tick to place it, which is not news of any of them.
TEST_F(NetSyncChanges, GatheringWhereEverythingIsMarksNothingChanged)
{
    const ECS::FEntity Networked = CreateNetworked();
    Server.EmplaceOrReplace<STransformComponent>(Networked);
    Tell(Networked);

    FNetRecords Records;
    NetGraph::UpdateRecords(Server, SDefaultWorldSettings{}, Records, 1.0);
    NetworkSystemInternal::MarkSyncChanges(Server, State);
    EXPECT_FALSE(Server.HasAll<FNetDirty>(Networked));
}

// Moving a character writes components that sync nothing, which must not send an update to every player who sees it.
TEST_F(NetSyncChanges, AWriteToAComponentWithNothingToSyncSendsNothing)
{
    const ECS::FEntity Networked = CreateNetworked();
    Server.Emplace<SCharacterControllerComponent>(Networked);
    Tell(Networked);

    Server.Patch<SCharacterControllerComponent>(Networked);
    NetworkSystemInternal::MarkSyncChanges(Server, State);
    EXPECT_FALSE(Server.HasAll<FNetDirty>(Networked)) << "it is not even compared";

    Server.Get<SNetworkComponent>(Networked).NetUpdateFrequency = 12.0f;
    EXPECT_EQ(Send(), 1);

    Server.Patch<SNetworkComponent>(Networked);
    EXPECT_EQ(Send(), 0) << "a synced component written with the value it had is no news either";
    EXPECT_FALSE(Server.HasAll<FNetDirty>(Networked));
}

TEST_F(NetSyncChanges, GainingOrLosingAComponentWithNothingToSyncIsSent)
{
    const ECS::FEntity Networked = CreateNetworked();
    Tell(Networked);
    ASSERT_EQ(Send(), 0);

    Server.Emplace<SCharacterControllerComponent>(Networked);
    ASSERT_EQ(Send(), 1);
    EXPECT_TRUE(SentWhole<SCharacterControllerComponent>(Networked)) << "the clients already here learn of it, as a later joiner would";
    EXPECT_EQ(Send(), 0);

    Server.Remove<SCharacterControllerComponent>(Networked);
    ASSERT_EQ(Send(), 1);
    EXPECT_TRUE(SentRemoved<SCharacterControllerComponent>(Networked));
    EXPECT_EQ(Send(), 0);
}

// It came with the spawn and never changed, so only the spawn says the clients have it.
TEST_F(NetSyncChanges, LosingAComponentThatNeverChangedIsSent)
{
    const ECS::FEntity Networked = CreateNetworked();
    Server.Emplace<SCharacterControllerComponent>(Networked);
    Tell(Networked);

    Server.Remove<SCharacterControllerComponent>(Networked);
    ASSERT_EQ(Send(), 1);
    EXPECT_TRUE(SentRemoved<SCharacterControllerComponent>(Networked));
}

// Clients keep the old component's values otherwise, since each field may well be what it was.
TEST_F(NetSyncChanges, AComponentReplacedBetweenSendsIsSentWhole)
{
    const ECS::FEntity Networked = CreateNetworked();
    Server.Emplace<SCharacterControllerComponent>(Networked);
    Tell(Networked);
    ASSERT_EQ(Send(), 0);

    Server.Remove<SCharacterControllerComponent>(Networked);
    Server.Emplace<SCharacterControllerComponent>(Networked);
    ASSERT_EQ(Send(), 1);
    EXPECT_TRUE(SentWhole<SCharacterControllerComponent>(Networked));
    EXPECT_EQ(Send(), 0);
}

// Watching a pool stamps all of it, and a write that lands on that same tick is still a change.
TEST_F(NetSyncChanges, AWriteRightAfterTheSpawnIsSent)
{
    const ECS::FEntity Networked = CreateNetworked();
    Tell(Networked);
    Server.Get<SNetworkComponent>(Networked).NetUpdateFrequency = 12.0f;
    EXPECT_EQ(Send(), 1);
    EXPECT_EQ(Send(), 0);
}

// A spawn is one client's news, and the clients already here are still owed the change it was written with.
TEST_F(NetSyncChanges, SpawningAnEntityForOneClientKeepsTheChangeTheOthersAreOwed)
{
    const ECS::FEntity Networked = CreateNetworked();
    Tell(Networked);

    Server.Get<SNetworkComponent>(Networked).NetUpdateFrequency = 12.0f;
    TVector<uint8> Spawn;
    NetworkSystemInternal::WriteSpawnMessage(Server, State, Networked,
        FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), ENetRecipient::Anyone, Spawn);
    EXPECT_EQ(Send(), 1);
}

TEST_F(NetSyncChanges, AttachingAnEntityIsSentThoughNoFieldChanged)
{
    const ECS::FEntity Child  = CreateNetworked();
    const ECS::FEntity Parent = CreateNetworked();
    Tell(Child);
    Tell(Parent);
    ASSERT_EQ(Send(), 0);

    Server.AttachChild(Child, Parent);
    NetworkSystemInternal::MarkDirty(Server, Child).bReparented = true;
    EXPECT_EQ(Send(), 1);

    NetworkSystemInternal::MarkDirty(Server, Child);
    EXPECT_EQ(Send(), 0);
}

// A C# message crosses as raw bytes, so its sender is rewritten and its entity travels as a net GUID.
TEST(NetMessages, AScriptMessageArrivesWithItsSenderAndTheReceiversEntity)
{
    const ECS::FComponentTypeID TypeID = ECS::AcquireScriptEventType(FName("cs:NetMessageTests.Ping"), sizeof(FScriptPing), alignof(FScriptPing));
    ASSERT_NE(TypeID, ECS::InvalidComponentTypeID);
    Scripting::FManagedTypeRegistry::Get().GetNetMessages().RegisterScript(TypeID, PingLayout(), "Sender:UInt32;Target:FEntity;Payload:UInt32;");

    ECS::FRegistry Server;
    FNetWorldState ServerState;
    ServerState.Registry = &Server;
    const ECS::FEntity Crate = Server.Create();
    Server.Emplace<STransformComponent>(Crate);
    Server.Emplace<SNetworkComponent>(Crate);
    NetworkSystemInternal::MaintainDynamicLifetime(Server, ServerState);

    ECS::FRegistry Client;
    FNetWorldState& ClientState = Client.Ctx().Emplace<FNetWorldState>();
    {
        TVector<uint8> Spawn;
        NetworkSystemInternal::WriteSpawnMessage(Server, ServerState, Crate, FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), ENetRecipient::Anyone, Spawn);
        NetworkSystemInternal::ApplySpawnEntity(Client, ClientState, Spawn.GetData(), static_cast<SIZE_T>(Spawn.Num()));
    }
    const ECS::FEntity ClientCrate = ClientState.GuidTable.Find(SNetGUID{ GuidOf(Server, Crate) });
    ASSERT_NE(ClientCrate, ECS::NullEntity);

    const FScriptPing Sent{ .Sender = 99u, .Target = static_cast<uint32>(Crate.Value), .Payload = 0xC0FFEEu };
    TVector<uint8> Msg;
    FNetArchive Writer(Msg);
    Net::BindEntityIds(Writer, ServerState);
    uint8 Type = static_cast<uint8>(ENetMessage::EventMessage);
    Writer << Type;
    ASSERT_TRUE(NetMessages::Write(Writer, TypeID, &Sent));

    ECS::FEventQueues Events(Client);
    ClientState.Events = &Events;
    NetworkSystemInternal::ApplyEventMessage(ClientState, kClientConnection, Msg.GetData(), static_cast<SIZE_T>(Msg.Num()));

    const TVector<FScriptPing> Arrived = ReadPings(Events, TypeID);
    ASSERT_EQ(Arrived.Num(), 1);
    EXPECT_EQ(Arrived[0].Sender, kClientConnection) << "the claimed sender is never trusted";
    EXPECT_EQ(Arrived[0].Target, static_cast<uint32>(ClientCrate.Value));
    EXPECT_EQ(Arrived[0].Payload, 0xC0FFEEu);
}

namespace
{
    constexpr uint32 kFarConnection   = 6u;
    constexpr uint32 kNoPawnConnection = 7u;

    // A host with a client near the middle of the map, one far from it, and one whose character is still to come.
    struct FMessageHost
    {
        FMessageHost()
        {
            State.Registry = &Registry;
            State.ReadyClientIds = { kClientConnection, kFarConnection, kNoPawnConnection };
            for (const uint32 Client : State.ReadyClientIds)
            {
                State.ClientViews[Client].bJoined = true;
                State.ClientViews[Client].NextServiceTime = 1000.0;
            }
            State.Records.Slots.SetNum(2);
            State.Records.Slots[0].WorldPos = FVector3(20.0f, 0.0f, 0.0f);
            State.Records.Slots[1].WorldPos = FVector3(200.0f, 0.0f, 0.0f);
            State.Records.OwnerToRecord[kClientConnection] = 0;
            State.Records.OwnerToRecord[kFarConnection]    = 1;
        }

        bool Queue(ECS::FEntity Named, bool bReliable = true)
        {
            SNetLookMessage Message;
            Message.Entity = Named;
            return NetworkSystemInternal::QueueEventMessage(State, State.ReadyClientIds, bReliable, ECS::GetComponentTypeID<SNetLookMessage>(), &Message);
        }

        ECS::FRegistry Registry;
        FNetWorldState State;
    };
}

TEST(NetMessages, OneSentNearSomewhereReachesTheClientsThereAndThoseWithNoCharacterYet)
{
    const FMessageHost Host;
    FNetMessageRoute Route;
    EXPECT_EQ(NetworkSystemInternal::ClientsReachedBy(Host.State, Route).Num(), 3);
    Route.Range = 100.0f;
    EXPECT_EQ(NetworkSystemInternal::ClientsReachedBy(Host.State, Route), (TVector<uint32>{ kClientConnection, kNoPawnConnection }));
}

TEST(NetMessages, AnUnreliableOneTravelsWithTheUnreliableCalls)
{
    FMessageHost Host;
    ASSERT_TRUE(Host.Queue(ECS::NullEntity, false));
    EXPECT_FALSE(Host.State.PendingUnreliable[kClientConnection].IsEmpty());
    EXPECT_TRUE(Host.State.PendingMessages[kClientConnection].IsEmpty());
    EXPECT_EQ(Host.State.ClientViews[kClientConnection].NextServiceTime, 1000.0) << "it names nothing, so nobody has to hear of anything first";
}

// Something spawned this frame would otherwise have no id until the frame ends, and arrive as naming nothing.
TEST(NetMessages, OneAboutAnEntitySpawnedThisFrameNamesItAndHasItSentFirst)
{
    FMessageHost Host;
    Host.State.ClientViews[kClientConnection].LastServiceTime = 990.0;
    const ECS::FEntity Crate = Host.Registry.Create();
    Host.Registry.Emplace<SNetworkComponent>(Crate);
    const ECS::FEntity Lid = Host.Registry.Create();
    Host.Registry.AttachChild(Lid, Crate);

    ASSERT_TRUE(Host.Queue(Crate));
    const uint32 Guid = GuidOf(Host.Registry, Crate);
    EXPECT_NE(Guid, 0u);
    EXPECT_NE(GuidOf(Host.Registry, Lid), 0u) << "what hangs from it is named with it";
    EXPECT_EQ(Host.State.ClientViews[kClientConnection].NextServiceTime, 990.0) << "due now without losing its turn, and spawns go out ahead of messages";

    NetworkSystemInternal::MaintainDynamicLifetime(Host.Registry, Host.State);
    EXPECT_EQ(GuidOf(Host.Registry, Crate), Guid) << "the end of the frame keeps the id it was given";

    // Once a client has been serviced since, it is told again only in its own turn.
    FNetClientView& View = Host.State.ClientViews[kClientConnection];
    View.UnseenGuid      = Host.State.GuidTable.NextDynamic;
    View.NextServiceTime = 1000.0;
    ASSERT_TRUE(Host.Queue(Crate));
    EXPECT_EQ(View.NextServiceTime, 1000.0);
}

// A peer could name any event type by its hash, so only real messages may be raised on arrival.
// No distance to NaN is ever too far, so a host that took one from a client would let it past its own checks.
TEST(NetMessages, AHostDropsAClientsMessageWithANumberThatIsNone)
{
    const ECS::FComponentTypeID TypeID = ECS::GetComponentTypeID<SNetLookMessage>();
    ECS::FRegistry Registry;
    ECS::FEventQueues Events(Registry);
    uint64 Cursor = 0;
    const auto Arrives = [&](float Pitch, uint32 Sender)
    {
        SNetLookMessage Sent;
        Sent.Look = FVector2(0.0f, Pitch);
        TVector<uint8> Bytes;
        FNetArchive Writer(Bytes);
        EXPECT_TRUE(NetMessages::Write(Writer, TypeID, &Sent));
        FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        NetMessages::Read(Reader, Events, Sender);
        Events.Commit();
        return Events.Get(TypeID).Read(Cursor).Num() == 1u;
    };
    EXPECT_TRUE(Arrives(12.0f, kClientConnection));
    EXPECT_FALSE(Arrives(std::numeric_limits<float>::quiet_NaN(), kClientConnection));
    EXPECT_FALSE(Arrives(std::numeric_limits<float>::infinity(), kClientConnection));
    EXPECT_TRUE(Arrives(std::numeric_limits<float>::infinity(), 0u)) << "a client takes the host's word";
}

TEST(NetMessages, AHostDropsAClientsScriptMessageWithANumberThatIsNone)
{
    const ECS::FComponentTypeID TypeID = ECS::AcquireScriptEventType(FName("cs:NetMessageTests.Charge"), sizeof(FScriptPing), alignof(FScriptPing));
    FScriptNetMessageLayout Layout{ .SenderOffset = kSenderOffset };
    Layout.Fields.Add({ offsetof(FScriptPing, Payload), 4u, EScriptNetField::Real });
    Scripting::FManagedTypeRegistry::Get().GetNetMessages().RegisterScript(TypeID, Move(Layout), "Sender:UInt32;Target:UInt32;Payload:Single;");

    ECS::FRegistry Registry;
    ECS::FEventQueues Events(Registry);
    const auto Arrived = [&](float Charge)
    {
        const FScriptPing Sent{ .Payload = std::bit_cast<uint32>(Charge) };
        TVector<uint8> Bytes;
        FNetArchive Writer(Bytes);
        EXPECT_TRUE(NetMessages::Write(Writer, TypeID, &Sent));
        FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        NetMessages::Read(Reader, Events, kClientConnection);
        return ReadPings(Events, TypeID).Num();
    };
    EXPECT_EQ(Arrived(std::numeric_limits<float>::quiet_NaN()), 0);
    EXPECT_EQ(Arrived(0.5f), 1);
}

TEST(NetMessages, AnEngineEventIsNeitherSentNorRaised)
{
    const ECS::FComponentTypeID EngineEvent = ECS::GetComponentTypeID<SSaveGameRequestEvent>();
    FNetWorldState State;
    SSaveGameRequestEvent Request;
    TVector<uint8> Msg;
    FNetArchive Refused(Msg);
    EXPECT_FALSE(NetMessages::Write(Refused, EngineEvent, &Request));

    TVector<uint8> Forged;
    FNetArchive Writer(Forged);
    uint8 Type = static_cast<uint8>(ENetMessage::EventMessage);
    Writer << Type;
    uint32 WireId = FNetMessageTypes::WireIdOf(ECS::FComponentTypeRegistry::Get().GetInfo(EngineEvent).Name);
    Writer.SerializeBits(&WireId, 32);

    ECS::FRegistry Registry;
    ECS::FEventQueues Events(Registry);
    State.Events = &Events;
    NetworkSystemInternal::ApplyEventMessage(State, kClientConnection, Forged.GetData(), static_cast<SIZE_T>(Forged.Num()));
    Events.Commit();
    uint64 Cursor = 0;
    EXPECT_EQ(Events.Get(EngineEvent).Read(Cursor).Num(), 0u);
}

// A peer whose C# struct has other fields must not know the message at all, since the same bytes would mean something else to it.
TEST(NetMessages, AScriptMessageWithOtherFieldsGoesByAnotherId)
{
    const ECS::FComponentTypeID TypeID = ECS::AcquireScriptEventType(FName("cs:NetMessageTests.Reshaped"), sizeof(FScriptPing), alignof(FScriptPing));
    FNetMessageTypes Types;
    Types.RegisterScript(TypeID, { .SenderOffset = kSenderOffset }, "Sender:UInt32;Health:Single;");
    FScriptNetMessageLayout Before;
    ASSERT_TRUE(Types.FindScript(TypeID, Before));
    EXPECT_EQ(Types.FindByWireId(Before.WireId), TypeID);

    Types.RegisterScript(TypeID, { .SenderOffset = kSenderOffset }, "Sender:UInt32;Health:Int32;");
    FScriptNetMessageLayout After;
    ASSERT_TRUE(Types.FindScript(TypeID, After));
    EXPECT_NE(After.WireId, Before.WireId);
    EXPECT_EQ(Types.FindByWireId(After.WireId), TypeID);
    EXPECT_EQ(Types.FindByWireId(Before.WireId), ECS::InvalidComponentTypeID) << "a reload leaves the old id behind";
}
