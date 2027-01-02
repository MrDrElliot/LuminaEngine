#include <gtest/gtest.h>

#include "Components/NetworkComponent.h"
#include "Containers/Algorithm.h"
#include "Net/NetPropertyDelivery.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Net/NetworkSystemInternal.h"
#include "Net/ScriptRepState.h"
#include "Systems/NetworkSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/PerceptionComponent.h"
#include "World/Entity/Components/ProjectileComponent.h"
#include "World/Entity/Components/SimpleAnimationComponent.h"

using namespace Lumina;

namespace
{
    constexpr uint32 kGuid       = NetGUID_DynamicStart + 5;
    constexpr uint32 kConnection = 7;

    // One host entity already spawned on one client, and the client's side of the property stream.
    struct FPropertyScene
    {
        ECS::FRegistry       Server;
        FNetWorldState       ServerState;
        ECS::FEntity         Source = ECS::NullEntity;
        ECS::FRegistry       Client;
        FNetWorldState*      ClientState = nullptr;
        FNetPropertyDelivery Delivery;

        FPropertyScene()
        {
            Source = Server.Create();
            Server.Emplace<SNetworkComponent>(Source).NetGUID = SNetGUID{ kGuid };
            Server.Emplace<SProjectileComponent>(Source);
            ServerState.GuidTable.Register(SNetGUID{ kGuid }, Source);
            NetworkSystemInternal::MarkSyncChanges(Server, ServerState);

            ClientState = &Client.Ctx().Emplace<FNetWorldState>();
            TVector<uint8> Spawn;
            NetworkSystemInternal::WriteSpawnMessage(Server, ServerState, Source, FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), ENetRecipient::Anyone, Spawn);
            NetworkSystemInternal::ApplySpawnEntity(Client, *ClientState, Spawn.GetData(), static_cast<SIZE_T>(Spawn.Num()));
        }

        ECS::FEntity Mirror() const { return ClientState->GuidTable.Find(SNetGUID{ kGuid }); }

        // Diffs what the host changed as a send would and notes what the client is owed of it.
        void Diff()
        {
            NetworkSystemInternal::MarkSyncChanges(Server, ServerState);
            NetworkSystemInternal::ReplicateDirtyProperties(Server, ServerState);
            for (uint32 Guid : ServerState.ChangedGuids)
            {
                NetProperties::Owe(Delivery, Guid, ServerState.PropertyChange - 1, 0.0);
            }
        }

        // Everything the client is owed, packed as the next property packet.
        TVector<uint8> NextPacket()
        {
            Diff();
            TVector<FNetOwedPick> Picks;
            for (const auto& [Guid, Owed] : Delivery.Owed)
            {
                Picks.Emplace(Guid);
            }
            TVector<TVector<uint8>> Packets;
            TVector<uint8> Message;
            int32 Count = 0;
            NetProperties::Pack(Delivery, 0.0, Picks, INT32_MAX, [&, this](const FNetOwedPick& Pick, uint32 Since)
            {
                Message.Reset();
                NetworkSystemInternal::WriteStateSince(Server, ServerState, Pick.Guid, Since, ENetRecipient::Other, Message);
                return TSpan<const uint8>(Message.GetData(), Message.Num());
            }, Packets, Count);
            return Count == 1 ? Packets[0] : TVector<uint8>();
        }

        void Deliver(const TVector<uint8>& Packet)
        {
            Net::ForEachFramedMessage(Packet.GetData(), static_cast<SIZE_T>(Packet.Num()), [&](const uint8* Msg, SIZE_T Size)
            {
                NetworkSystemInternal::ApplyPropertyPacket(Client, *ClientState, Msg, Size);
            });
        }

        template<typename T>
        const T* OnClient() const { return Client.TryGet<ECS::Read<T>>(Mirror()); }

        float ClientFrequency() const { return Client.Get<ECS::Read<SNetworkComponent>>(Mirror()).NetUpdateFrequency; }
    };

    TVector<FNetOwedPick> OweMany(FNetPropertyDelivery& Delivery, uint32 Count)
    {
        TVector<FNetOwedPick> Picks;
        for (uint32 Guid = 1; Guid <= Count; ++Guid)
        {
            NetProperties::Owe(Delivery, Guid, 10 + Guid, 0.0);
            Picks.Emplace(Guid);
        }
        return Picks;
    }

    TSpan<const uint8> Write400Bytes(const FNetOwedPick&, uint32)
    {
        static constexpr uint8 kState[400] = {};
        return TSpan<const uint8>(kState, 400);
    }

    void DestroyEntity(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        Registry.Destroy(Entity);
    }
}

