#include <gtest/gtest.h>

#include "Audio/AudioGlobals.h"
#include "Audio/AudioLibrary.h"
#include "Audio/AudioTypes.h"
#include "Audio/Graph/AudioGraphInstance.h"
#include "Audio/Graph/AudioGraphProgram.h"
#include "Audio/LuminaAudioContext.h"
#include "Audio/ProceduralAudioStream.h"
#include "Containers/Vector.h"
#include "Core/Threading/Thread.h"
#include "TaskSystem/Fork/ForkRuntime.h"

using namespace Lumina;

namespace
{
    void PushU16(TVector<uint8>& Bytes, uint16 Value)
    {
        Bytes.Add((uint8)(Value & 0xFF));
        Bytes.Add((uint8)(Value >> 8));
    }

    void PushU32(TVector<uint8>& Bytes, uint32 Value)
    {
        Bytes.Add((uint8)(Value & 0xFF));
        Bytes.Add((uint8)((Value >> 8) & 0xFF));
        Bytes.Add((uint8)((Value >> 16) & 0xFF));
        Bytes.Add((uint8)((Value >> 24) & 0xFF));
    }

    void PushId(TVector<uint8>& Bytes, const char* Id)
    {
        for (uint32 i = 0; i < 4; ++i)
        {
            Bytes.Add((uint8)Id[i]);
        }
    }

    TSharedPtr<FAudioData> MakeSineClip(uint32 Frames)
    {
        TVector<int16> Samples(Frames);
        for (uint32 i = 0; i < Frames; ++i)
        {
            Samples[i] = (int16)(8000.0f * Math::Sin((float)i * 0.05f));
        }

        const uint32 DataBytes = Frames * sizeof(int16);

        TSharedPtr<FAudioData> Data = MakeShared<FAudioData>();
        TVector<uint8>& Bytes = Data->Bytes;

        PushId(Bytes, "RIFF");
        PushU32(Bytes, 36 + DataBytes);
        PushId(Bytes, "WAVE");
        PushId(Bytes, "fmt ");
        PushU32(Bytes, 16);
        PushU16(Bytes, 1);
        PushU16(Bytes, 1);
        PushU32(Bytes, 48000);
        PushU32(Bytes, 48000 * 2);
        PushU16(Bytes, 2);
        PushU16(Bytes, 16);
        PushId(Bytes, "data");
        PushU32(Bytes, DataBytes);

        const uint8* At = (const uint8*)Samples.GetData();
        Bytes.Append(At, DataBytes);
        return Data;
    }

    template <typename TPredicate>
    bool PumpUntil(FLuminaAudioContext& Context, TPredicate&& Predicate, uint32 MaxIterations = 200)
    {
        for (uint32 i = 0; i < MaxIterations; ++i)
        {
            Context.Update();
            if (Predicate())
            {
                return true;
            }
            Threading::Sleep(5);
        }

        Context.Update();
        return Predicate();
    }
}

TEST(LuminaAudioContext, StartsSilentAndReportsItsFormat)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;

    const FAudioDeviceInfo Info = Context.GetDeviceInfo();
    EXPECT_GT(Info.SampleRate, 0u);
    EXPECT_GT(Info.Channels, 0u);
    EXPECT_EQ(Info.ListenerCount, FAudioMixer::MaxListeners);

    EXPECT_EQ(Context.GetActiveVoiceCount(), 0u);
    EXPECT_FALSE(Context.IsSuspended());
}

TEST(LuminaAudioContext, PlaysAClipThroughToCompletion)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    // A tenth of a second, short enough that the device drains it well inside the poll budget.
    const TSharedPtr<FAudioData> Clip = MakeSineClip(4800);

    SAudioPlayParams Params;
    const SAudioHandle Handle = Context.PlayAudio(Clip, Params);
    ASSERT_TRUE(Handle.IsValid());

    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == 1u; }))
        << "the voice never reached the mixer";

    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the clip cannot drain";
    }

    // Proves the clip actually rendered rather than being collected before the mixer picked it up.
    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetPlaybackFrame(Handle) > 0u; }))
        << "the voice never advanced its cursor";

    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetVoiceState(Handle) == EAudioVoiceState::Free; }))
        << "the voice never finished";

    EXPECT_EQ(Context.GetActiveVoiceCount(), 0u);
    EXPECT_EQ(Context.GetDroppedVoiceCount(), 0u);
}

