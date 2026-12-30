#include <gtest/gtest.h>

#include "Audio/AudioMixer.h"
#include "Audio/AudioSource.h"
#include "Containers/Vector.h"
#include "Core/Math/Scalar.h"

using namespace Lumina;

namespace
{
    constexpr uint32 kMixRate = 48000;

    /** Emits a caller-supplied ramp so a test can tell which source frame landed where. */
    class FMixerTestSource final : public IAudioSource
    {
    public:

        FMixerTestSource(uint32 InRate, uint32 InChannels, uint32 InFrames, float InStart = 1.0f, float InStep = 1.0f)
            : Rate(InRate)
            , Channels(InChannels)
            , TotalFrames(InFrames)
            , Start(InStart)
            , Step(InStep)
        {
        }

        uint32 Pull(float* Out, uint32 NumFrames) override
        {
            uint32 Written = 0;
            while (Written < NumFrames)
            {
                if (Cursor >= TotalFrames)
                {
                    if (!bLooping)
                    {
                        break;
                    }
                    Cursor = 0;
                }

                for (uint32 c = 0; c < Channels; ++c)
                {
                    Out[(size_t)Written * Channels + c] = Start + (float)Cursor * Step;
                }

                ++Cursor;
                ++Written;
            }
            return Written;
        }

        uint32 GetSampleRate() const override { return Rate; }
        uint32 GetChannelCount() const override { return Channels; }
        bool IsAtEnd() const override { return !bLooping && Cursor >= TotalFrames; }
        uint64 GetCursor() const override { return Cursor; }
        void Seek(uint64 Frame) override { Cursor = TotalFrames != 0 ? Frame % TotalFrames : 0; }
        void SetLooping(bool bInLooping) override { bLooping = bInLooping; }
        bool IsSeekable() const override { return true; }

    private:

        uint32 Rate = kMixRate;
        uint32 Channels = 1;
        uint32 TotalFrames = 0;
        float  Start = 1.0f;
        float  Step = 1.0f;
        uint64 Cursor = 0;
        bool   bLooping = false;
    };

    /** A source that never ends, so it stands in for a live stream or a graph. */
    class FMixerConstantSource final : public IAudioSource
    {
    public:

        FMixerConstantSource(uint32 InChannels, float InValue) : Channels(InChannels), Value(InValue) {}

        uint32 Pull(float* Out, uint32 NumFrames) override
        {
            for (size_t i = 0; i < (size_t)NumFrames * Channels; ++i)
            {
                Out[i] = Value;
            }
            return NumFrames;
        }

        uint32 GetSampleRate() const override { return kMixRate; }
        uint32 GetChannelCount() const override { return Channels; }
        bool IsAtEnd() const override { return false; }

    private:

        uint32 Channels = 1;
        float Value = 0.0f;
    };

    FMixerVoiceDesc MakeDesc(uint32 Slot, IAudioSource* Source, float Volume = 1.0f)
    {
        FMixerVoiceDesc Desc;
        Desc.Slot = Slot;
        Desc.Generation = Slot + 1;
        Desc.Source = Source;
        Desc.Params.Volume = Volume;
        return Desc;
    }

    // Renders past the master limiter's lookahead, so the next block heard is the mix as it is now.
    void FlushLatency(FAudioMixer& Mixer)
    {
        TVector<float> Scratch((size_t)Mixer.GetLatencyFrames() * Mixer.GetChannelCount(), 0.0f);
        Mixer.RenderAudio(Scratch.GetData(), Mixer.GetLatencyFrames());
    }

    float MixerPeak(const TVector<float>& Samples)
    {
        float Peak = 0.0f;
        for (float Sample : Samples)
        {
            Peak = Math::Max(Peak, Sample < 0.0f ? -Sample : Sample);
        }
        return Peak;
    }
}

TEST(AudioMixer, RejectsDegenerateFormat)
{
    FAudioMixer Mixer;
    EXPECT_FALSE(Mixer.Initialize(0, 2));
    EXPECT_FALSE(Mixer.Initialize(48000, 0));
    EXPECT_FALSE(Mixer.IsInitialized());
}