TEST(NetPropertyDelivery, AcksReportTheNewestAndTheGapsBeforeIt)
{
    FNetPropertyAcks Acks;
    for (uint32 Seq : { 1u, 2u, 4u, 5u })
    {
        NetProperties::NoteReceived(Acks, Seq);
    }
    EXPECT_EQ(Acks.Latest, 5u);
    EXPECT_EQ(Acks.Bits, 0b1101u) << "4 and 2 and 1 arrived, 3 did not";

    NetProperties::NoteReceived(Acks, 70);
    EXPECT_EQ(Acks.Bits, 0u) << "65 back is past the window";
}

TEST(NetPropertyDelivery, WhatArrivedIsAcknowledgedOnceAndOnceMoreIfNothingFollows)
{
    FNetPropertyAcks Acks;
    TVector<uint8>   Ack;
    EXPECT_FALSE(NetProperties::WriteAck(Acks, 1.0, Ack)) << "nothing came";

    for (uint32 Seq : { 1u, 2u, 4u, 300u }) { NetProperties::NoteReceived(Acks, Seq); }
    EXPECT_TRUE(NetProperties::WriteAck(Acks, 1.0, Ack));
    EXPECT_FALSE(NetProperties::WriteAck(Acks, 1.05, Ack));
    Ack.Reset();
    EXPECT_TRUE(NetProperties::WriteAck(Acks, 1.11, Ack)) << "the first may have been lost";
    EXPECT_FALSE(NetProperties::WriteAck(Acks, 9.0, Ack));

    NetProperties::NoteReceived(Acks, 301);
    Ack.Reset();
    EXPECT_TRUE(NetProperties::WriteAck(Acks, 9.0, Ack));
    Net::ForEachFramedMessage(Ack.GetData(), static_cast<SIZE_T>(Ack.Num()), [&](const uint8* Msg, SIZE_T Size)
    {
        uint32 Latest = 0;
        uint64 Bits   = 0;
        EXPECT_TRUE(NetProperties::ReadAck(Msg, Size, Latest, Bits));
        EXPECT_EQ(Latest, 301u);
        EXPECT_EQ(Bits, Acks.Bits);
    });
}

TEST(NetPropertyDelivery, NothingMissingMakesAShortAck)
{
    FNetPropertyAcks Acks;
    for (uint32 Seq = 1; Seq <= 100; ++Seq) { NetProperties::NoteReceived(Acks, Seq); }
    TVector<uint8> Ack;
    ASSERT_TRUE(NetProperties::WriteAck(Acks, 1.0, Ack));
    EXPECT_LE(Ack.Num(), 6);
}

TEST(NetPropertyDelivery, PacketsStayUnderADatagramAndRememberWhatTheyCarried)
{
    FNetPropertyDelivery Delivery;
    const TVector<FNetOwedPick> Picks = OweMany(Delivery, 5);
    TVector<TVector<uint8>> Packets;
    int32 Count = 0;
    NetProperties::Pack(Delivery, 0.0, Picks, INT32_MAX, &Write400Bytes, Packets, Count);
    ASSERT_EQ(Count, 3) << "two 400 byte messages fit a packet, a third does not";
    for (int32 Index = 0; Index < Count; ++Index)
    {
        EXPECT_LE(Packets[Index].Num(), NetProperties::kPacketBudgetBytes + 2);
    }
    ASSERT_EQ(Delivery.InFlight.Num(), 3);
    ASSERT_EQ(Delivery.InFlight[2].States.Num(), 1);
    EXPECT_EQ(Delivery.InFlight[2].States[0].Guid, 5u);
    EXPECT_TRUE(Delivery.Owed.IsEmpty());

    // The client got 1 and 3, so 2 is lost for good on a sequenced channel and its entities go again.
    EXPECT_EQ(NetProperties::ApplyAck(Delivery, 3, 0b10u), 1u);
    EXPECT_TRUE(Delivery.InFlight.IsEmpty());
    EXPECT_EQ(Delivery.Owed.Num(), 2);
    ASSERT_NE(Delivery.Owed.Find(3u), nullptr);
    EXPECT_EQ(Delivery.Owed.Find(3u)->Since, 13u) << "only what that packet carried is owed again";
}