TEST(LuminaAudioContext, StopReleasesAVoiceAndItsSlot)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    const TSharedPtr<FAudioData> Clip = MakeSineClip(480000);

    SAudioPlayParams Params;
    Params.bLooping = true;
    const SAudioHandle Handle = Context.PlayAudio(Clip, Params);
    ASSERT_TRUE(Handle.IsValid());

    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == 1u; }));

    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the mixer never runs";
    }

    Context.StopSound(Handle, EAudioStopMode::Immediate, 0.0f);

    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetVoiceState(Handle) == EAudioVoiceState::Free; }))
        << "the stopped voice never released its slot";

    EXPECT_EQ(Context.GetActiveVoiceCount(), 0u);
}

TEST(LuminaAudioContext, ChurnsVoicesWithoutLosingSlots)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the mixer never runs";
    }

    const TSharedPtr<FAudioData> Clip = MakeSineClip(2400);

    // Start and stop far more voices than there are slots, so a leaked slot would starve the run.
    for (uint32 Round = 0; Round < 40; ++Round)
    {
        TVector<SAudioHandle> Handles;
        for (uint32 i = 0; i < 8; ++i)
        {
            SAudioPlayParams Params;
            const SAudioHandle Handle = Context.PlayAudio(Clip, Params);
            EXPECT_TRUE(Handle.IsValid()) << "round " << Round << " voice " << i;
            Handles.Add(Handle);
        }

        Context.Update();
        Threading::Sleep(2);

        for (SAudioHandle Handle : Handles)
        {
            Context.StopSound(Handle, EAudioStopMode::Immediate, 0.0f);
        }

        Context.Update();
        Threading::Sleep(2);
    }

    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == 0u; }))
        << "voices leaked their slots across the churn";
}

TEST(LuminaAudioContext, StealingPlayingVoicesKeepsSlotAccountingIntact)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the mixer never runs";
    }

    constexpr uint32 Cap = 8;
    Context.SetMaxVoiceCount(Cap);
    const TSharedPtr<FAudioData> Clip = MakeSineClip(48000);

    // Low-priority loops fill every slot, so each later start has to steal one the mixer is still rendering.
    SAudioPlayParams Background;
    Background.bLooping = true;
    Background.Priority = 10;
    for (uint32 i = 0; i < Cap; ++i)
    {
        EXPECT_TRUE(Context.PlayAudio(Clip, Background).IsValid());
    }
    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == Cap; }));

    SAudioPlayParams Urgent;
    Urgent.bLooping = true;
    Urgent.Priority = 200;
    for (uint32 Round = 0; Round < 64; ++Round)
    {
        const SAudioHandle Stolen = Context.PlayAudio(Clip, Urgent);
        EXPECT_TRUE(Stolen.IsValid()) << "round " << Round;
        Context.Update();
        Threading::Sleep(1);
        Context.StopSound(Stolen, EAudioStopMode::Immediate, 0.0f);
        ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() < Cap; })) << "round " << Round;
        EXPECT_TRUE(Context.PlayAudio(Clip, Background).IsValid()) << "round " << Round;
    }

    Context.StopAllSounds(EAudioStopMode::Immediate, 0.0f);
    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == 0u; }))
        << "stolen slots leaked";
}