TEST(AudioMixer, RendersSilenceWithNoVoices)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));

    TVector<float> Out(512, 1234.0f);
    Mixer.RenderAudio(Out.GetData(), 256);

    EXPECT_FLOAT_EQ(MixerPeak(Out), 0.0f);
    EXPECT_EQ(Mixer.GetActiveVoiceCount(), 0u);
}

TEST(AudioMixer, PassesAMatchingRateSourceThroughUnchanged)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    // Values stay well under one, so the master clamp never masks a resampling error.
    FMixerTestSource Source(kMixRate, 1, 64, 0.001f, 0.01f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source)));
    FlushLatency(Mixer);

    TVector<float> Out(128, -1.0f);
    Mixer.RenderAudio(Out.GetData(), 64);

    // A mono source is replicated to both output channels, and frame N carries the Nth source value.
    for (uint32 Frame = 0; Frame < 64; ++Frame)
    {
        const float Expected = 0.001f + (float)Frame * 0.01f;
        EXPECT_NEAR(Out[Frame * 2 + 0], Expected, 1.0e-4f) << "frame " << Frame;
        EXPECT_FLOAT_EQ(Out[Frame * 2 + 0], Out[Frame * 2 + 1]) << "frame " << Frame;
    }
}

TEST(AudioMixer, AppliesBusAndMasterVolume)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    FMixerConstantSource Source(1, 0.5f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source)));

    TVector<float> Out(64, 0.0f);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);
    EXPECT_NEAR(Out[0], 0.5f, 1.0e-5f);

    Mixer.SetBusVolume(EAudioBus::SFX, 0.5f);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);
    EXPECT_NEAR(Out[0], 0.25f, 1.0e-5f);

    Mixer.SetBusVolume(EAudioBus::Master, 0.5f);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);
    EXPECT_NEAR(Out[0], 0.125f, 1.0e-5f);

    Mixer.SetBusMuted(EAudioBus::SFX, true);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);
    EXPECT_FLOAT_EQ(Out[0], 0.0f);
}

TEST(AudioMixer, ALowPassOnTheMasterBusMufflesEveryVoiceAndOpensAgain)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    // Eight frames a cycle, far above where the bus is cut.
    FMixerTestSource Source(kMixRate, 1, 8, -0.35f, 0.1f);
    FMixerVoiceDesc Desc = MakeDesc(0, &Source);
    Desc.Params.bLooping = true;
    ASSERT_TRUE(Mixer.StartVoice(Desc));

    TVector<float> Out(4096, 0.0f);
    const auto Heard = [&]
    {
        // The filter glides to a new cut over many blocks.
        for (int32 Block = 0; Block < 24; ++Block)
        {
            Mixer.RenderAudio(Out.GetData(), 2048);
        }
        return MixerPeak(Out);
    };
    const float Open = Heard();
    EXPECT_GT(Open, 0.2f);

    Mixer.SetBusLowPass(EAudioBus::Master, 400.0f);
    EXPECT_LT(Heard(), Open * 0.05f);

    Mixer.SetBusLowPass(EAudioBus::Master, 20000.0f);
    EXPECT_NEAR(Heard(), Open, Open * 0.1f);
}

TEST(AudioMixer, PansAcrossTheStereoField)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    FMixerConstantSource Source(1, 0.5f);
    FMixerVoiceDesc Desc = MakeDesc(0, &Source);
    Desc.Params.Attenuation.Pan = -1.0f;
    ASSERT_TRUE(Mixer.StartVoice(Desc));

    TVector<float> Out(64, 0.0f);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);

    EXPECT_NEAR(Out[0], 0.5f, 1.0e-5f);
    EXPECT_NEAR(Out[1], 0.0f, 1.0e-5f);

    Mixer.PostCommand(FAudioCommand::MakeFloat(EAudioCommandType::SetPan, SAudioHandle{ 1, 0 }, 1.0f));

    // A gain change ramps across one block, so the settled value is only there on the block after it.
    Mixer.RenderAudio(Out.GetData(), 32);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);

    EXPECT_NEAR(Out[0], 0.0f, 1.0e-5f);
    EXPECT_NEAR(Out[1], 0.5f, 1.0e-5f);
}

