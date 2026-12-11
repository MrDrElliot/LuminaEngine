#include <gtest/gtest.h>

#include "Audio/AudioDsp.h"
#include "Audio/AudioResampler.h"
#include "Audio/AudioSpatializer.h"
#include "Containers/Vector.h"
#include "Core/Math/Scalar.h"

using namespace Lumina;

namespace
{
    constexpr uint32 kSpatialRate = 48000;

    float ResampledSineRms(float Frequency, float Step, EAudioResamplerQuality Quality)
    {
        FAudioResampler Resampler;
        Resampler.Initialize();

        constexpr uint32 SourceFrames = 8192;
        constexpr uint32 OutFrames = 4000;
        TVector<float> Planar(SourceFrames, 0.0f);
        for (uint32 i = 0; i < SourceFrames; ++i)
        {
            Planar[i] = Math::Sin(Math::TwoPi<float>() * Frequency * (float)i / (float)kSpatialRate);
        }

        TVector<float> Out(OutFrames, 0.0f);
        Resampler.Render(Quality, Planar.GetData(), (double)FAudioResampler::HistoryFrames + 1.0, Step, OutFrames, FAudioResampler::BucketForRatio(Step), Out.GetData());

        // The ends are trimmed, so the window never straddles the start of the buffer.
        double Sum = 0.0;
        uint32 Count = 0;
        for (uint32 i = 100; i < OutFrames - 100; ++i)
        {
            Sum += (double)Out[i] * Out[i];
            ++Count;
        }
        return (float)Math::Sqrt(Sum / Count);
    }

    uint32 FirstOnset(const TVector<float>& Interleaved, uint32 Channel, uint32 Channels)
    {
        for (uint32 Frame = 0; Frame < (uint32)Interleaved.Num() / Channels; ++Frame)
        {
            if (Math::Abs(Interleaved[Frame * Channels + Channel]) > 1.0e-3f)
            {
                return Frame;
            }
        }
        return ~0u;
    }
}

TEST(AudioResampler, SincKeepsThePassbandFlat)
{
    const float Rms = ResampledSineRms(2000.0f, 1.5f, EAudioResamplerQuality::Sinc);
    EXPECT_NEAR(Rms, 0.70710678f, 0.70710678f * 0.03f);
}

TEST(AudioResampler, SincRejectsWhatWouldAliasWhenPitchedUp)
{
    // Pitched up by half, 22 kHz lands at 33 kHz, past the output's Nyquist, and must be filtered rather than fold back.
    const float Sinc = ResampledSineRms(22000.0f, 1.5f, EAudioResamplerQuality::Sinc);
    const float Linear = ResampledSineRms(22000.0f, 1.5f, EAudioResamplerQuality::Linear);

    EXPECT_LT(AudioDsp::GainToDecibels(Sinc / 0.70710678f), -40.0f);
    EXPECT_GT(Linear, Sinc * 10.0f);
}

TEST(AudioResampler, AWholeStepPassesSamplesThroughExactly)
{
    FAudioResampler Resampler;
    Resampler.Initialize();

    TVector<float> Planar(256, 0.0f);
    for (uint32 i = 0; i < (uint32)Planar.Num(); ++i)
    {
        Planar[i] = (float)i * 0.01f;
    }

    TVector<float> Out(64, 0.0f);
    Resampler.Render(EAudioResamplerQuality::Sinc, Planar.GetData(), 20.0, 1.0, 64, 0, Out.GetData());
    for (uint32 i = 0; i < 64; ++i)
    {
        EXPECT_FLOAT_EQ(Out[i], Planar[20 + i]);
    }
}