TEST(LuminaAudioContext, AFullPoolGivesUpItsQuietestEqualForANewSoundButNeverALoop)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the mixer never runs";
    }

    constexpr uint32 Cap = 4;
    Context.SetMaxVoiceCount(Cap);
    const TSharedPtr<FAudioData> Clip = MakeSineClip(480000);

    SAudioPlayParams Loop;
    Loop.bLooping = true;
    Loop.Volume = 0.05f;
    SAudioPlayParams Loud;
    Loud.Volume = 0.9f;
    SAudioPlayParams Quiet;
    Quiet.Volume = 0.2f;
    const SAudioHandle Ambience = Context.PlayAudio(Clip, Loop);
    const SAudioHandle First = Context.PlayAudio(Clip, Loud);
    const SAudioHandle Faint = Context.PlayAudio(Clip, Quiet);
    const SAudioHandle Second = Context.PlayAudio(Clip, Loud);
    ASSERT_TRUE(PumpUntil(Context, [&] { return Context.GetPlaybackFrame(Second) > 0u && Context.GetPlaybackFrame(Ambience) > 0u; }));

    const SAudioHandle Newcomer = Context.PlayAudio(Clip, Loud);
    EXPECT_TRUE(Newcomer.IsValid()) << "a full pool refused a sound as important as the ones holding it";
    EXPECT_EQ(Newcomer.Index, Faint.Index) << "the quietest one should have made room";
    ASSERT_TRUE(PumpUntil(Context, [&] { return Context.GetPlaybackFrame(Newcomer) > 0u; }));
    EXPECT_NE(Context.GetVoiceState(Ambience), EAudioVoiceState::Free) << "a loop was cut though nothing would start it again";
    EXPECT_NE(Context.GetVoiceState(First), EAudioVoiceState::Free);
    EXPECT_NE(Context.GetVoiceState(Second), EAudioVoiceState::Free);
    EXPECT_EQ(Context.GetActiveVoiceCount(), Cap);

    // With nothing but loops left to give up, an equal is still refused and something more important is not.
    Context.StopAllSounds(EAudioStopMode::Immediate, 0.0f);
    ASSERT_TRUE(PumpUntil(Context, [&] { return Context.GetActiveVoiceCount() == 0u; }));
    for (uint32 Index = 0; Index < Cap; ++Index)
    {
        ASSERT_TRUE(Context.PlayAudio(Clip, Loop).IsValid());
    }
    ASSERT_TRUE(PumpUntil(Context, [&] { return Context.GetActiveVoiceCount() == Cap; }));
    Threading::Sleep(40);
    EXPECT_FALSE(Context.PlayAudio(Clip, Loud).IsValid());
    Loud.Priority = 200;
    EXPECT_TRUE(Context.PlayAudio(Clip, Loud).IsValid());

    Context.StopAllSounds(EAudioStopMode::Immediate, 0.0f);
    ASSERT_TRUE(PumpUntil(Context, [&] { return Context.GetActiveVoiceCount() == 0u; }));
}

TEST(LuminaAudioContext, StolenSlotIsNotFreedWhenItsOldVoiceFinishesBeforeTheNewOneStarts)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the mixer never runs";
    }

    // Twice the plays one pump starts, so half the steals are still queued when that pump collects finished voices.
    constexpr uint32 Cap = 64;
    Context.SetMaxVoiceCount(Cap);

    SAudioPlayParams Background;
    Background.Priority = 10;
    const TSharedPtr<FAudioData> ShortClip = MakeSineClip(9600);
    for (uint32 i = 0; i < Cap; ++i)
    {
        ASSERT_TRUE(Context.PlayAudio(ShortClip, Background).IsValid());
    }
    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == Cap; }));

    // Unpumped, so every background clip ends in the mixer while the context still counts it as playing.
    Threading::Sleep(500);

    SAudioPlayParams Urgent;
    Urgent.bLooping = true;
    Urgent.Priority = 200;
    const TSharedPtr<FAudioData> LoopClip = MakeSineClip(48000);
    for (uint32 i = 0; i < Cap; ++i)
    {
        ASSERT_TRUE(Context.PlayAudio(LoopClip, Urgent).IsValid()) << "steal " << i;
    }

    // Several pumps, well past the two that start every queued steal.
    for (uint32 i = 0; i < 20; ++i)
    {
        Context.Update();
        Threading::Sleep(5);
    }

    EXPECT_EQ(Context.GetActiveVoiceCount(), Cap) << "a stolen slot was released while its new voice was still queued";
    EXPECT_FALSE(Context.PlayAudio(ShortClip, Background).IsValid()) << "a lower priority voice found a free slot under a full budget";

    Context.StopAllSounds(EAudioStopMode::Immediate, 0.0f);
    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == 0u; }));
}