TEST(AudioMixer, ResamplesAHalfRateSourceToTheDeviceRate)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 1));
    Mixer.SetVolumeSmoothing(0.0f);

    // Linear, because a ramp starting from silence makes a windowed sinc ring at the step.
    Mixer.SetResamplerQuality(EAudioResamplerQuality::Linear);

    // At half the mixer rate each source frame spans two output frames, so the ramp advances half as fast.
    // The ramp stays under the limiter's ceiling, or its lookahead would rightly turn the start down.
    FMixerTestSource Source(kMixRate / 2, 1, 128, 0.0f, 0.004f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source)));
    FlushLatency(Mixer);

    TVector<float> Out(64, -1.0f);
    Mixer.RenderAudio(Out.GetData(), 64);

    EXPECT_NEAR(Out[0], 0.0f, 1.0e-5f);
    EXPECT_NEAR(Out[2], 0.004f, 1.0e-5f);
    EXPECT_NEAR(Out[4], 0.008f, 1.0e-5f);
    EXPECT_NEAR(Out[6], 0.012f, 1.0e-5f);

    // The odd frames sit halfway between two source frames.
    EXPECT_NEAR(Out[1], 0.002f, 1.0e-5f);
    EXPECT_NEAR(Out[3], 0.006f, 1.0e-5f);
}

TEST(AudioMixer, FreesTheSlotWhenASourceRunsOut)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));

    FMixerTestSource Source(kMixRate, 1, 16, 0.001f, 0.01f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source)));

    TVector<float> Out(512, 0.0f);

    Mixer.RenderAudio(Out.GetData(), 8);
    EXPECT_EQ(Mixer.GetSlotState(0), EAudioVoiceState::Playing);

    for (uint32 i = 0; i < 4; ++i)
    {
        Mixer.RenderAudio(Out.GetData(), 64);
    }

    EXPECT_EQ(Mixer.GetSlotState(0), EAudioVoiceState::Free);
    EXPECT_EQ(Mixer.GetActiveVoiceCount(), 0u);
}

TEST(AudioMixer, AGeneratedVoiceIsNeverAutoCollected)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));

    FMixerConstantSource Source(1, 0.25f);
    FMixerVoiceDesc Desc = MakeDesc(0, &Source);
    Desc.bGenerated = true;
    ASSERT_TRUE(Mixer.StartVoice(Desc));

    TVector<float> Out(512, 0.0f);
    for (uint32 i = 0; i < 16; ++i)
    {
        Mixer.RenderAudio(Out.GetData(), 256);
    }

    EXPECT_EQ(Mixer.GetSlotState(0), EAudioVoiceState::Playing);
}

TEST(AudioMixer, StopCommandsFreeVoices)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));

    FMixerConstantSource First(1, 0.25f);
    FMixerConstantSource Second(1, 0.25f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &First)));
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(1, &Second)));

    TVector<float> Out(512, 0.0f);
    Mixer.RenderAudio(Out.GetData(), 64);
    EXPECT_EQ(Mixer.GetActiveVoiceCount(), 2u);

    Mixer.PostCommand(FAudioCommand::MakeStop(SAudioHandle{ 1, 0 }, EAudioStopMode::Immediate, 0.0f));
    Mixer.RenderAudio(Out.GetData(), 64);
    EXPECT_EQ(Mixer.GetSlotState(0), EAudioVoiceState::Free);
    EXPECT_EQ(Mixer.GetSlotState(1), EAudioVoiceState::Playing);

    Mixer.PostCommand(FAudioCommand::MakeStopAll(EAudioStopMode::Immediate, 0.0f));
    Mixer.RenderAudio(Out.GetData(), 64);
    EXPECT_EQ(Mixer.GetSlotState(1), EAudioVoiceState::Free);
    EXPECT_EQ(Mixer.GetActiveVoiceCount(), 0u);
}

