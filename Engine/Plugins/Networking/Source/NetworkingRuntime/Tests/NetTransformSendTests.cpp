#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/WorldSettings.h"

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Net/NetReplicationGraph.h"

using namespace Lumina;

namespace
{
    constexpr float TickSeconds = 1.0f / 60.0f;

    struct FSendHarness
    {
        ECS::FRegistry        Registry;
        FNetRecords           Records;
        SDefaultWorldSettings Settings;
        ECS::FEntity          Entity;

        FSendHarness()
        {
            Entity = Registry.Create();
            Registry.Emplace<SNetworkComponent>(Entity).NetGUID = SNetGUID{ NetGUID_DynamicStart + 1 };
            Registry.Emplace<STransformComponent>(Entity);
        }

        void Tick(const FVector3& Pos, const FVector3& Scale = FVector3(1.0f))
        {
            STransformComponent& Transform = Registry.Get<ECS::Write<STransformComponent>>(Entity);
            Transform.Transform.SetLocation(Pos);
            Transform.Transform.SetScale(Scale);
            NetGraph::UpdateRecords(Registry, Settings, Records);
            ASSERT_EQ(Records.Num(), 1u);
        }

        // Services Client as the relevancy pass does, returning whether it got a record.
        bool Service(FRelevantEntry& Client, float SinceServiced, bool* bOutScale = nullptr)
        {
            Client.TimeSinceSent += SinceServiced;
            bool bScale = false;
            if (!NetGraph::IsTransformDue(Client, Records[0].Seq, false, Settings, bScale))
            {
                return false;
            }
            Client.bToldAtRest   = Client.SentSeq == Records[0].Seq;
            Client.TimeSinceSent = 0.0f;
            Client.SentSeq       = Records[0].Seq;
            if (bOutScale != nullptr)
            {
                *bOutScale = bScale;
            }
            return true;
        }
    };
}

TEST(NetTransformSend, AClientServicedAfterTheEntityStopsStillGetsTheFinalPose)
{
    FSendHarness H;
    FRelevantEntry NearClient;
    FRelevantEntry MidClient;
    MidClient.Tier = ENetLODTier::Mid;

    H.Tick(FVector3(0.0f));
    EXPECT_TRUE(H.Service(NearClient, TickSeconds));
    EXPECT_TRUE(H.Service(MidClient, TickSeconds));

    H.Tick(FVector3(4.0f, 0.0f, 0.0f));
    H.Tick(FVector3(4.0f, 0.0f, 0.0f));
    EXPECT_TRUE(H.Service(NearClient, 2.0f * TickSeconds));
    EXPECT_EQ(H.Records[0].Pos, FVector3(4.0f, 0.0f, 0.0f));
    EXPECT_FALSE(H.Service(MidClient, 2.0f * TickSeconds)) << "a Mid client waits for its cadence";

    const float MidPeriod = 1.0f / H.Settings.TierMidRate;
    H.Tick(FVector3(4.0f, 0.0f, 0.0f));
    EXPECT_TRUE(H.Service(MidClient, MidPeriod)) << "the Mid client gets the final pose once its cadence opens";
    for (FRelevantEntry* Client : { &NearClient, &MidClient })
    {
        EXPECT_TRUE(H.Service(*Client, MidPeriod)) << "it is told once that the entity rests there";
        EXPECT_FALSE(H.Service(*Client, MidPeriod)) << "and then nothing more";
    }
}

TEST(NetTransformSend, AScaleChangeReachesAClientServicedOnALaterTick)
{
    FSendHarness H;
    FRelevantEntry Client;

    H.Tick(FVector3(0.0f));
    EXPECT_TRUE(H.Service(Client, TickSeconds));

    H.Tick(FVector3(0.0f), FVector3(2.0f));
    H.Tick(FVector3(0.0f), FVector3(2.0f));
    bool bScale = false;
    EXPECT_TRUE(H.Service(Client, 2.0f * TickSeconds, &bScale));
    EXPECT_TRUE(bScale);

    H.Tick(FVector3(0.0f), FVector3(2.0f));
    EXPECT_FALSE(H.Service(Client, TickSeconds));
}