TEST(NetPropertyDelivery, WhatDoesNotFitTheBudgetStaysOwed)
{
    FNetPropertyDelivery Delivery;
    const TVector<FNetOwedPick> Picks = OweMany(Delivery, 5);
    TVector<TVector<uint8>> Packets;
    int32 Count = 0;
    const int32 Used = NetProperties::Pack(Delivery, 0.0, Picks, 800, &Write400Bytes, Packets, Count);
    EXPECT_EQ(Count, 1);
    EXPECT_LE(Used, 800 + 402);
    EXPECT_EQ(Delivery.Owed.Num(), 3);
    EXPECT_EQ(Delivery.Owed.Find(1u), nullptr) << "the first picked went first";
    EXPECT_NE(Delivery.Owed.Find(5u), nullptr);
}

// Losing packet after packet used to queue whole states on top of new ones until the link drowned.
TEST(NetPropertyDelivery, LosingEverythingNeverOwesAnEntityTwice)
{
    FNetPropertyDelivery Delivery;
    TVector<TVector<uint8>> Packets;
    int32 Count = 0;
    for (int32 Round = 0; Round < 50; ++Round)
    {
        const TVector<FNetOwedPick> Picks = OweMany(Delivery, 5);
        NetProperties::Pack(Delivery, Round, Picks, INT32_MAX, &Write400Bytes, Packets, Count);
        ASSERT_EQ(Count, 3);
        NetProperties::Expire(Delivery, Round + 2.0, 1.0);
        ASSERT_EQ(Delivery.Owed.Num(), 5);
    }
}

TEST(NetPropertyDelivery, TheRateBacksOffWhilePacketsAreLostAndRecovers)
{
    FNetPropertyDelivery Delivery;
    Delivery.Loss = 0.02f;
    NetProperties::AdaptRate(Delivery, 1.0f);
    EXPECT_FLOAT_EQ(Delivery.RateScale, 1.0f) << "a noisy link is not a full one";

    Delivery.Loss = 0.5f;
    NetProperties::AdaptRate(Delivery, 0.5f);
    EXPECT_LT(Delivery.RateScale, 0.7f);
    NetProperties::AdaptRate(Delivery, 60.0f);
    EXPECT_FLOAT_EQ(Delivery.RateScale, NetProperties::kLeastRateScale);

    Delivery.Loss = 0.0f;
    NetProperties::AdaptRate(Delivery, 1.0f);
    EXPECT_NEAR(Delivery.RateScale, NetProperties::kLeastRateScale + 0.1f, 1.0e-4f);
}

TEST(NetPropertyDelivery, OnlyFieldsThatChangedAreWritten)
{
    FPropertyScene Scene;
    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 20.0f;
    EXPECT_GT(Scene.NextPacket().Num(), 0);

    Scene.Server.Get<SNetworkComponent>(Scene.Source).PredictedBy = 3;
    const int32 OneField = Scene.NextPacket().Num();
    EXPECT_GT(OneField, 0);

    NetProperties::Owe(Scene.Delivery, kGuid, 0, 0.0);
    EXPECT_GT(Scene.NextPacket().Num(), OneField) << "owed from the start, everything it was told since the spawn goes again";
}

TEST(NetPropertyDelivery, ChangesMadeWhileWaitingGoAsOne)
{
    FPropertyScene Scene;
    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 20.0f;
    Scene.Diff();
    Scene.Server.Get<SProjectileComponent>(Scene.Source).Radius = 3.0f;
    Scene.Diff();
    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 25.0f;
    Scene.Deliver(Scene.NextPacket());
    EXPECT_EQ(Scene.ClientState->PropertyAcks.Latest, 1u);
    EXPECT_FLOAT_EQ(Scene.ClientFrequency(), 25.0f);
    EXPECT_FLOAT_EQ(Scene.Client.Get<ECS::Read<SProjectileComponent>>(Scene.Mirror()).Radius, 3.0f);
}