TEST(AudioMixer, PausedVoicesHoldTheirSlotAndGoQuiet)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    FMixerConstantSource Source(1, 0.5f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source)));

    TVector<float> Out(64, 0.0f);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);
    EXPECT_NEAR(Out[0], 0.5f, 1.0e-5f);

    Mixer.PostCommand(FAudioCommand::MakeBool(EAudioCommandType::SetPaused, SAudioHandle{ 1, 0 }, true));
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);

    EXPECT_FLOAT_EQ(MixerPeak(Out), 0.0f);
    EXPECT_EQ(Mixer.GetSlotState(0), EAudioVoiceState::Paused);
    EXPECT_EQ(Mixer.GetActiveVoiceCount(), 1u);
}

TEST(AudioMixer, AFadeOutStopFreesAVoiceThatIsNotRendering)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));

    FMixerConstantSource Paused(1, 0.25f);
    FMixerConstantSource Delayed(1, 0.25f);
    FMixerConstantSource Playing(1, 0.25f);
    FMixerVoiceDesc DelayedDesc = MakeDesc(1, &Delayed);
    DelayedDesc.Params.StartDelaySeconds = 10.0f;
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Paused)));
    ASSERT_TRUE(Mixer.StartVoice(DelayedDesc));
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(2, &Playing)));

    TVector<float> Out(512, 0.0f);
    Mixer.PostCommand(FAudioCommand::MakeBool(EAudioCommandType::SetPaused, SAudioHandle{ 1, 0 }, true));
    Mixer.RenderAudio(Out.GetData(), 64);
    ASSERT_EQ(Mixer.GetSlotState(0), EAudioVoiceState::Paused);

    Mixer.PostCommand(FAudioCommand::MakeStop(SAudioHandle{ 1, 0 }, EAudioStopMode::AllowFadeOut, 0.5f));
    Mixer.PostCommand(FAudioCommand::MakeStop(SAudioHandle{ 2, 1 }, EAudioStopMode::AllowFadeOut, 0.5f));
    Mixer.PostCommand(FAudioCommand::MakeStop(SAudioHandle{ 3, 2 }, EAudioStopMode::AllowFadeOut, 0.5f));
    Mixer.RenderAudio(Out.GetData(), 64);

    EXPECT_EQ(Mixer.GetSlotState(0), EAudioVoiceState::Free);
    EXPECT_EQ(Mixer.GetSlotState(1), EAudioVoiceState::Free);
    EXPECT_EQ(Mixer.GetSlotState(2), EAudioVoiceState::Playing);
}

TEST(AudioMixer, ARelativeVoiceGetsNoDopplerFromListenerMotion)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 1));
    Mixer.SetVolumeSmoothing(0.0f);
    Mixer.SetListener(0, FVector3(1000.0f, 0.0f, 0.0f), FQuat(1.0f, 0.0f, 0.0f, 0.0f), FVector3(10.0f, 0.0f, 0.0f));

    FMixerTestSource Source(kMixRate, 1, 4096, 0.1f, 0.001f);
    FMixerVoiceDesc Desc = MakeDesc(0, &Source);
    Desc.Params.bSpatialized = true;
    Desc.Params.Position = FVector3(1.0f, 0.0f, 0.0f);
    Desc.Params.Attenuation.Positioning = EAudioPositioning::Relative;
    Desc.Params.Attenuation.AirAbsorption = 0.0f;
    ASSERT_TRUE(Mixer.StartVoice(Desc));
    Mixer.SetResamplerQuality(EAudioResamplerQuality::Linear);
    FlushLatency(Mixer);

    TVector<float> Out(128, 0.0f);
    Mixer.RenderAudio(Out.GetData(), 128);

    // Out[k] is Gain times (Start + k * Step * Ratio), so this ratio isolates the playback rate from the gain.
    ASSERT_GT(Out[0], 0.0f);
    const float Ratio = (Out[100] / Out[0] - 1.0f) * 0.1f / (100.0f * 0.001f);
    EXPECT_NEAR(Ratio, 1.0f, 1.0e-3f);
}

