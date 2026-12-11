#include <gtest/gtest.h>

#include "Audio/AudioDsp.h"
#include "Audio/AudioReverb.h"
#include "Containers/Vector.h"
#include "Core/Math/Scalar.h"

using namespace Lumina;

namespace
{
    float ReverbPeakOf(const TVector<float>& Samples)
    {
        float Peak = 0.0f;
        for (float Sample : Samples)
        {
            const float Magnitude = Sample < 0.0f ? -Sample : Sample;
            if (Magnitude > Peak)
            {
                Peak = Magnitude;
            }
        }
        return Peak;
    }

    // The longest delay line is over 3000 frames at 48 kHz, so the wet tail needs several blocks to appear.
    float RenderPeakOverBlocks(FAudioReverb& Reverb, const float* FirstInput, uint32 BlockFrames, uint32 Channels, uint32 Blocks)
    {
        TVector<float> Out(Lumina::IntCastChecked<Lumina::int32>(static_cast<int64>(BlockFrames) * Channels), 0.0f);

        float Peak = 0.0f;
        for (uint32 Block = 0; Block < Blocks; ++Block)
        {
            Reverb.Process(Block == 0 ? FirstInput : nullptr, Out.GetData(), BlockFrames);
            Peak = Math::Max(Peak, ReverbPeakOf(Out));
        }
        return Peak;
    }
}

TEST(AudioReverb, RejectsDegenerateConfiguration)
{
    FAudioReverb Reverb;

    EXPECT_FALSE(Reverb.Initialize(0, 48000));
    EXPECT_FALSE(Reverb.IsInitialized());

    EXPECT_FALSE(Reverb.Initialize(2, 0));
    EXPECT_FALSE(Reverb.IsInitialized());
}

TEST(AudioReverb, ClampsChannelCountToTheMaximum)
{
    FAudioReverb Reverb;
    ASSERT_TRUE(Reverb.Initialize(64, 48000));
    EXPECT_EQ(Reverb.GetChannelCount(), FAudioReverb::MaxChannels);
    Reverb.Shutdown();
}

TEST(AudioReverb, ProcessBeforeInitializeIsANoOp)
{
    FAudioReverb Reverb;

    TVector<float> Out(64, 1234.0f);
    Reverb.Process(nullptr, Out.GetData(), 32);

    // Untouched rather than zeroed, so a caller cannot mistake a dead reverb for silence.
    EXPECT_FLOAT_EQ(Out[0], 1234.0f);
}

TEST(AudioReverb, RoundTripsParameters)
{
    FAudioReverb Reverb;
    ASSERT_TRUE(Reverb.Initialize(2, 48000));

    FAudioReverbParams Params;
    Params.DecayTime    = 2.5f;
    Params.HFDecayRatio = 0.4f;
    Params.PreDelay     = 0.03f;
    Params.WetLevel     = 0.6f;
    Params.NumTaps      = 40;
    Reverb.SetParams(Params);

    const FAudioReverbParams Read = Reverb.GetParams();
    EXPECT_FLOAT_EQ(Read.DecayTime, 2.5f);
    EXPECT_FLOAT_EQ(Read.HFDecayRatio, 0.4f);
    EXPECT_FLOAT_EQ(Read.PreDelay, 0.03f);
    EXPECT_FLOAT_EQ(Read.WetLevel, 0.6f);

    // More taps than the reverb holds are cut to its maximum on the way in.
    EXPECT_EQ(Read.NumTaps, FAudioReverbParams::MaxTaps);

    Reverb.Shutdown();
}

TEST(AudioReverb, TheMeasuredDecayMatchesTheRequestedDecay)
{
    constexpr uint32 Rate = 48000;
    constexpr uint32 BlockFrames = 512;

    for (const float Requested : { 0.6f, 1.5f, 3.0f })
    {
        FAudioReverb Reverb;
        ASSERT_TRUE(Reverb.Initialize(1, Rate));

        FAudioReverbParams Params;
        Params.DecayTime = Requested;
        Params.HFDecayRatio = 1.0f;
        Params.LFDecayRatio = 1.0f;
        Params.PreDelay = 0.0f;
        Params.WetLevel = 1.0f;
        Reverb.SetParams(Params);

        const uint32 Total = (uint32)(Requested * 1.5f * Rate);
        TVector<float> Response;
        Response.Reserve(Total + BlockFrames);
        TVector<float> In(BlockFrames, 0.0f);
        TVector<float> Out(BlockFrames, 0.0f);
        In[0] = 1.0f;
        while ((uint32)Response.Num() < Total)
        {
            Reverb.ProcessMono(In.GetData(), Out.GetData(), BlockFrames, FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f));
            In[0] = 0.0f;
            for (float Sample : Out)
            {
                Response.Add(Sample);
            }
        }

        // Schroeder backward integration, timing the fall from -5 dB to -25 dB and extending it to 60 dB.
        TVector<double> Energy(Response.Num(), 0.0);
        double Running = 0.0;
        for (int32 i = Response.Num() - 1; i >= 0; --i)
        {
            Running += (double)Response[i] * Response[i];
            Energy[i] = Running;
        }

        const auto TimeAtDecibels = [&](double Decibels)
        {
            const double Threshold = Energy[0] * Math::Pow(10.0, Decibels / 10.0);
            for (int32 i = 0; i < Energy.Num(); ++i)
            {
                if (Energy[i] <= Threshold)
                {
                    return (double)i / Rate;
                }
            }
            return (double)Energy.Num() / Rate;
        };

        const double Measured = (TimeAtDecibels(-25.0) - TimeAtDecibels(-5.0)) * 3.0;
        EXPECT_NEAR(Measured, Requested, Requested * 0.15) << "requested " << Requested;
    }
}