TEST(AudioSpatializer, SpeakerGainsKeepConstantPowerAllTheWayRound)
{
    for (const uint32 Channels : { 2u, 6u, 8u })
    {
        const FSpeakerLayout Layout = FSpeakerLayout::ForChannelCount(Channels);
        for (int32 Degrees = -180; Degrees < 180; Degrees += 5)
        {
            const float Azimuth = Math::Radians((float)Degrees);
            float Gains[FSpeakerLayout::MaxChannels] = {};
            AudioSpatial::ComputeSpeakerGains(Layout, FVector3(Math::Sin(Azimuth), 0.0f, Math::Cos(Azimuth)), 0.0f, Gains);

            float Power = 0.0f;
            for (uint32 c = 0; c < Channels; ++c)
            {
                Power += Gains[c] * Gains[c];
            }
            EXPECT_NEAR(Power, 2.0f, 1.0e-3f) << Channels << " channels at " << Degrees << " degrees";
        }
    }
}

TEST(AudioSpatializer, SurroundPutsASideSourceOnItsSideSpeaker)
{
    const FSpeakerLayout Layout = FSpeakerLayout::ForChannelCount(8);
    float Gains[FSpeakerLayout::MaxChannels] = {};
    AudioSpatial::ComputeSpeakerGains(Layout, FVector3(1.0f, 0.0f, 0.0f), 0.0f, Gains);

    // 7.1 orders its channels front, center, LFE, back, then side, so the right side speaker is the last.
    EXPECT_NEAR(Gains[7], Math::Sqrt(2.0f), 1.0e-3f);
    for (uint32 c = 0; c < 7; ++c)
    {
        EXPECT_NEAR(Gains[c], 0.0f, 1.0e-3f) << "channel " << c;
    }
}

TEST(AudioSpatializer, ASourceOnTheLeftReachesTheLeftEarFirstByWoodworthsDelay)
{
    FBinauralEmitter Emitter;
    Emitter.Reset();

    const FVector3 Left(-1.0f, 0.0f, 0.0f);
    constexpr uint32 Frames = 256;
    TVector<float> Silence(Frames, 0.0f);
    TVector<float> Out((size_t)Frames * 2, 0.0f);

    // One silent block lets the delays glide to the target before the impulse arrives.
    Emitter.SetTarget(Left, 0.0f, (float)kSpatialRate);
    Emitter.Render(Silence.GetData(), Frames, Out.GetData(), 2, 1.0f, 1.0f);
    Emitter.SetTarget(Left, 0.0f, (float)kSpatialRate);

    const float HeadDelay = FBinauralEmitter::HeadRadius / AudioDsp::kSpeedOfSound * (float)kSpatialRate;
    const float Woodworth = HeadDelay * (1.0f + Math::HalfPi<float>());
    EXPECT_NEAR(Emitter.GetInterauralDelay(), Woodworth, 0.5f);

    TVector<float> Impulse(Frames, 0.0f);
    Impulse[0] = 1.0f;
    for (float& Sample : Out)
    {
        Sample = 0.0f;
    }
    Emitter.Render(Impulse.GetData(), Frames, Out.GetData(), 2, 1.0f, 1.0f);

    const uint32 LeftOnset = FirstOnset(Out, 0, 2);
    const uint32 RightOnset = FirstOnset(Out, 1, 2);
    ASSERT_NE(LeftOnset, ~0u);
    ASSERT_NE(RightOnset, ~0u);
    EXPECT_NEAR((float)RightOnset - (float)LeftOnset, Woodworth, 2.0f);

    float LeftEnergy = 0.0f;
    float RightEnergy = 0.0f;
    for (uint32 f = 0; f < Frames; ++f)
    {
        LeftEnergy += Out[f * 2] * Out[f * 2];
        RightEnergy += Out[f * 2 + 1] * Out[f * 2 + 1];
    }
    EXPECT_GT(LeftEnergy, RightEnergy * 1.5f) << "the head shadows the far ear";
}

TEST(AudioSpatializer, AFrontSourceReachesBothEarsTogether)
{
    FBinauralEmitter Emitter;
    Emitter.Reset();
    Emitter.SetTarget(FVector3(0.0f, 0.0f, 1.0f), 0.0f, (float)kSpatialRate);
    EXPECT_NEAR(Emitter.GetInterauralDelay(), 0.0f, 1.0e-3f);
}