TEST(AudioMixer, ReverbSendAddsAWetTail)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    FAudioReverbParams Params;
    Params.WetLevel = 1.0f;
    Mixer.SetReverbParams(Params);
    Mixer.SetBusReverbSend(EAudioBus::SFX, 1.0f);

    FMixerConstantSource Source(1, 0.5f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source)));

    TVector<float> Out(512, 0.0f);

    // Runs past the reverb pre-delay, then stops the voice so only the tail is left.
    for (uint32 i = 0; i < 16; ++i)
    {
        Mixer.RenderAudio(Out.GetData(), 256);
    }

    Mixer.PostCommand(FAudioCommand::MakeStopAll(EAudioStopMode::Immediate, 0.0f));
    Mixer.RenderAudio(Out.GetData(), 256);
    ASSERT_EQ(Mixer.GetActiveVoiceCount(), 0u);

    Mixer.RenderAudio(Out.GetData(), 256);
    EXPECT_GT(MixerPeak(Out), 0.0f);
}

TEST(AudioMixer, SpatializedVoicesFallOffWithDistance)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);
    Mixer.SetListener(0, FVector3(0.0f), FQuat(1.0f, 0.0f, 0.0f, 0.0f), FVector3(0.0f));

    FMixerConstantSource Source(1, 1.0f);
    FMixerVoiceDesc Desc = MakeDesc(0, &Source);
    Desc.Params.bSpatialized = true;
    Desc.Params.Position = FVector3(1.0f, 0.0f, 0.0f);
    Desc.Params.Attenuation.MinDistance = 1.0f;
    Desc.Params.Attenuation.MaxDistance = 100.0f;
    ASSERT_TRUE(Mixer.StartVoice(Desc));

    TVector<float> Out(64, 0.0f);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);
    const float NearPeak = MixerPeak(Out);
    EXPECT_GT(NearPeak, 0.0f);

    Mixer.PostCommand(FAudioCommand::MakeVector(EAudioCommandType::SetPosition,
        SAudioHandle{ 1, 0 }, FVector3(50.0f, 0.0f, 0.0f)));

    // A gain change ramps across one block, so the settled level is only there on the block after it.
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);

    EXPECT_LT(MixerPeak(Out), NearPeak);
}

TEST(AudioMixer, RendersOnlyTheAudibleBudget)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetMaxAudibleVoices(2);

    FMixerConstantSource A(1, 0.1f);
    FMixerConstantSource B(1, 0.1f);
    FMixerConstantSource C(1, 0.1f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &A)));
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(1, &B)));
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(2, &C)));

    TVector<float> Out(512, 0.0f);
    Mixer.RenderAudio(Out.GetData(), 64);

    EXPECT_EQ(Mixer.GetActiveVoiceCount(), 3u);
    EXPECT_EQ(Mixer.GetAudibleVoiceCount(), 2u);
}

TEST(AudioMixer, TheLoudestVoicesWinTheBudget)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 1));
    Mixer.SetVolumeSmoothing(0.0f);
    Mixer.SetMaxAudibleVoices(1);

    // Ranking goes by the gain a voice reaches the listener with, as the signal itself is not known ahead of the block.
    FMixerConstantSource Quiet(1, 0.4f);
    FMixerConstantSource Loud(1, 0.4f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Quiet, 0.1f)));
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(1, &Loud, 1.0f)));

    TVector<float> Out(64, 0.0f);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 64);
    EXPECT_NEAR(Out[63], 0.4f, 1.0e-4f);
}

TEST(AudioMixer, VirtualVoicesKeepTheirPlace)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetMaxAudibleVoices(2);

    constexpr uint32 VoiceCount = 5;
    constexpr uint32 Blocks = 8;
    TVector<FMixerTestSource> Sources;
    for (uint32 i = 0; i < VoiceCount; ++i)
    {
        Sources.Emplace(kMixRate, 1, 1u << 20);
    }
    for (uint32 i = 0; i < VoiceCount; ++i)
    {
        ASSERT_TRUE(Mixer.StartVoice(MakeDesc(i, &Sources[i])));
    }

    TVector<float> Out(512, 0.0f);
    for (uint32 Block = 0; Block < Blocks; ++Block)
    {
        Mixer.RenderAudio(Out.GetData(), 64);
    }

    // A silent voice skips its source along with time, so it comes back exactly where a heard one would be.
    for (uint32 i = 0; i < VoiceCount; ++i)
    {
        EXPECT_GE(Sources[i].GetCursor(), (uint64)(Blocks * 64 - FAudioResampler::HistoryFrames)) << "voice " << i;
        EXPECT_LE(Sources[i].GetCursor(), (uint64)(Blocks * 64 + FAudioResampler::LookaheadFrames + 1)) << "voice " << i;
    }
}