TEST(AudioReverb, TailEnergyPredictsTheMeasuredTail)
{
    for (const float Size : { 0.5f, 1.0f, 2.0f })
    {
        for (const float Decay : { 0.3f, 1.2f, 2.4f })
        {
            FAudioReverb Reverb;
            ASSERT_TRUE(Reverb.Initialize(2, 48000));

            FAudioReverbParams Params;
            Params.DecayTime = Decay;
            Params.HFDecayRatio = 1.0f;
            Params.LFDecayRatio = 1.0f;
            Params.PreDelay = 0.0f;
            Params.WetLevel = 1.0f;
            Params.Size = Size;
            Reverb.SetParams(Params);

            TVector<float> In(512, 0.0f);
            TVector<float> Out(1024, 0.0f);
            In[0] = 1.0f;
            double Energy = 0.0;
            const int32 Blocks = (int32)(Decay * 3.0f * 48000.0f / 512.0f) + 4;
            for (int32 Block = 0; Block < Blocks; ++Block)
            {
                Reverb.ProcessMono(In.GetData(), Out.GetData(), 512, FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f));
                In[0] = 0.0f;
                for (int32 i = 0; i < 1024; i += 2)
                {
                    Energy += (double)Out[i] * Out[i];
                }
            }

            const float ErrorDecibels = AudioDsp::GainToDecibels(Math::Sqrt((float)Energy / FAudioReverb::TailEnergy(Decay, Size)));
            EXPECT_NEAR(ErrorDecibels, 0.0f, 2.0f) << "size " << Size << " decay " << Decay;
        }
    }
}

TEST(AudioReverb, AnEarlyReflectionArrivesFromItsWallAtItsDelay)
{
    constexpr uint32 Rate = 48000;
    constexpr uint32 Frames = 2048;

    FAudioReverb Reverb;
    ASSERT_TRUE(Reverb.Initialize(2, Rate));

    FAudioReverbParams Params;
    Params.WetLevel = 0.0f;
    Params.EarlyLevel = 1.0f;
    Params.PreDelay = 0.0f;
    Params.NumTaps = 1;
    Params.Taps[0].Delay = 0.01f;
    Params.Taps[0].Gain = 1.0f;
    Params.Taps[0].Direction = FVector3(1.0f, 0.0f, 0.0f);
    Reverb.SetParams(Params);

    TVector<float> Mono(Frames, 0.0f);
    TVector<float> Out((size_t)Frames * 2, 0.0f);
    Mono[0] = 1.0f;
    Reverb.ProcessMono(Mono.GetData(), Out.GetData(), Frames, FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f));

    uint32 PeakFrame = 0;
    float Peak = 0.0f;
    float LeftAtPeak = 0.0f;
    for (uint32 f = 0; f < Frames; ++f)
    {
        const float Right = Math::Abs(Out[f * 2 + 1]);
        if (Right > Peak)
        {
            Peak = Right;
            PeakFrame = f;
            LeftAtPeak = Math::Abs(Out[f * 2]);
        }
    }

    EXPECT_NEAR((float)PeakFrame, 0.01f * Rate, 2.0f);
    EXPECT_GT(Peak, 0.1f);
    // Reflections are panned with a little spread so a wall never sounds like a point, which leaves the far side about 10 dB down.
    EXPECT_LT(LeftAtPeak, Peak * 0.4f);
}

TEST(AudioReverb, ImpulseProducesADecayingTail)
{
    constexpr uint32 Channels = 2;
    constexpr uint32 BlockFrames = 512;

    FAudioReverb Reverb;
    ASSERT_TRUE(Reverb.Initialize(Channels, 48000));
    EXPECT_TRUE(Reverb.IsInitialized());

    TVector<float> Impulse((size_t)BlockFrames * Channels, 0.0f);
    Impulse[0] = 1.0f;
    Impulse[1] = 1.0f;

    const float EarlyPeak = RenderPeakOverBlocks(Reverb, Impulse.GetData(), BlockFrames, Channels, 8);
    EXPECT_GT(EarlyPeak, 0.0f);

    // The network's echo density builds after the first blocks, so the tail is compared seconds later, long past its decay time.
    RenderPeakOverBlocks(Reverb, nullptr, BlockFrames, Channels, 300);
    const float LatePeak = RenderPeakOverBlocks(Reverb, nullptr, BlockFrames, Channels, 100);
    EXPECT_LT(LatePeak, EarlyPeak * 0.01f);

    Reverb.Shutdown();
    EXPECT_FALSE(Reverb.IsInitialized());
}

TEST(AudioReverb, ReinitializeResetsTheTail)
{
    constexpr uint32 Channels = 2;
    constexpr uint32 BlockFrames = 512;

    FAudioReverb Reverb;
    ASSERT_TRUE(Reverb.Initialize(Channels, 48000));

    TVector<float> Impulse((size_t)BlockFrames * Channels, 0.0f);
    Impulse[0] = 1.0f;
    Impulse[1] = 1.0f;

    ASSERT_GT(RenderPeakOverBlocks(Reverb, Impulse.GetData(), BlockFrames, Channels, 8), 0.0f);

    Reverb.Shutdown();
    ASSERT_TRUE(Reverb.Initialize(Channels, 48000));

    // A fresh network has empty delay lines, so silence in is exactly silence out.
    EXPECT_FLOAT_EQ(RenderPeakOverBlocks(Reverb, nullptr, BlockFrames, Channels, 8), 0.0f);

    Reverb.Shutdown();
}
