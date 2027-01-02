#include "HostAndClient.h"

namespace Lumina::NetworkSystemInternal
{
    namespace
    {
        constexpr int32 kSecond = 60;

        // How many poses a second the client gets of something that never stops moving this far away.
        uint32 PosesPerSecond(float Distance)
        {
            FHostAndClient Scene;
            const ECS::FEntity Mover = Scene.Add(FVector3(Distance, 0.0f, 0.0f));
            Scene.Tick(kSecond);
            Scene.PosesSent = 0;
            for (int32 Tick = 0; Tick < 4 * kSecond; ++Tick)
            {
                Scene.MoveTo(Mover, FVector3(Distance, 0.0f, 0.02f * static_cast<float>(Tick % 50)));
                Scene.Tick();
            }
            return (Scene.PosesSent + 2) / 4;
        }
    }

    TEST(NetTransformSend, WhatIsFartherOffIsSentLessOften)
    {
        const SDefaultWorldSettings Settings;
        EXPECT_NEAR(PosesPerSecond(10.0f), 30.0, 2.0);
        EXPECT_NEAR(PosesPerSecond(60.0f), Settings.TierMidRate, 2.0);
        EXPECT_NEAR(PosesPerSecond(110.0f), Settings.TierFarRate, 1.0);
    }

    TEST(NetTransformSend, AnEntitysOwnRateHoldsNoMatterHowCloseItIs)
    {
        for (const float Frequency : { 15.0f, 10.0f, 4.0f })
        {
            FHostAndClient Scene;
            const ECS::FEntity Mover = Scene.Add(FVector3(10.0f, 0.0f, 0.0f));
            Scene.Host.Get<ECS::Write<SNetworkComponent>>(Mover).NetUpdateFrequency = Frequency;
            Scene.Tick(kSecond);
            Scene.PosesSent = 0;
            for (int32 Tick = 1; Tick <= 4 * kSecond; ++Tick)
            {
                Scene.MoveTo(Mover, FVector3(10.0f, 0.0f, 0.02f * static_cast<float>(Tick)));
                Scene.Tick();
            }
            EXPECT_NEAR(Scene.PosesSent / 4.0, Frequency, 1.0);

            Scene.Tick(kSecond);
            EXPECT_NEAR(Scene.ShownAt(Mover).z, 4.8f, 0.003f) << "where it stopped is told once its rate allows";
            Scene.PosesSent = 0;
            Scene.Tick(2 * kSecond);
            EXPECT_EQ(Scene.PosesSent, 0u);
        }
    }

    TEST(NetTransformSend, ACrowdThatSetsOffTogetherIsSpreadOverItsRate)
    {
        FHostAndClient Scene;
        TVector<ECS::FEntity> Crowd;
        for (int32 Index = 0; Index < 60; ++Index)
        {
            Crowd.Add(Scene.Add(FVector3(4.0f + Index * 0.2f, 0.0f, 0.0f)));
            Scene.Host.Get<ECS::Write<SNetworkComponent>>(Crowd.Last()).NetUpdateFrequency = 5.0f;
        }
        Scene.Tick(2 * kSecond);

        uint32 Most = 0;
        for (int32 Tick = 1; Tick <= 2 * kSecond; ++Tick)
        {
            for (int32 Index = 0; Index < Crowd.Num(); ++Index) { Scene.MoveTo(Crowd[Index], FVector3(4.0f + Index * 0.2f, 0.0f, 0.02f * Tick)); }
            Scene.PosesSent = 0;
            Scene.Tick();
            if (Tick > kSecond / 2) { Most = Math::Max(Most, Scene.PosesSent); }
        }
        EXPECT_LE(Most, 20u) << "60 at 5 a second make 10 for each of 30 turns";
    }

    TEST(NetTransformSend, WhereSomethingStopsIsToldAtEveryDistanceAndThenNoMore)
    {
        for (const float Distance : { 10.0f, 60.0f, 110.0f })
        {
            FHostAndClient Scene;
            const ECS::FEntity Mover = Scene.Add(FVector3(Distance, 0.0f, 0.0f));
            Scene.Tick(kSecond);
            for (int32 Tick = 1; Tick <= 20; ++Tick)
            {
                Scene.MoveTo(Mover, FVector3(Distance, 0.0f, 0.1f * static_cast<float>(Tick)));
                Scene.Tick();
            }
            Scene.PosesSent = 0;
            Scene.Tick(2 * kSecond);
            EXPECT_NEAR(Scene.ShownAt(Mover).z, 2.0f, 0.051f) << Distance;
            EXPECT_GE(Scene.PosesSent, 1u) << "told at least once more that it rests, at " << Distance;
            EXPECT_LE(Scene.PosesSent, 4u) << Distance;

            Scene.PosesSent = 0;
            Scene.Tick(5 * kSecond);
            EXPECT_EQ(Scene.PosesSent, 0u) << Distance;
        }
    }

    TEST(NetTransformSend, ARestingEntityIsToldFinerOnceTheClientComesCloser)
    {
        FHostAndClient Scene;
        const ECS::FEntity Statue = Scene.Add(FVector3(110.0f, 0.0f, 0.0f));
        Scene.Tick(2 * kSecond);
        Scene.MoveTo(Statue, FVector3(110.037f, 0.0f, 0.0f));
        Scene.Tick(2 * kSecond);
        EXPECT_NEAR(Scene.ShownAt(Statue).x, 110.037f, 0.051f);

        Scene.MoveTo(Scene.Pawn, FVector3(105.0f, 0.0f, 0.0f));
        Scene.Tick(2 * kSecond);
        EXPECT_NEAR(Scene.ShownAt(Statue).x, 110.037f, 0.002f);
    }

    TEST(NetTransformSend, AScaleChangeArrives)
    {
        FHostAndClient Scene;
        const ECS::FEntity Balloon = Scene.Add(FVector3(5.0f, 0.0f, 0.0f));
        Scene.Tick(kSecond);
        Scene.Host.Get<ECS::Write<STransformComponent>>(Balloon).Transform.SetScale(FVector3(2.0f));
        Scene.Tick(kSecond);
        const FNetInterpolation* Remote = Scene.Client.TryGet<ECS::Read<FNetInterpolation>>(Scene.OnClient(Balloon));
        ASSERT_NE(Remote, nullptr);
        ASSERT_TRUE(Remote->Scale.IsSet());
        EXPECT_NEAR(Remote->Scale->x, 2.0f, 0.01f);
    }
}