TEST(LuminaAudioContext, StolenSlotWhoseReplacementIsRejectedRetiresTheOldVoice)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the mixer never runs";
    }

    constexpr uint32 Cap = 8;
    Context.SetMaxVoiceCount(Cap);
    const TSharedPtr<FAudioData> Clip = MakeSineClip(48000);

    // Low-priority loops fill every slot, so the urgent play below has to steal one the mixer is still rendering.
    SAudioPlayParams Background;
    Background.bLooping = true;
    Background.Priority = 10;
    for (uint32 i = 0; i < Cap; ++i)
    {
        EXPECT_TRUE(Context.PlayAudio(Clip, Background).IsValid());
    }
    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == Cap; }));

    // Settles any pump job still in flight, so the urgent play below is not raced ahead of the stop that rejects it.
    Threading::Sleep(100);

    // Steals a slot, then StopAllSounds bumps the epoch before the pump ever sees the stolen play, rejecting it.
    SAudioPlayParams Urgent;
    Urgent.bLooping = true;
    Urgent.Priority = 200;
    const SAudioHandle Stolen = Context.PlayAudio(Clip, Urgent);
    ASSERT_TRUE(Stolen.IsValid());

    Context.StopAllSounds(EAudioStopMode::Immediate, 0.0f);

    // A leaked slot source is collected a second time once the device thread catches up, underflowing the count.
    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == 0u; }))
        << "a stolen slot's leaked source was collected twice, so the active count never reached zero";
}

TEST(LuminaAudioContext, ProceduralStreamsPlayAndAreNeverAutoCollected)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    TSharedPtr<FProceduralAudioStream> Stream = Context.CreateProceduralStream(48000, 1, 4096);
    ASSERT_TRUE(Stream);
    ASSERT_TRUE(Stream->IsValid());

    TVector<float> Block(1024, 0.25f);
    EXPECT_GT(Stream->Write(Block.GetData(), 1024), 0u);

    SAudioPlayParams Params;
    const SAudioHandle Handle = Context.PlayProceduralStream(Stream, Params);
    ASSERT_TRUE(Handle.IsValid());

    ASSERT_TRUE(PumpUntil(Context, [&]() { return Context.GetActiveVoiceCount() == 1u; }));

    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the mixer never runs";
    }

    // Well past the point the ring runs dry; a live stream underruns to silence rather than ending.
    for (uint32 i = 0; i < 20; ++i)
    {
        Context.Update();
        Threading::Sleep(5);
    }

    EXPECT_EQ(Context.GetVoiceState(Handle), EAudioVoiceState::Playing);
}

TEST(LuminaAudioContext, DroppedGraphPlayForgetsItsGraphInstance)
{
    FLuminaAudioContext Context;
    Context.SetBusVolume(EAudioBus::Master, 0.0f);

    // Never pumped, so nothing drains the pending play queue or frees the voice slots filled below.
    Context.SetMaxVoiceCount(FAudioMixer::MaxVoices);

    const TSharedPtr<FAudioData> Clip = MakeSineClip(480000);
    SAudioPlayParams Filler;
    Filler.bLooping = true;

    // Fills every voice slot and the pending play queue behind it, leaving no room for another play to enqueue.
    for (uint32 i = 0; i < FAudioMixer::MaxVoices; ++i)
    {
        ASSERT_TRUE(Context.PlayAudio(Clip, Filler).IsValid()) << "filler voice " << i;
    }

    ASSERT_EQ(Context.GetGraphInstanceCount(), 0);

    FAudioGraphProgram Program;
    FAudioGraphNodeInstance SineNode;
    SineNode.OperatorName = "Sine";
    SineNode.InputSlots.Add(Program.SlotCounts.Allocate(EAudioGraphType::Float));
    SineNode.InputSlots.Add(Program.SlotCounts.Allocate(EAudioGraphType::Audio));
    SineNode.InputSlots.Add(Program.SlotCounts.Allocate(EAudioGraphType::Trigger));
    SineNode.OutputSlots.Add(Program.SlotCounts.Allocate(EAudioGraphType::Audio));
    Program.Nodes.Add(SineNode);

    TSharedPtr<FAudioGraphInstance> Instance = MakeShared<FAudioGraphInstance>();
    ASSERT_TRUE(Instance->Initialize(Program, {}, 48000, 2));

    // A higher priority steals a filler slot, reaching the queue full rejection instead of failing to acquire a slot at all.
    SAudioPlayParams Urgent;
    Urgent.Priority = 255;
    const SAudioHandle Handle = Context.PlayAudioGraph(Instance, Urgent);
    EXPECT_FALSE(Handle.IsValid()) << "the pending play queue was not actually full";

    EXPECT_EQ(Context.GetGraphInstanceCount(), 0) << "the dropped graph instance leaked";
}