TEST(NetPropertyDelivery, APacketNoLaterOneRevealsIsGivenUpOnAfterTheTimeout)
{
    FNetPropertyDelivery Delivery;
    FNetSentPacket& Packet = Delivery.InFlight.EmplaceGetRef();
    Packet.Seq = 1;
    Packet.SentAt = 10.0;
    Packet.States.Emplace(42u, 7u);

    EXPECT_EQ(NetProperties::Expire(Delivery, 10.5, 1.0), 0u);
    EXPECT_EQ(NetProperties::Expire(Delivery, 11.5, 1.0), 1u);
    ASSERT_NE(Delivery.Owed.Find(42u), nullptr);
    EXPECT_EQ(Delivery.Owed.Find(42u)->Since, 7u);
}

// A lost packet is followed by the entity's current state, not the old bytes, and the client acknowledges what landed.
TEST(NetPropertyDelivery, ALostPacketIsRepairedWithTheCurrentState)
{
    FPropertyScene Scene;
    ASSERT_NE(Scene.Mirror(), ECS::NullEntity);

    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 20.0f;
    Scene.NextPacket();
    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 30.0f;
    Scene.Deliver(Scene.NextPacket());

    EXPECT_FLOAT_EQ(Scene.ClientFrequency(), 30.0f);
    EXPECT_EQ(Scene.ClientState->PropertyAcks.Latest, 2u);
    EXPECT_EQ(Scene.ClientState->PropertyAcks.Bits, 0u) << "packet 1 never came";
    EXPECT_EQ(NetProperties::ApplyAck(Scene.Delivery, Scene.ClientState->PropertyAcks.Latest, Scene.ClientState->PropertyAcks.Bits), 1u);
    ASSERT_EQ(Scene.Delivery.Owed.Num(), 1);

    // The host has moved on, so the repair carries what is true now.
    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 45.0f;
    Scene.Deliver(Scene.NextPacket());
    EXPECT_FLOAT_EQ(Scene.ClientFrequency(), 45.0f);
}

TEST(NetPropertyDelivery, AResendRemovesComponentsTheEntityLost)
{
    FPropertyScene Scene;
    ASSERT_TRUE(Scene.Client.HasAll<SProjectileComponent>(Scene.Mirror()));

    // The packet that carried the removal is lost, so only the repair can say it.
    Scene.Server.Remove<SProjectileComponent>(Scene.Source);
    ASSERT_FALSE(Scene.NextPacket().IsEmpty());
    EXPECT_EQ(NetProperties::Expire(Scene.Delivery, 10.0, 1.0), 1u);

    Scene.Deliver(Scene.NextPacket());
    EXPECT_FALSE(Scene.Client.HasAll<SProjectileComponent>(Scene.Mirror()));
}

// A client stops its copy on its own hit, so the host's ricochet has to reach it as a new launch.
TEST(NetPropertyDelivery, ALaunchOnTheHostSendsTheClientsCopyOffAgain)
{
    FPropertyScene Scene;
    const auto Copy = [&]() -> SProjectileComponent& { return Scene.Client.Get<SProjectileComponent>(Scene.Mirror()); };
    Copy().Rest = SProjectileComponent::FRest();
    ASSERT_TRUE(Copy().HasHit());

    Scene.Server.Get<SProjectileComponent>(Scene.Source).Damage = 3.0f;
    Scene.Deliver(Scene.NextPacket());
    EXPECT_TRUE(Copy().HasHit()) << "any other change leaves it resting";

    Scene.Server.Get<SProjectileComponent>(Scene.Source).Launch(FVector3(0.0f, 0.0f, 8.0f));
    Scene.Deliver(Scene.NextPacket());
    EXPECT_FALSE(Copy().HasHit());
    EXPECT_EQ(Copy().Velocity, FVector3(0.0f, 0.0f, 8.0f));
}