TEST(AudioMixer, PausedVoicesDoNotStarveThePlayingBudget)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);
    Mixer.SetMaxAudibleVoices(2);

    constexpr uint32 BlockerCount = 3;
    TVector<FMixerConstantSource> Blockers;
    for (uint32 i = 0; i < BlockerCount; ++i)
    {
        Blockers.Emplace(1, 0.1f);
    }
    for (uint32 i = 0; i < BlockerCount; ++i)
    {
        ASSERT_TRUE(Mixer.StartVoice(MakeDesc(i + 1, &Blockers[i])));
    }

    FMixerConstantSource Playing(1, 0.5f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Playing)));

    TVector<float> Out(64, 0.0f);
    Mixer.RenderAudio(Out.GetData(), 32);

    for (uint32 i = 1; i <= BlockerCount; ++i)
    {
        Mixer.PostCommand(FAudioCommand::MakeBool(EAudioCommandType::SetPaused, SAudioHandle{ i + 1, i }, true));
    }
    FlushLatency(Mixer);

    for (uint32 Block = 0; Block < 4; ++Block)
    {
        Mixer.RenderAudio(Out.GetData(), 32);
        EXPECT_NEAR(Out[0], 0.5f, 1.0e-5f) << "block " << Block;
    }
}

TEST(AudioMixer, StartDelayedVoicesDoNotStarveThePlayingBudget)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);
    Mixer.SetMaxAudibleVoices(2);

    constexpr uint32 BlockerCount = 3;
    TVector<FMixerConstantSource> Blockers;
    for (uint32 i = 0; i < BlockerCount; ++i)
    {
        Blockers.Emplace(1, 0.1f);
    }
    for (uint32 i = 0; i < BlockerCount; ++i)
    {
        FMixerVoiceDesc Desc = MakeDesc(i, &Blockers[i]);
        Desc.Params.StartDelaySeconds = 10.0f;
        ASSERT_TRUE(Mixer.StartVoice(Desc));
    }

    FMixerConstantSource Playing(1, 0.5f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(BlockerCount, &Playing)));
    FlushLatency(Mixer);

    TVector<float> Out(64, 0.0f);
    for (uint32 Block = 0; Block < 4; ++Block)
    {
        Mixer.RenderAudio(Out.GetData(), 32);
        EXPECT_NEAR(Out[0], 0.5f, 1.0e-5f) << "block " << Block;
    }
}

TEST(AudioMixer, RenderCountAdvancesPerCallback)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));

    const uint64 Before = Mixer.GetRenderCount();

    TVector<float> Out(512, 0.0f);
    Mixer.RenderAudio(Out.GetData(), 256);
    Mixer.RenderAudio(Out.GetData(), 256);

    EXPECT_EQ(Mixer.GetRenderCount(), Before + 2);
}

TEST(AudioMixer, FadeToRaisesAVoiceStartedSilent)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    FMixerConstantSource Source(1, 0.5f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source, 0.0f)));

    TVector<float> Out(512, 0.0f);
    Mixer.RenderAudio(Out.GetData(), 32);
    EXPECT_FLOAT_EQ(Out[0], 0.0f);

    Mixer.PostCommand(FAudioCommand::MakeFloat2(EAudioCommandType::FadeTo, SAudioHandle{ 1, 0 }, 1.0f, 256.0f / (float)kMixRate));
    Mixer.RenderAudio(Out.GetData(), 256);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);
    EXPECT_NEAR(Out[0], 0.5f, 1.0e-4f);
}