TEST(LuminaAudioContext, BusPitchAndPriorityReachPlayingVoices)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    if (Context.GetDeviceInfo().PeriodFrames == 0)
    {
        GTEST_SKIP() << "no audio endpoint available, so the mixer never runs";
    }
    IAudioContext* const Previous = Audio::Internal::SetContext(&Context);
    Context.SetBusVolume(EAudioBus::Master, 0.0f);
    const TSharedPtr<FAudioData> Clip = MakeSineClip(48000);

    Audio::SetBusPitch(EAudioBus::Music, 4.0f);
    SAudioPlayParams Fast;
    Fast.Bus = EAudioBus::Music;
    const SAudioHandle Hurried = Context.PlayAudio(Clip, Fast);
    const SAudioHandle Normal = Context.PlayAudio(Clip, SAudioPlayParams());
    EXPECT_TRUE(PumpUntil(Context, [&] { return Context.GetVoiceState(Hurried) == EAudioVoiceState::Free; }));
    EXPECT_NE(Context.GetVoiceState(Normal), EAudioVoiceState::Free) << "four times the pitch plays through in a quarter of the time";
    Context.StopAllSounds(EAudioStopMode::Immediate, 0.0f);
    EXPECT_TRUE(PumpUntil(Context, [&] { return Context.GetActiveVoiceCount() == 0u; }));

    constexpr uint32 Cap = 4;
    Context.SetMaxVoiceCount(Cap);
    SAudioPlayParams Background;
    Background.bLooping = true;
    Background.Priority = 10;
    const SAudioHandle Kept = Context.PlayAudio(Clip, Background);
    for (uint32 Index = 1; Index < Cap; ++Index)
    {
        EXPECT_TRUE(Context.PlayAudio(Clip, Background).IsValid());
    }
    EXPECT_TRUE(PumpUntil(Context, [&] { return Context.GetActiveVoiceCount() == Cap; }));
    Audio::SetPriority(Kept, 255);
    Context.Update();
    Threading::Sleep(20);
    Context.Update();

    SAudioPlayParams Urgent = Background;
    Urgent.Priority = 200;
    for (uint32 Index = 0; Index < Cap + 2; ++Index)
    {
        Context.PlayAudio(Clip, Urgent);
        Context.Update();
    }
    EXPECT_NE(Context.GetVoiceState(Kept), EAudioVoiceState::Free) << "a raised voice is not the one stolen";

    Context.StopAllSounds(EAudioStopMode::Immediate, 0.0f);
    EXPECT_TRUE(PumpUntil(Context, [&] { return Context.GetActiveVoiceCount() == 0u; }));
    Audio::Internal::SetContext(Previous);
}

TEST(LuminaAudioContext, TheScriptLibraryReadsBackWhatItSets)
{
    if (!Jobs::IsRuntimeRunning())
    {
        GTEST_SKIP() << "the job system is required for the audio pump";
    }

    FLuminaAudioContext Context;
    IAudioContext* const Previous = Audio::Internal::SetContext(&Context);

    FVector3 Position(9.0f);
    FQuat Rotation;
    EXPECT_FALSE(Audio::GetListenerPose(Position, Rotation)) << "no world has placed a listener";
    EXPECT_EQ(Position, FVector3(0.0f));
    Context.UpdateListener(0, FVector3(1.0f, 2.0f, 3.0f), FQuat::Identity(), FVector3(0.0f));
    EXPECT_TRUE(Audio::GetListenerPose(Position, Rotation));
    EXPECT_EQ(Position, FVector3(1.0f, 2.0f, 3.0f));

    Audio::SetDopplerScale(0.5f);
    EXPECT_FLOAT_EQ(Audio::GetDopplerScale(), 0.5f);
    Audio::SetBusReverbSend(EAudioBus::Music, 0.25f);
    EXPECT_FLOAT_EQ(Audio::GetBusReverbSend(EAudioBus::Music), 0.25f);

    Audio::SetSuspended(true);
    EXPECT_TRUE(Audio::IsSuspended());
    Audio::SetSuspended(false);
    EXPECT_FALSE(Audio::IsSuspended());

    // A script can cast any number to the enum, and a stale handle outlives its voice.
    Audio::SetBusPitch(static_cast<EAudioBus>(200), 0.5f);
    Audio::SetPriority(SAudioHandle(), 255);
    Context.Update();

    Audio::Internal::SetContext(Previous);
}