TEST(NetPropertyDelivery, AFieldlessTagAddedAfterTheSpawnReachesTheClient)
{
    FPropertyScene Scene;
    constexpr uint32 ParentGuid = kGuid + 1;
    const ECS::FEntity Parent = Scene.Server.Create();
    Scene.Server.Emplace<SNetworkComponent>(Parent).NetGUID = SNetGUID{ ParentGuid };
    TVector<uint8> Spawn;
    NetworkSystemInternal::WriteSpawnMessage(Scene.Server, Scene.ServerState, Parent, FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), ENetRecipient::Anyone, Spawn);
    NetworkSystemInternal::ApplySpawnEntity(Scene.Client, *Scene.ClientState, Spawn.GetData(), static_cast<SIZE_T>(Spawn.Num()));

    Scene.Server.Emplace<SScriptDisabledTag>(Scene.Source);
    Scene.Server.AttachChild(Scene.Source, Parent);
    NetworkSystemInternal::MarkDirty(Scene.Server, Scene.Source).bReparented = true;
    Scene.Deliver(Scene.NextPacket());

    EXPECT_TRUE(Scene.Client.HasAll<SScriptDisabledTag>(Scene.Mirror()));
    EXPECT_EQ(Scene.Client.GetHierarchy().GetParent(Scene.Mirror()), Scene.ClientState->GuidTable.Find(SNetGUID{ ParentGuid }))
        << "the parent is read after the components, so the tag left the rest of the update readable";
}

TEST(NetPropertyDelivery, AComponentGainedAfterTheSpawnArrivesWithEveryValue)
{
    FPropertyScene Scene;
    Scene.Server.Emplace<SPointLightComponent>(Scene.Source).Intensity = 42.0f;
    Scene.Deliver(Scene.NextPacket());

    ASSERT_NE(Scene.OnClient<SPointLightComponent>(), nullptr);
    EXPECT_FLOAT_EQ(Scene.OnClient<SPointLightComponent>()->Intensity, 42.0f);

    Scene.Server.Get<SPointLightComponent>(Scene.Source).Intensity = 7.0f;
    Scene.Deliver(Scene.NextPacket());
    EXPECT_FLOAT_EQ(Scene.OnClient<SPointLightComponent>()->Intensity, 7.0f) << "none of its fields is marked Sync, so every one of them follows";
}

// Its owner drives it and everyone else only shows it, so a host that writes it every step sends nothing.
TEST(NetPropertyDelivery, AComponentMarkedOnceArrivesAndThenStaysAsItWas)
{
    ASSERT_TRUE(SCharacterControllerComponent::StaticStruct()->IsReplicated());
    ASSERT_TRUE(SCharacterControllerComponent::StaticStruct()->GetNetFields().IsEmpty());

    FPropertyScene Scene;
    Scene.Server.Emplace<SCharacterControllerComponent>(Scene.Source);
    Scene.Deliver(Scene.NextPacket());
    ASSERT_NE(Scene.OnClient<SCharacterControllerComponent>(), nullptr);

    Scene.Server.Patch<SCharacterControllerComponent>(Scene.Source);
    Scene.Diff();
    EXPECT_TRUE(Scene.ServerState.ChangedGuids.IsEmpty());
}

// A value it was given before anything watched for changes is what every client loads, and one after is not.
TEST(NetPropertyDelivery, AMapEntityChangedAfterTheLoadCatchesAJoinerUp)
{
    constexpr uint32 kPlaced = 3;
    FPropertyScene Scene;
    const ECS::FEntity Lamp = Scene.Server.Create();
    Scene.Server.Emplace<SNetworkComponent>(Lamp).NetGUID = SNetGUID{ kPlaced };
    Scene.Server.Emplace<SPointLightComponent>(Lamp).Intensity = 10.0f;
    Scene.ServerState.GuidTable.Register(SNetGUID{ kPlaced }, Lamp);
    NetworkSystemInternal::TrackReplicatedChanges(Scene.Server, Scene.ServerState);
    const auto CatchUp = [&]
    {
        Scene.Diff();
        TVector<uint8> Message;
        NetworkSystemInternal::WriteStateSince(Scene.Server, Scene.ServerState, kPlaced, 0, ENetRecipient::Other, Message);
        return Message;
    };
    EXPECT_TRUE(CatchUp().IsEmpty()) << "it is as the joiner loaded it";

    Scene.Server.Get<SPointLightComponent>(Lamp).Intensity = 0.0f;
    const TVector<uint8> Message = CatchUp();
    const ECS::FEntity Copy = Scene.Client.Create();
    Scene.Client.Emplace<SNetworkComponent>(Copy).NetGUID = SNetGUID{ kPlaced };
    Scene.Client.Emplace<SPointLightComponent>(Copy).Intensity = 10.0f;
    Scene.ClientState->GuidTable.Register(SNetGUID{ kPlaced }, Copy);
    EXPECT_TRUE(NetworkSystemInternal::ApplyPropertyUpdate(Scene.Client, *Scene.ClientState, Message.GetData(), static_cast<SIZE_T>(Message.Num())));
    EXPECT_FLOAT_EQ(Scene.Client.Get<ECS::Read<SPointLightComponent>>(Copy).Intensity, 0.0f);
}