TEST(AudioMixer, SetVolumeOverridesAFadeInFlight)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    FMixerConstantSource Source(1, 0.5f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source, 0.0f)));

    TVector<float> Out(64, 0.0f);
    Mixer.PostCommand(FAudioCommand::MakeFloat2(EAudioCommandType::FadeTo, SAudioHandle{ 1, 0 }, 1.0f, 10.0f));
    Mixer.PostCommand(FAudioCommand::MakeFloat(EAudioCommandType::SetVolume, SAudioHandle{ 1, 0 }, 0.5f));
    Mixer.RenderAudio(Out.GetData(), 32);
    FlushLatency(Mixer);
    Mixer.RenderAudio(Out.GetData(), 32);
    EXPECT_NEAR(Out[0], 0.25f, 1.0e-4f);
}

TEST(AudioMixer, LimitsTheMasterBelowFullScale)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    FMixerConstantSource Source(1, 1.0f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source, 3.0f)));

    TVector<float> Out(1024, 0.0f);
    Mixer.RenderAudio(Out.GetData(), 512);
    EXPECT_LE(MixerPeak(Out), 0.8901f);
    EXPECT_GT(MixerPeak(Out), 0.8f);
}

TEST(AudioMixer, AQueuedStartLeavesThePreviousVoicesGenerationUntilARenderPicksItUp)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    TVector<float> Out(512, 0.0f);

    FMixerTestSource Short(kMixRate, 1, 8);
    FMixerVoiceDesc First = MakeDesc(3, &Short);
    First.Generation = 5;
    ASSERT_TRUE(Mixer.StartVoice(First));
    Mixer.RenderAudio(Out.GetData(), 64);
    ASSERT_EQ(Mixer.GetSlotState(3), EAudioVoiceState::Free);
    ASSERT_EQ(Mixer.GetSlotGeneration(3), 5u);

    // The crash window, a new voice queued while the slot still reads Free from the one before it.
    FMixerConstantSource Long(1, 0.25f);
    FMixerVoiceDesc Second = MakeDesc(3, &Long);
    Second.Generation = 7;
    ASSERT_TRUE(Mixer.StartVoice(Second));
    EXPECT_EQ(Mixer.GetSlotState(3), EAudioVoiceState::Free);
    EXPECT_NE(Mixer.GetSlotGeneration(3), 7u);
    EXPECT_FALSE(Mixer.IsVoiceLive(3, 7));

    Mixer.RenderAudio(Out.GetData(), 64);
    EXPECT_EQ(Mixer.GetSlotGeneration(3), 7u);
    EXPECT_TRUE(Mixer.IsVoiceLive(3, 7));
    EXPECT_FALSE(Mixer.IsVoiceLive(3, 5));
}

TEST(AudioMixer, AVoiceStaysLiveUntilItIsReplacedOrStopped)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    TVector<float> Out(512, 0.0f);

    FMixerConstantSource Victim(1, 0.25f);
    FMixerVoiceDesc Old = MakeDesc(0, &Victim);
    Old.Generation = 10;
    ASSERT_TRUE(Mixer.StartVoice(Old));
    Mixer.RenderAudio(Out.GetData(), 64);
    EXPECT_TRUE(Mixer.IsVoiceLive(0, 10));

    // A takeover is queued but not yet rendered, so the old voice still reads its source.
    FMixerConstantSource Taker(1, 0.5f);
    FMixerVoiceDesc New = MakeDesc(0, &Taker);
    New.Generation = 11;
    ASSERT_TRUE(Mixer.StartVoice(New));
    EXPECT_TRUE(Mixer.IsVoiceLive(0, 10));

    Mixer.RenderAudio(Out.GetData(), 64);
    EXPECT_FALSE(Mixer.IsVoiceLive(0, 10));
    EXPECT_TRUE(Mixer.IsVoiceLive(0, 11));

    Mixer.PostCommand(FAudioCommand::MakeStop(SAudioHandle{ 11, 0 }, EAudioStopMode::Immediate, 0.0f));
    Mixer.RenderAudio(Out.GetData(), 64);
    EXPECT_FALSE(Mixer.IsVoiceLive(0, 11));
    EXPECT_EQ(Mixer.GetSlotGeneration(0), 11u);
}