TEST(NetPropertyDelivery, ALostGainIsSentAgainWithWhatSyncedSince)
{
    FPropertyScene Scene;
    SSimpleAnimationComponent& Animation = Scene.Server.Emplace<SSimpleAnimationComponent>(Scene.Source);
    Animation.CurrentTime = 3.0f;
    Animation.PlaybackSpeed = 0.5f;
    Scene.NextPacket();

    NetProperties::Owe(Scene.Delivery, kGuid, Scene.ServerState.PropertyChange - 1, 0.0);
    Scene.Server.Get<SSimpleAnimationComponent>(Scene.Source).PlaybackSpeed = 2.0f;
    Scene.Deliver(Scene.NextPacket());

    ASSERT_NE(Scene.OnClient<SSimpleAnimationComponent>(), nullptr);
    EXPECT_FLOAT_EQ(Scene.OnClient<SSimpleAnimationComponent>()->CurrentTime, 3.0f);
    EXPECT_FLOAT_EQ(Scene.OnClient<SSimpleAnimationComponent>()->PlaybackSpeed, 2.0f);
}

TEST(NetPropertyDelivery, AnUnmarkedComponentStaysOnThePeerThatAddedIt)
{
    ASSERT_FALSE(SPerceptionComponent::StaticStruct()->IsReplicated());

    FPropertyScene Scene;
    Scene.Client.Emplace<SPerceptionComponent>(Scene.Mirror()).SightRadius = 5.0f;
    Scene.Server.Emplace<SPerceptionComponent>(Scene.Source).SightRadius = 9.0f;
    Scene.Diff();
    EXPECT_TRUE(Scene.ServerState.ChangedGuids.IsEmpty());
    EXPECT_FLOAT_EQ(Scene.OnClient<SPerceptionComponent>()->SightRadius, 5.0f);

    constexpr uint32 kSecond = kGuid + 1;
    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetGUID = SNetGUID{ kSecond };
    TVector<uint8> Spawn;
    NetworkSystemInternal::WriteSpawnMessage(Scene.Server, Scene.ServerState, Scene.Source, FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), ENetRecipient::Anyone, Spawn);
    NetworkSystemInternal::ApplySpawnEntity(Scene.Client, *Scene.ClientState, Spawn.GetData(), static_cast<SIZE_T>(Spawn.Num()));
    const ECS::FEntity Joined = Scene.ClientState->GuidTable.Find(SNetGUID{ kSecond });
    ASSERT_NE(Joined, ECS::NullEntity);
    EXPECT_FALSE(Scene.Client.HasAll<SPerceptionComponent>(Joined));
    EXPECT_TRUE(Scene.Client.HasAll<SProjectileComponent>(Joined));
}

TEST(NetPropertyDelivery, AGainTheClientAlreadyMadeTakesTheHostsValues)
{
    FPropertyScene Scene;
    Scene.Client.Emplace<SPointLightComponent>(Scene.Mirror()).Intensity = 1.0f;
    Scene.Client.Get<SPointLightComponent>(Scene.Mirror()).Attenuation = 99.0f;
    Scene.Server.Emplace<SPointLightComponent>(Scene.Source).Intensity = 42.0f;
    Scene.Deliver(Scene.NextPacket());

    EXPECT_FLOAT_EQ(Scene.OnClient<SPointLightComponent>()->Intensity, 42.0f);
    EXPECT_FLOAT_EQ(Scene.OnClient<SPointLightComponent>()->Attenuation, SPointLightComponent().Attenuation) << "a default is a value too";
}

TEST(NetPropertyDelivery, AJoinerLearnsWhatAMapEntityGainedAndLostSince)
{
    FPropertyScene Scene;
    Scene.Client.Emplace<SSimpleAnimationComponent>(Scene.Mirror()).CurrentTime = 8.0f;
    Scene.Server.Emplace<SPointLightComponent>(Scene.Source).Intensity = 42.0f;
    Scene.Server.Remove<SProjectileComponent>(Scene.Source);
    Scene.Diff();
    Scene.Server.Emplace<SSimpleAnimationComponent>(Scene.Source).CurrentTime = 3.0f;
    Scene.Diff();

    TVector<uint8> Baseline;
    NetworkSystemInternal::WriteStateSince(Scene.Server, Scene.ServerState, kGuid, 0, ENetRecipient::Other, Baseline);
    EXPECT_TRUE(NetworkSystemInternal::ApplyPropertyUpdate(Scene.Client, *Scene.ClientState, Baseline.GetData(), static_cast<SIZE_T>(Baseline.Num())));

    ASSERT_NE(Scene.OnClient<SPointLightComponent>(), nullptr);
    EXPECT_FLOAT_EQ(Scene.OnClient<SPointLightComponent>()->Intensity, 42.0f);
    EXPECT_EQ(Scene.OnClient<SProjectileComponent>(), nullptr);
    EXPECT_FLOAT_EQ(Scene.OnClient<SSimpleAnimationComponent>()->CurrentTime, 3.0f);
}

TEST(NetPropertyDelivery, PlayingTheSameClipAgainReachesTheClient)
{
    FPropertyScene Scene;
    Scene.Server.Emplace<SSimpleAnimationComponent>(Scene.Source);
    Scene.Deliver(Scene.NextPacket());
    ASSERT_NE(Scene.OnClient<SSimpleAnimationComponent>(), nullptr);

    Scene.Server.Get<ECS::Write<SSimpleAnimationComponent>>(Scene.Source).PlayAnimation(nullptr);
    Scene.Deliver(Scene.NextPacket());
    EXPECT_EQ(Scene.OnClient<SSimpleAnimationComponent>()->PlaySerial, 1) << "it is not kept in files, but every peer counts the plays";
}

TEST(NetPropertyDelivery, ADiffNeverReportsAPresentTagAsRemoved)
{
    FPropertyScene Scene;
    Scene.Server.Emplace<SScriptDisabledTag>(Scene.Source);
    Scene.Diff();
    Scene.Diff();
    EXPECT_TRUE(Scene.Server.Get<ECS::Read<FComponentRepState>>(Scene.Source).Removed.IsEmpty());
}

TEST(NetPropertyDelivery, AnUpdateForAnEntityNotYetSpawnedIsLeftUnacknowledged)
{
    FPropertyScene Scene;
    const ECS::FEntity Unseen = Scene.Server.Create();
    Scene.Server.Emplace<SNetworkComponent>(Unseen).NetGUID = SNetGUID{ kGuid + 1 };
    Scene.ServerState.GuidTable.Register(SNetGUID{ kGuid + 1 }, Unseen);
    Scene.Diff();
    TVector<uint8> Spawn;
    NetworkSystemInternal::WriteSpawnMessage(Scene.Server, Scene.ServerState, Unseen, FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), ENetRecipient::Anyone, Spawn);
    Scene.Server.Get<SNetworkComponent>(Unseen).NetUpdateFrequency = 20.0f;
    Scene.Deliver(Scene.NextPacket());
    EXPECT_EQ(Scene.ClientState->PropertyAcks.Latest, 0u) << "the host sends it again once the spawn is here";

    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 20.0f;
    Scene.Deliver(Scene.NextPacket());
    EXPECT_EQ(Scene.ClientState->PropertyAcks.Latest, 2u);
}

TEST(NetPropertyDelivery, PacketsOlderThanASpawnFenceAreIgnored)
{
    FPropertyScene Scene;
    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 12.0f;
    const TVector<uint8> Stale = Scene.NextPacket();
    Scene.ClientState->PropertyAcks.Floor = 2;

    Scene.Deliver(Stale);
    EXPECT_EQ(Scene.ClientState->PropertyAcks.Latest, 0u);
    EXPECT_FLOAT_EQ(Scene.ClientFrequency(), 60.0f) << "the spawn's state stands";
}