TEST(AudioMixer, OnlyTheAudibleOwnersVoicesAndNobodysAreHeard)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 1));
    Mixer.SetVolumeSmoothing(0.0f);

    FMixerConstantSource Server(1, 0.5f);
    FMixerConstantSource Client(1, 0.25f);
    FMixerConstantSource Editor(1, 0.125f);

    FMixerVoiceDesc ServerVoice = MakeDesc(0, &Server);
    ServerVoice.Owner = 1;
    FMixerVoiceDesc ClientVoice = MakeDesc(1, &Client);
    ClientVoice.Owner = 2;
    ASSERT_TRUE(Mixer.StartVoice(ServerVoice));
    ASSERT_TRUE(Mixer.StartVoice(ClientVoice));
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(2, &Editor)));

    TVector<float> Out(32, 0.0f);
    const auto Settled = [&Mixer, &Out]()
    {
        Mixer.RenderAudio(Out.GetData(), 32);
        FlushLatency(Mixer);
        Mixer.RenderAudio(Out.GetData(), 32);
        return Out[31];
    };

    EXPECT_NEAR(Settled(), 0.875f, 1.0e-4f) << "with no audible owner set, every world is heard";

    Mixer.SetAudibleOwner(2);
    EXPECT_NEAR(Settled(), 0.375f, 1.0e-4f) << "the server's voice is silenced while the client is audible";
    EXPECT_TRUE(Mixer.IsVoiceLive(0, 1)) << "a silenced voice keeps playing";

    Mixer.SetAudibleOwner(1);
    EXPECT_NEAR(Settled(), 0.625f, 1.0e-4f);
}

TEST(AudioMixer, AVoiceThatGoesVirtualComesBackOnTheSameSample)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 1));
    Mixer.SetVolumeSmoothing(0.0f);

    constexpr float Step = 1.0e-5f;
    FMixerTestSource Source(kMixRate, 1, 1u << 20, 0.0f, Step);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(0, &Source)));

    uint64 Rendered = 0;
    TVector<float> Out(256, 0.0f);
    const auto Render = [&](uint32 Frames)
    {
        Mixer.RenderAudio(Out.GetData(), Frames);
        Rendered += Frames;
    };

    Render(256);
    Mixer.PostCommand(FAudioCommand::MakeFloat(EAudioCommandType::SetVolume, SAudioHandle{ 1, 0 }, 0.0f));
    for (uint32 i = 0; i < 6; ++i)
    {
        Render(256);
    }
    ASSERT_EQ(Mixer.GetAudibleVoiceCount(), 0u);

    Mixer.PostCommand(FAudioCommand::MakeFloat(EAudioCommandType::SetVolume, SAudioHandle{ 1, 0 }, 1.0f));
    Render(256);
    Render(Mixer.GetLatencyFrames());
    ASSERT_EQ(Mixer.GetAudibleVoiceCount(), 1u);

    const uint64 First = Rendered - Mixer.GetLatencyFrames();
    Render(64);
    for (uint32 k = 0; k < 64; ++k)
    {
        EXPECT_NEAR(Out[k], (float)(First + k) * Step, 1.0e-6f) << "frame " << k;
    }
}

TEST(AudioMixer, TheLimiterNeverLetsAPeakPastItsCeiling)
{
    FAudioMixer Mixer;
    ASSERT_TRUE(Mixer.Initialize(kMixRate, 2));
    Mixer.SetVolumeSmoothing(0.0f);

    // A sawtooth that leaps from silence to four times full scale, the worst case for a limiter that reacts late.
    FMixerTestSource Saw(kMixRate, 1, 997, 0.0f, 4.0f / 997.0f);
    FMixerVoiceDesc Desc = MakeDesc(0, &Saw);
    Desc.Params.bLooping = true;
    ASSERT_TRUE(Mixer.StartVoice(Desc));

    FMixerConstantSource Bed(1, 0.3f);
    ASSERT_TRUE(Mixer.StartVoice(MakeDesc(1, &Bed)));

    TVector<float> Out(1024, 0.0f);
    float Peak = 0.0f;
    for (uint32 Block = 0; Block < 64; ++Block)
    {
        Mixer.RenderAudio(Out.GetData(), 512);
        Peak = Math::Max(Peak, MixerPeak(Out));
    }
    EXPECT_LE(Peak, 0.8901f);
    EXPECT_GT(Peak, 0.85f);
}