// Believing it would write off everything in flight and send it all again, as often as a client cares to ask.
TEST(NetPropertyDelivery, AnAckForAPacketNeverSentChangesNothing)
{
    FNetPropertyDelivery Delivery;
    TVector<TVector<uint8>> Packets;
    int32 Count = 0;
    NetProperties::Pack(Delivery, 0.0, OweMany(Delivery, 1), INT32_MAX, &Write400Bytes, Packets, Count);
    ASSERT_EQ(Delivery.InFlight.Num(), 1);

    EXPECT_EQ(NetProperties::ApplyAck(Delivery, UINT32_MAX, 0u), 0u);
    EXPECT_EQ(Delivery.InFlight.Num(), 1);
    EXPECT_TRUE(Delivery.Owed.IsEmpty());
}

// Relevancy brings entities in any order, so what names one that is not here yet has to be told again once it is.
TEST(NetPropertyDelivery, AReferenceToAnEntityNotYetHereIsAskedForOnceItArrives)
{
    constexpr uint32 kOwner = kGuid + 1;
    FPropertyScene Scene;
    Scene.ServerState.Registry = &Scene.Server;
    Scene.ClientState->ServerConnection = FConnectionHandle{ 1 };
    const ECS::FEntity Owner = Scene.Server.Create();
    Scene.Server.Emplace<SNetworkComponent>(Owner).NetGUID = SNetGUID{ kOwner };
    const auto Instigator = [&] { return Scene.Client.Get<ECS::Read<SProjectileComponent>>(Scene.Mirror()).Instigator; };

    Scene.Server.Get<SProjectileComponent>(Scene.Source).Instigator = Owner;
    Scene.Deliver(Scene.NextPacket());
    EXPECT_EQ(Instigator(), ECS::NullEntity);
    NetworkSystemInternal::SendStateRequests(*Scene.ClientState);
    EXPECT_TRUE(Scene.ClientState->PendingMessages.IsEmpty()) << "asking before the entity is here would only bring the same answer";

    TVector<uint8> Spawn;
    NetworkSystemInternal::WriteSpawnMessage(Scene.Server, Scene.ServerState, Owner, FVector3(0.0f), FQuat::Identity(), FVector3(1.0f), ENetRecipient::Anyone, Spawn);
    NetworkSystemInternal::ApplySpawnEntity(Scene.Client, *Scene.ClientState, Spawn.GetData(), static_cast<SIZE_T>(Spawn.Num()));
    NetworkSystemInternal::SendStateRequests(*Scene.ClientState);

    FNetClientView& View = Scene.ServerState.ClientViews[kConnection];
    View.Relevant.FindOrAdd(kGuid, FRelevantEntry{});
    const TVector<uint8>& Request = Scene.ClientState->PendingMessages[1];
    Net::ForEachFramedMessage(Request.GetData(), static_cast<SIZE_T>(Request.Num()), [&](const uint8* Msg, SIZE_T Size)
    {
        NetworkSystemInternal::ApplyStateRequest(Scene.Server, Scene.ServerState, kConnection, Msg, Size);
    });
    const FNetOwedState* Asked = View.Properties.Owed.Find(kGuid);
    ASSERT_NE(Asked, nullptr);
    EXPECT_EQ(Asked->Since, 0u) << "it cannot say which field, so it is owed them all";
    NetProperties::Owe(Scene.Delivery, kGuid, Asked->Since, 0.0);

    Scene.Deliver(Scene.NextPacket());
    EXPECT_EQ(Instigator(), Scene.ClientState->GuidTable.Find(SNetGUID{ kOwner }));
}

TEST(NetPropertyDelivery, AChangeHandlerMayDestroyTheEntityItRunsFor)
{
    FPropertyScene Scene;
    const ECS::FEntity Mirror = Scene.Mirror();
    Scene.Client.GetSignals<SNetworkComponent>().OnUpdate.Connect<&DestroyEntity>();
    Scene.Client.GetSignals<SProjectileComponent>().OnUpdate.Connect<&DestroyEntity>();
    Scene.Server.Get<SNetworkComponent>(Scene.Source).NetUpdateFrequency = 20.0f;
    Scene.Server.Get<SProjectileComponent>(Scene.Source).Damage = 3.0f;
    Scene.Deliver(Scene.NextPacket());
    EXPECT_FALSE(Scene.Client.IsValid(Mirror));
}
