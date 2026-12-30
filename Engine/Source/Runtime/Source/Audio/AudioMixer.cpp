#include "RuntimePCH.h"
#include "AudioDsp.h"
#include "AudioMixer.h"

#include "AudioSource.h"
#include "Containers/Algorithm.h"
#include "Core/Math/Scalar.h"
#include "Core/Profiler/Profile.h"
#include "Log/Log.h"
#include "Memory/Memory.h"
#include "Memory/MemoryTracking.h"

#include <immintrin.h>

namespace Lumina
{
	namespace
	{
		constexpr uint32 kStartQueueCapacity   = 256;
		constexpr uint32 kCommandQueueCapacity = 1024;

		constexpr float kMinDopplerPitch = 0.25f;
		constexpr float kMaxDopplerPitch = 4.0f;

		// A voice drops out under -60 dB and needs -54 dB to come back, so one hovering at the line does not flutter.
		constexpr float kVirtualGain = 0.001f;
		constexpr float kRealGain = 0.002f;

		constexpr float kOpenCutoff = 20000.0f;
		// Past any device rate, so an open bus leaves its voices out of the filter altogether.
		constexpr float kNoCutoff = 1.0e6f;
		constexpr float kAirAbsorptionPerMeter = 0.03f;
		constexpr float kRearCutoffSpeakers = 7000.0f;
		constexpr float kRearCutoffHeadphones = 11000.0f;
		constexpr float kFilterSmoothingSeconds = 0.03f;
		constexpr float kHighPassFloor = 10.0f;

		constexpr float kDuckAttackSeconds = 0.05f;
		constexpr float kDuckReleaseSeconds = 0.4f;
		constexpr float kDuckFloorDecibels = -45.0f;
		constexpr float kDuckRangeDecibels = 20.0f;
		constexpr float kSilenceDecibels = -120.0f;

		// Flush to zero and denormals are zero, so decaying filters and reverb tails never fall onto the slow path.
		constexpr uint32 kDenormalsOff = 0x8040;

		float AttenuationGain(const SAudioAttenuation& Attenuation, float Distance)
		{
			const float MinDistance = Math::Max(Attenuation.MinDistance, 0.0001f);
			const float MaxDistance = Math::Max(Attenuation.MaxDistance, MinDistance);
			const float Clamped     = Math::Clamp(Distance, MinDistance, MaxDistance);

			float Gain = 1.0f;
			switch (Attenuation.Model)
			{
			case EAudioAttenuationModel::None:
				Gain = 1.0f;
				break;

			case EAudioAttenuationModel::Inverse:
				Gain = MinDistance / (MinDistance + Attenuation.Rolloff * (Clamped - MinDistance));
				break;

			case EAudioAttenuationModel::Linear:
				Gain = 1.0f - Attenuation.Rolloff * (Clamped - MinDistance) / Math::Max(MaxDistance - MinDistance, 0.0001f);
				break;

			case EAudioAttenuationModel::Exponential:
				Gain = Math::Pow(Clamped / MinDistance, -Attenuation.Rolloff);
				break;
			}

			return Math::Clamp(Gain, Attenuation.MinGain, Attenuation.MaxGain);
		}

		float ConeGain(const SAudioAttenuation& Attenuation, const FVector3& SourceForward, const FVector3& SourceToListener)
		{
			if (Attenuation.ConeInnerAngle >= 360.0f)
			{
				return 1.0f;
			}

			const float ForwardLength = Math::Length(SourceForward);
			const float ToListenerLength = Math::Length(SourceToListener);
			if (ForwardLength < 0.0001f || ToListenerLength < 0.0001f)
			{
				return 1.0f;
			}

			const float CosAngle = Math::Dot(SourceForward / ForwardLength, SourceToListener / ToListenerLength);
			const float HalfInner = Math::Cos(Math::Radians(Attenuation.ConeInnerAngle) * 0.5f);
			const float HalfOuter = Math::Cos(Math::Radians(Attenuation.ConeOuterAngle) * 0.5f);

			if (CosAngle >= HalfInner)
			{
				return 1.0f;
			}
			if (CosAngle <= HalfOuter)
			{
				return Attenuation.ConeOuterGain;
			}

			const float Alpha = (CosAngle - HalfOuter) / Math::Max(HalfInner - HalfOuter, 0.0001f);
			return Math::Lerp(Attenuation.ConeOuterGain, 1.0f, Alpha);
		}

		// The layout's front pair, or the only channel of a mono device.
		void FrontPair(uint32 OutChannels, uint32& OutLeft, uint32& OutRight)
		{
			OutLeft = 0;
			OutRight = OutChannels > 1 ? 1u : 0u;
		}

		// A voice the listener does not place in space passes matching layouts through and folds everything else onto the front pair.
		void ChannelMatrix(uint32 InChannels, uint32 OutChannels, float Pan, float Gain, float (*Out)[FAudioMixer::MaxChannels])
		{
			const float Left  = Gain * (Pan > 0.0f ? 1.0f - Pan : 1.0f);
			const float Right = Gain * (Pan < 0.0f ? 1.0f + Pan : 1.0f);

			uint32 FrontLeft = 0;
			uint32 FrontRight = 0;
			FrontPair(OutChannels, FrontLeft, FrontRight);

			if (OutChannels == 1)
			{
				for (uint32 s = 0; s < InChannels; ++s)
				{
					Out[s][0] = Gain / (float)InChannels;
				}
				return;
			}

			if (InChannels == 1)
			{
				Out[0][FrontLeft] = Left;
				Out[0][FrontRight] = Right;
				return;
			}

			if (InChannels == OutChannels)
			{
				for (uint32 c = 0; c < InChannels; ++c)
				{
					Out[c][c] = Gain;
				}
				Out[0][0] = Left;
				Out[1][1] = Right;
				return;
			}

			if (InChannels == 2)
			{
				Out[0][FrontLeft] = Left;
				Out[1][FrontRight] = Right;
				return;
			}

			if (OutChannels == 2)
			{
				// ITU downmix of a surround source, dropping its LFE.
				constexpr float Side = 0.70710678f;
				Out[0][0] = Left;
				Out[1][1] = Right;
				if (InChannels > 2) { Out[2][0] = Left * Side; Out[2][1] = Right * Side; }
				for (uint32 s = 4; s < InChannels; ++s)
				{
					const bool bLeft = (s % 2) == 0;
					Out[s][bLeft ? 0 : 1] = (bLeft ? Left : Right) * Side;
				}
				return;
			}

			const uint32 Shared = Math::Min(InChannels, OutChannels);
			for (uint32 c = 0; c < Shared; ++c)
			{
				Out[c][c] = Gain;
			}
		}

		void AccumulateScaled(float* RESTRICT Dst, const float* RESTRICT Src, float Gain, size_t Count)
		{
			for (size_t s = 0; s < Count; ++s)
			{
				Dst[s] += Src[s] * Gain;
			}
		}

		void AccumulateRamped(float* RESTRICT Dst, const float* RESTRICT Src, float Start, float End, uint32 Frames, uint32 Channels)
		{
			if (Start == End)
			{
				AccumulateScaled(Dst, Src, Start, (size_t)Frames * Channels);
				return;
			}

			const float Step = (End - Start) / (float)Frames;
			float Gain = Start;
			for (uint32 Frame = 0; Frame < Frames; ++Frame)
			{
				for (uint32 c = 0; c < Channels; ++c)
				{
					Dst[Frame * Channels + c] += Src[Frame * Channels + c] * Gain;
				}
				Gain += Step;
			}
		}

		// Glides in the log domain, so a cutoff sweep moves evenly through each octave.
		FORCEINLINE float GlideFrequency(float Current, float Target, float K)
		{
			return Math::Exp(Math::Lerp(Math::Log(Current), Math::Log(Target), K));
		}
	}

	FAudioMixer::FAudioMixer()
	{
		Voices.SetNum(MaxVoices);
	}

	FAudioMixer::~FAudioMixer()
	{
		Shutdown();
	}

	bool FAudioMixer::Initialize(uint32 InSampleRate, uint32 InChannels)
	{
		LUMINA_MEMORY_SCOPE("Audio");

		if (InSampleRate == 0 || InChannels == 0)
		{
			return false;
		}

		SampleRate  = InSampleRate;
		NumChannels = Math::Min(InChannels, MaxChannels);
		Layout = FSpeakerLayout::ForChannelCount(NumChannels);
		Resampler.Initialize();

		LimiterRelease = 1.0f - Math::Exp(-1.0f / (LimiterReleaseSeconds * (float)SampleRate));
		LimiterLookahead = Math::Clamp((uint32)(LimiterLookaheadSeconds * (float)SampleRate), 1u, LimiterRingSize - 1);
		ResetLimiter();
		DuckEnvelope = 0.0f;
		DuckGain = 1.0f;

		const size_t BlockSamples = (size_t)BlockFrames * NumChannels;

		BusAccum.Init(0.0f, IntCastChecked<int32>(BlockSamples * NumAudioBuses));
		SendAccum.Init(0.0f, (size_t)BlockFrames * NumAudioBuses);
		MasterAccum.Init(0.0f, IntCastChecked<int32>(BlockSamples));
		ReverbInput.Init(0.0f, BlockFrames);
		ReverbOutput.Init(0.0f, IntCastChecked<int32>(BlockSamples));
		SourcePlanar.Init(0.0f, (size_t)PlanarFrames * MaxChannels);
		VoicePlanar.Init(0.0f, (size_t)BlockFrames * MaxChannels);
		EmitterPlanar.Init(0.0f, (size_t)BlockFrames * MaxEmitters);
		SourceScratch.Init(0.0f, (size_t)SourceReadFrames * MaxChannels);

		StartQueue.Initialize(kStartQueueCapacity);
		CommandQueue.Initialize(kCommandQueueCapacity);

		for (uint32 i = 0; i < MaxVoices; ++i)
		{
			Voices[i] = FVoice();
			SlotState[i].store((uint8)EAudioVoiceState::Free, Atomic::MemoryOrderRelaxed);
			SlotFrame[i].store(0, Atomic::MemoryOrderRelaxed);
			SlotWorth[i].store(kIrreplaceable, Atomic::MemoryOrderRelaxed);
			SlotGeneration[i].store(0, Atomic::MemoryOrderRelaxed);
		}

		for (uint32 i = 0; i < NumAudioBuses; ++i)
		{
			BusVolumes[i].store(1.0f, Atomic::MemoryOrderRelaxed);
			BusMuted[i].store(false, Atomic::MemoryOrderRelaxed);
			BusPitches[i].store(1.0f, Atomic::MemoryOrderRelaxed);
			BusLowPasses[i].store(kNoCutoff, Atomic::MemoryOrderRelaxed);
			BusReverbSends[i].store(0.0f, Atomic::MemoryOrderRelaxed);
		}

		for (uint32 i = 0; i < MaxListeners; ++i)
		{
			Listeners[i] = FMixerListener();
			ListenerVersion[i].store(0, Atomic::MemoryOrderRelaxed);
		}
		Listeners[0].bEnabled = true;

		Reverb.Initialize(NumChannels, SampleRate);
		Reverb.SetParams(PendingReverbParams);

		ActiveVoices.store(0, Atomic::MemoryOrderRelaxed);
		bInitialized.store(true, Atomic::MemoryOrderRelease);
		return true;
	}

	void FAudioMixer::Shutdown()
	{
		if (!bInitialized.exchange(false, Atomic::MemoryOrderAcqRel))
		{
			return;
		}

		for (uint32 i = 0; i < MaxVoices; ++i)
		{
			Voices[i] = FVoice();
			SlotState[i].store((uint8)EAudioVoiceState::Free, Atomic::MemoryOrderRelease);
			SlotGeneration[i].store(0, Atomic::MemoryOrderRelease);
		}

		StartQueue.Shutdown();
		CommandQueue.Shutdown();

		Reverb.Shutdown();

		BusAccum.Reset();
		SendAccum.Reset();
		MasterAccum.Reset();
		ReverbInput.Reset();
		ReverbOutput.Reset();
		SourcePlanar.Reset();
		VoicePlanar.Reset();
		EmitterPlanar.Reset();
		SourceScratch.Reset();

		ActiveVoices.store(0, Atomic::MemoryOrderRelease);
	}

	bool FAudioMixer::StartVoice(const FMixerVoiceDesc& Desc)
	{
		if (!IsInitialized() || Desc.Source == nullptr || Desc.Slot >= MaxVoices)
		{
			return false;
		}

		return StartQueue.TryEnqueue(Desc);
	}

	bool FAudioMixer::PostCommand(const FAudioCommand& Cmd)
	{
		if (!IsInitialized())
		{
			return false;
		}

		return CommandQueue.TryEnqueue(Cmd);
	}

	EAudioVoiceState FAudioMixer::GetSlotState(uint32 Slot) const
	{
		if (Slot >= MaxVoices)
		{
			return EAudioVoiceState::Free;
		}
		return (EAudioVoiceState)SlotState[Slot].load(Atomic::MemoryOrderAcquire);
	}

	uint32 FAudioMixer::GetSlotGeneration(uint32 Slot) const
	{
		return Slot < MaxVoices ? SlotGeneration[Slot].load(Atomic::MemoryOrderAcquire) : 0u;
	}

	bool FAudioMixer::IsVoiceLive(uint32 Slot, uint32 Generation) const
	{
		// Generation first, so a match pairs it with that voice's own state rather than its predecessor's Free.
		return Slot < MaxVoices
			&& SlotGeneration[Slot].load(Atomic::MemoryOrderAcquire) == Generation
			&& SlotState[Slot].load(Atomic::MemoryOrderAcquire) != (uint8)EAudioVoiceState::Free;
	}

	uint64 FAudioMixer::GetSlotFrame(uint32 Slot) const
	{
		return Slot < MaxVoices ? SlotFrame[Slot].load(Atomic::MemoryOrderRelaxed) : 0;
	}

	float FAudioMixer::GetSlotWorth(uint32 Slot) const
	{
		return Slot < MaxVoices ? SlotWorth[Slot].load(Atomic::MemoryOrderRelaxed) : kIrreplaceable;
	}

	void FAudioMixer::PublishSlot(uint32 Slot, EAudioVoiceState State, uint64 Frame)
	{
		SlotFrame[Slot].store(Frame, Atomic::MemoryOrderRelaxed);
		SlotState[Slot].store((uint8)State, Atomic::MemoryOrderRelease);
	}

	void FAudioMixer::SetBusVolume(EAudioBus Bus, float Volume)
	{
		BusVolumes[(uint32)Bus].store(Math::Max(Volume, 0.0f), Atomic::MemoryOrderRelaxed);
	}

	float FAudioMixer::GetBusVolume(EAudioBus Bus) const
	{
		return BusVolumes[(uint32)Bus].load(Atomic::MemoryOrderRelaxed);
	}

	void FAudioMixer::SetBusMuted(EAudioBus Bus, bool bMuted)
	{
		BusMuted[(uint32)Bus].store(bMuted, Atomic::MemoryOrderRelaxed);
	}

	bool FAudioMixer::IsBusMuted(EAudioBus Bus) const
	{
		return BusMuted[(uint32)Bus].load(Atomic::MemoryOrderRelaxed);
	}

	void FAudioMixer::SetBusPitch(EAudioBus Bus, float Pitch)
	{
		BusPitches[(uint32)Bus].store(Math::Clamp(Pitch, MinRatio, MaxRatio), Atomic::MemoryOrderRelaxed);
	}

	void FAudioMixer::SetBusLowPass(EAudioBus Bus, float CutoffHz)
	{
		BusLowPasses[(uint32)Bus].store(CutoffHz >= kOpenCutoff ? kNoCutoff : Math::Max(CutoffHz, 20.0f), Atomic::MemoryOrderRelaxed);
	}

	void FAudioMixer::SetBusReverbSend(EAudioBus Bus, float Send)
	{
		BusReverbSends[(uint32)Bus].store(Math::Clamp(Send, 0.0f, 1.0f), Atomic::MemoryOrderRelaxed);
	}

	float FAudioMixer::GetBusReverbSend(EAudioBus Bus) const
	{
		return BusReverbSends[(uint32)Bus].load(Atomic::MemoryOrderRelaxed);
	}

	void FAudioMixer::SetReverbParams(const FAudioReverbParams& Params)
	{
		PendingReverbParams = Params;
		Reverb.SetParams(Params);
	}

	FAudioReverbParams FAudioMixer::GetReverbParams() const
	{
		return Reverb.IsInitialized() ? Reverb.GetParams() : PendingReverbParams;
	}

	void FAudioMixer::SetDopplerScale(float Scale)
	{
		DopplerScale.store(Math::Max(Scale, 0.0f), Atomic::MemoryOrderRelaxed);
	}

	void FAudioMixer::SetVolumeSmoothing(float Milliseconds)
	{
		const float Frames = Math::Max(Milliseconds, 0.0f) * 0.001f * (float)SampleRate;
		GainRampFrames.store((uint32)Frames, Atomic::MemoryOrderRelaxed);
	}

	void FAudioMixer::SetMaxAudibleVoices(uint32 MaxCount)
	{
		MaxAudibleVoices.store(Math::Clamp(MaxCount, 1u, MaxVoices), Atomic::MemoryOrderRelaxed);
	}

	void FAudioMixer::SetListener(uint32 Index, FVector3 Position, FQuat Rotation, FVector3 Velocity)
	{
		if (Index >= MaxListeners)
		{
			return;
		}

		const FVector3 Forward = Math::Normalize(Math::Rotate(Rotation, FVector3(0.0f, 0.0f, 1.0f)));
		const FVector3 Up      = Math::Normalize(Math::Rotate(Rotation, FVector3(0.0f, 1.0f, 0.0f)));

		const uint32 Version = ListenerVersion[Index].load(Atomic::MemoryOrderRelaxed);
		ListenerVersion[Index].store(Version + 1, Atomic::MemoryOrderRelease);
		std::atomic_thread_fence(Atomic::MemoryOrderRelease);

		Listeners[Index].Position = Position;
		Listeners[Index].Forward  = Forward;
		Listeners[Index].Up       = Up;
		Listeners[Index].Right    = Math::Cross(Up, Forward);
		Listeners[Index].Velocity = Velocity;

		ListenerVersion[Index].store(Version + 2, Atomic::MemoryOrderRelease);
	}

	void FAudioMixer::SetListenerEnabled(uint32 Index, bool bEnabled)
	{
		if (Index >= MaxListeners)
		{
			return;
		}

		const uint32 Version = ListenerVersion[Index].load(Atomic::MemoryOrderRelaxed);
		ListenerVersion[Index].store(Version + 1, Atomic::MemoryOrderRelease);
		std::atomic_thread_fence(Atomic::MemoryOrderRelease);
		Listeners[Index].bEnabled = bEnabled;
		ListenerVersion[Index].store(Version + 2, Atomic::MemoryOrderRelease);
	}

	void FAudioMixer::ReadListener(uint32 Index, FMixerListener& Out) const
	{
		// Retries through a torn read rather than blocking the writer, which is the game thread.
		for (uint32 Attempt = 0; Attempt < 8; ++Attempt)
		{
			const uint32 Before = ListenerVersion[Index].load(Atomic::MemoryOrderAcquire);
			if ((Before & 1u) != 0)
			{
				continue;
			}

			Out = Listeners[Index];
			std::atomic_thread_fence(Atomic::MemoryOrderAcquire);

			if (ListenerVersion[Index].load(Atomic::MemoryOrderAcquire) == Before)
			{
				return;
			}
		}

		Out = FMixerListener();
	}

	bool FAudioMixer::GetListener(uint32 Index, FMixerListener& Out) const
	{
		if (Index >= MaxListeners)
		{
			return false;
		}
		ReadListener(Index, Out);
		return Out.bEnabled;
	}

	void FAudioMixer::SnapshotListeners()
	{
		BlockListenerCount = 0;
		for (uint32 i = 0; i < MaxListeners; ++i)
		{
			FMixerListener Candidate;
			ReadListener(i, Candidate);
			if (Candidate.bEnabled)
			{
				BlockListeners[BlockListenerCount++] = Candidate;
			}
		}
	}

	const FMixerListener& FAudioMixer::NearestListener(const FVector3& Position) const
	{
		if (BlockListenerCount == 0)
		{
			return DefaultListener;
		}

		uint32 Best = 0;
		float BestDistance = Math::LengthSquared(Position - BlockListeners[0].Position);
		for (uint32 i = 1; i < BlockListenerCount; ++i)
		{
			const float Distance = Math::LengthSquared(Position - BlockListeners[i].Position);
			if (Distance < BestDistance)
			{
				Best = i;
				BestDistance = Distance;
			}
		}
		return BlockListeners[Best];
	}

	void FAudioMixer::ResetResampler(FVoice& Voice)
	{
		// Silence before the first frame, so the window can center on frame zero from the start.
		for (uint32 c = 0; c < MaxChannels; ++c)
		{
			for (uint32 f = 0; f < FAudioResampler::HistoryFrames; ++f)
			{
				Voice.Carry[c][f] = 0.0f;
			}
		}
		Voice.CarryCount = FAudioResampler::HistoryFrames;
		Voice.ReadPos = (double)FAudioResampler::HistoryFrames;
		Voice.EndPos = 0.0;
		Voice.bSourceDrained = false;
		Voice.bPrimed = true;
	}

	void FAudioMixer::DrainStarts()
	{
		FMixerVoiceDesc Desc;
		while (StartQueue.TryDequeue(Desc))
		{
			// The scratch buffers hold at most MaxChannels, so a wider source is refused rather than overrun them.
			if (Desc.Slot >= MaxVoices || Desc.Source == nullptr || Desc.Source->GetChannelCount() == 0 || Desc.Source->GetChannelCount() > MaxChannels)
			{
				continue;
			}

			FVoice& Voice = Voices[Desc.Slot];

			Voice = FVoice();
			Voice.Source       = Desc.Source;
			Voice.Generation   = Desc.Generation;
			Voice.bActive      = true;
			Voice.bGenerated   = Desc.bGenerated;
			Voice.bPaused      = Desc.Params.bStartPaused;
			Voice.bSpatialized = Desc.Params.bSpatialized;
			Voice.Bus          = Desc.Params.Bus;
			Voice.Owner        = Desc.Owner;
			Voice.Priority     = Desc.Params.Priority;
			Voice.BaseVolume   = Desc.Params.Volume;
			Voice.VolumeTarget = Desc.Params.Volume;
			Voice.VolumeRamp   = 0.0f;
			Voice.Pitch        = Desc.Params.Pitch;
			Voice.Position     = Desc.Params.Position;
			Voice.Velocity     = Desc.Params.Velocity;
			Voice.Direction    = Desc.Params.Direction;
			Voice.Attenuation  = Desc.Params.Attenuation;

			Voice.StartDelayFrames = (uint64)(Math::Max(Desc.Params.StartDelaySeconds, 0.0f) * (float)SampleRate);

			if (Desc.Params.FadeInSeconds > 0.0f)
			{
				Voice.FadeGain   = 0.0f;
				Voice.FadeTarget = 1.0f;
				Voice.FadeStep   = 1.0f / Math::Max(Desc.Params.FadeInSeconds * (float)SampleRate, 1.0f);
			}

			ResetResampler(Voice);

			Voice.Source->SetLooping(Desc.Params.bLooping && !Desc.bGenerated);
			if (Desc.Params.StartFrame != 0)
			{
				Voice.Source->Seek(Desc.Params.StartFrame);
			}

			SlotWorth[Desc.Slot].store(kIrreplaceable, Atomic::MemoryOrderRelaxed);
			PublishSlot(Desc.Slot, Voice.bPaused ? EAudioVoiceState::Paused : EAudioVoiceState::Playing, 0);
			SlotGeneration[Desc.Slot].store(Desc.Generation, Atomic::MemoryOrderRelease);
		}
	}

	void FAudioMixer::DrainCommands()
	{
		FAudioCommand Cmd;
		while (CommandQueue.TryDequeue(Cmd))
		{
			ApplyCommand(Cmd);
		}
	}

	void FAudioMixer::DeactivateVoice(FVoice& Voice, uint32 Slot)
	{
		Voice.bActive = false;
		Voice.Source  = nullptr;
		PublishSlot(Slot, EAudioVoiceState::Free, 0);
	}

	void FAudioMixer::StopVoice(FVoice& Voice, uint32 Slot, const FAudioCommand& Cmd)
	{
		// Paused, start-delayed and virtual voices make no sound, so a fade would be heard by nobody.
		const bool bRendering = !Voice.bPaused && Voice.StartDelayFrames == 0 && Voice.bAudible;
		if (bRendering && Cmd.StopMode == EAudioStopMode::AllowFadeOut && Cmd.ValueA > 0.0f)
		{
			Voice.FadeTarget     = 0.0f;
			Voice.FadeStep       = 1.0f / Math::Max(Cmd.ValueA * (float)SampleRate, 1.0f);
			Voice.bStopAfterFade = true;
		}
		else
		{
			DeactivateVoice(Voice, Slot);
		}
	}

	void FAudioMixer::ApplyCommand(const FAudioCommand& Cmd)
	{
		if (Cmd.Type == EAudioCommandType::UpdateListener)
		{
			return;
		}

		if (Cmd.Type == EAudioCommandType::StopAll)
		{
			for (uint32 Slot = 0; Slot < MaxVoices; ++Slot)
			{
				FVoice& Voice = Voices[Slot];
				if (Voice.bActive)
				{
					StopVoice(Voice, Slot, Cmd);
				}
			}
			return;
		}

		const uint32 Slot = Cmd.Handle.Index;
		if (Slot >= MaxVoices)
		{
			return;
		}

		FVoice& Voice = Voices[Slot];
		if (!Voice.bActive || Voice.Generation != Cmd.Handle.Generation)
		{
			return;
		}

		const float Nyquist = (float)SampleRate * 0.49f;

		switch (Cmd.Type)
		{
		case EAudioCommandType::StopSound:
			StopVoice(Voice, Slot, Cmd);
			break;

		case EAudioCommandType::SetVolume:
			Voice.BaseVolume   = Math::Max(Cmd.ValueA, 0.0f);
			Voice.VolumeTarget = Voice.BaseVolume;
			Voice.VolumeRamp   = 0.0f;
			break;
		case EAudioCommandType::SetPitch:       Voice.Pitch = Math::Clamp(Cmd.ValueA, MinRatio, MaxRatio); break;
		case EAudioCommandType::SetPosition:    Voice.Position = Cmd.Vector; break;
		case EAudioCommandType::SetVelocity:    Voice.Velocity = Cmd.Vector; break;
		case EAudioCommandType::SetDirection:   Voice.Direction = Cmd.Vector; break;
		case EAudioCommandType::SetAttenuation: Voice.Attenuation = Cmd.Attenuation; break;
		case EAudioCommandType::SetBus:         Voice.Bus = Cmd.Bus; break;
		case EAudioCommandType::SetPriority:    Voice.Priority = Cmd.ByteValue; break;
		case EAudioCommandType::SetPan:         Voice.Attenuation.Pan = Math::Clamp(Cmd.ValueA, -1.0f, 1.0f); break;

		case EAudioCommandType::SetLooping:
			if (Voice.Source != nullptr && !Voice.bGenerated)
			{
				Voice.Source->SetLooping(Cmd.bValue);
			}
			break;

		case EAudioCommandType::SetMinMaxDistance:
			Voice.Attenuation.MinDistance = Cmd.ValueA;
			Voice.Attenuation.MaxDistance = Cmd.ValueB;
			break;

		case EAudioCommandType::SetPaused:
			Voice.bPaused = Cmd.bValue;
			PublishSlot(Slot, Voice.bPaused ? EAudioVoiceState::Paused : EAudioVoiceState::Playing, Voice.PlayedFrames);
			break;

		case EAudioCommandType::SetPropagation:
			Voice.Propagation.DirectGain       = Math::Clamp(Cmd.ValueA, 0.0f, 1.0f);
			Voice.Propagation.CutoffHz         = Cmd.ValueB <= 0.0f ? 0.0f : Math::Clamp(Cmd.ValueB, 20.0f, Nyquist);
			Voice.Propagation.ReverbScale      = Math::Clamp(Cmd.ValueC, 0.0f, 4.0f);
			Voice.Propagation.bRedirected      = Cmd.bValue;
			Voice.Propagation.ApparentPosition = Cmd.Vector;
			Voice.Propagation.PathLength       = Math::Max(Cmd.VectorB.x, 0.0f);
			break;

		case EAudioCommandType::SetLowPassCutoff:
			Voice.LowPassCutoff = Cmd.ValueA <= 0.0f ? 0.0f : Math::Clamp(Cmd.ValueA, 20.0f, Nyquist);
			break;

		case EAudioCommandType::SetHighPassCutoff:
			Voice.HighPassCutoff = Cmd.ValueA <= 0.0f ? 0.0f : Math::Clamp(Cmd.ValueA, 20.0f, Nyquist);
			break;

		case EAudioCommandType::FadeTo:
			// Reaches Volume itself, so a voice started silent can fade up rather than scaling a zero.
			Voice.VolumeTarget = Math::Max(Cmd.ValueA, 0.0f);
			Voice.VolumeRamp   = Math::Abs(Voice.VolumeTarget - Voice.BaseVolume) / Math::Max(Cmd.ValueB * (float)SampleRate, 1.0f);
			if (Voice.VolumeRamp <= 0.0f)
			{
				Voice.BaseVolume = Voice.VolumeTarget;
			}
			break;

		case EAudioCommandType::SeekToFrame:
			if (Voice.Source != nullptr && Voice.Source->IsSeekable())
			{
				Voice.Source->Seek(Cmd.FrameValue);
				ResetResampler(Voice);
			}
			break;

		default:
			break;
		}
	}

	float FAudioMixer::ComputeVoicePitch(const FVoice& Voice, const FMixerListener& Listener, const FVector3& ToVoice) const
	{
		float Pitch = Voice.Pitch * BusPitches[(uint32)Voice.Bus].load(Atomic::MemoryOrderRelaxed);

		const float Doppler = Voice.Attenuation.DopplerFactor * DopplerScale.load(Atomic::MemoryOrderRelaxed);
		if (Voice.bSpatialized && Doppler > 0.0f)
		{
			const float Distance = Math::Length(ToVoice);
			if (Distance > 0.0001f)
			{
				const FVector3 Direction = ToVoice / Distance;
				const bool bRidesWithListener = Voice.Attenuation.Positioning == EAudioPositioning::Relative;
				const float ListenerSpeed = bRidesWithListener ? 0.0f : Math::Dot(Listener.Velocity, Direction);
				const float VoiceSpeed    = Math::Dot(Voice.Velocity, Direction);

				const float Denominator = AudioDsp::kSpeedOfSound + VoiceSpeed;
				if (Math::Abs(Denominator) > 0.0001f)
				{
					const float Shift = (AudioDsp::kSpeedOfSound + ListenerSpeed) / Denominator;
					Pitch *= Math::Clamp(1.0f + Doppler * (Shift - 1.0f), kMinDopplerPitch, kMaxDopplerPitch);
				}
			}
		}

		return Pitch;
	}

	bool FAudioMixer::PrepareVoice(FVoice& Voice, uint32 Frames, EAudioOutputMode Mode)
	{
		FVoiceBlock& Block = Voice.Block;

		if (Voice.VolumeRamp > 0.0f)
		{
			const float Delta = Voice.VolumeTarget - Voice.BaseVolume;
			const float Step  = Voice.VolumeRamp * (float)Frames;
			Voice.BaseVolume += Delta > 0.0f ? Math::Min(Step, Delta) : Math::Max(-Step, Delta);
			if (Voice.BaseVolume == Voice.VolumeTarget)
			{
				Voice.VolumeRamp = 0.0f;
			}
		}

		if (Voice.FadeStep > 0.0f && Voice.FadeGain != Voice.FadeTarget)
		{
			const float Delta = Voice.FadeTarget - Voice.FadeGain;
			const float Step  = Voice.FadeStep * (float)Frames;
			Voice.FadeGain += Delta > 0.0f ? Math::Min(Step, Delta) : Math::Max(-Step, Delta);
		}

		const uint32 SourceRate = Voice.Source->GetSampleRate();
		if (SourceRate == 0)
		{
			return false;
		}

		const float Nyquist = (float)SampleRate * 0.49f;

		// Zero rather than skipped, so an unheard owner's voice ramps down instead of clicking and keeps its place.
		float Gain = IsOwnerAudible(Voice.Owner) ? Voice.BaseVolume * Voice.FadeGain : 0.0f;
		float Send = Gain * Voice.Attenuation.ReverbSend;
		float LowCut = Voice.LowPassCutoff > 0.0f ? Voice.LowPassCutoff : Nyquist;

		Block.Listener = BlockListenerCount > 0 ? BlockListeners[0] : DefaultListener;
		Block.LocalDirection = FVector3(0.0f, 0.0f, 1.0f);
		Block.Spread = 0.0f;
		Block.Distance = 0.0f;
		FVector3 ToVoice(0.0f);

		if (Voice.bSpatialized)
		{
			const bool bRelative = Voice.Attenuation.Positioning == EAudioPositioning::Relative;
			if (!bRelative)
			{
				Block.Listener = NearestListener(Voice.Position);
			}
			const FMixerListener& Listener = Block.Listener;

			FVector3 Local;
			float Distance = 0.0f;
			if (bRelative)
			{
				// Head locked, so the position is already in listener space.
				Local = Voice.Position;
				Distance = Math::Length(Local);
				ToVoice = Listener.Right * Local.x + Listener.Up * Local.y + Listener.Forward * Local.z;
			}
			else
			{
				ToVoice = Voice.Position - Listener.Position;
				FVector3 Heard = ToVoice;
				Distance = Math::Length(ToVoice);
				if (Voice.Propagation.bRedirected)
				{
					Heard = Voice.Propagation.ApparentPosition - Listener.Position;
					Distance = Math::Max(Voice.Propagation.PathLength, Math::Length(Heard));
				}
				Local = AudioSpatial::ToListenerSpace(Heard, Listener.Right, Listener.Up, Listener.Forward);

				Gain *= Voice.Propagation.DirectGain;
				Send *= Voice.Propagation.ReverbScale;
				if (Voice.Propagation.CutoffHz > 0.0f)
				{
					LowCut = Math::Min(LowCut, Voice.Propagation.CutoffHz);
				}
			}

			const float DistanceGain = AttenuationGain(Voice.Attenuation, Distance);
			Gain *= DistanceGain * ConeGain(Voice.Attenuation, Voice.Direction, -ToVoice);

			// The room's reverberant field thins out more slowly than the direct sound, so distant voices sound wetter.
			Send *= Math::Sqrt(DistanceGain);

			const float LocalLength = Math::Length(Local);
			if (LocalLength > 1e-4f)
			{
				Block.LocalDirection = Local / LocalLength;

				if (Voice.Attenuation.DirectionalFactor > 0.0f)
				{
					const float Facing = Block.LocalDirection.z;
					Gain *= Math::Lerp(1.0f, Math::Clamp(Facing * 0.5f + 0.5f, 0.0f, 1.0f), Voice.Attenuation.DirectionalFactor);
				}

				// The pinnae shade sound arriving from behind, which is the cue that separates back from front.
				const float Behind = Math::Clamp(-Block.LocalDirection.z, 0.0f, 1.0f);
				if (Behind > 0.0f)
				{
					const float RearCutoff = Mode == EAudioOutputMode::Headphones ? kRearCutoffHeadphones : kRearCutoffSpeakers;
					LowCut = Math::Min(LowCut, Math::Lerp(kOpenCutoff, RearCutoff, Behind * Behind));
				}
			}

			if (Voice.Attenuation.AirAbsorption > 0.0f)
			{
				LowCut = Math::Min(LowCut, kOpenCutoff / (1.0f + Distance * kAirAbsorptionPerMeter * Voice.Attenuation.AirAbsorption));
			}

			Block.Spread = AudioSpatial::SourceSpread(Voice.Attenuation.SourceRadius, Distance, Voice.Attenuation.Spread);
			Block.Distance = Distance;
		}

		const float Pitch = ComputeVoicePitch(Voice, Block.Listener, ToVoice);
		Block.Ratio    = Math::Clamp((float)SourceRate / (float)SampleRate * Pitch, MinRatio, MaxRatio);
		Block.Bucket   = FAudioResampler::BucketForRatio(Block.Ratio);
		Block.DryGain  = Gain;
		Block.SendGain = Send;
		const float BusCut = Math::Min(BusLowPasses[(uint32)Voice.Bus].load(Atomic::MemoryOrderRelaxed), BusLowPasses[(uint32)EAudioBus::Master].load(Atomic::MemoryOrderRelaxed));
		Block.LowCut   = Math::Min(Math::Min(LowCut, BusCut), Nyquist);
		Block.HighCut  = Voice.HighPassCutoff;

		const uint32 BusIndex = (uint32)Voice.Bus;
		const float BusGain = BusMuted[BusIndex].load(Atomic::MemoryOrderRelaxed) ? 0.0f : BusVolumes[BusIndex].load(Atomic::MemoryOrderRelaxed);

		// The louder of now and last block, so a voice that just went quiet still renders its fade down.
		Block.Audibility = Math::Max(Gain, Voice.bAudible ? Voice.LastDryGain : 0.0f) * BusGain;
		Block.Score = Block.Audibility * (1.0f + (float)Voice.Priority / 64.0f);
		return true;
	}

	void FAudioMixer::AdvanceCarry(FVoice& Voice, const float* Planar, uint32 Filled, uint32 Channels, uint32 Frames)
	{
		const double NewPos = Voice.ReadPos + (double)Frames * (double)Voice.Block.Ratio;
		const int64 Keep = Math::Max((int64)Math::Floor(NewPos) - (int64)FAudioResampler::HistoryFrames, (int64)0);
		const uint32 Start = (uint32)Math::Min(Keep, (int64)Filled);
		const uint32 Count = Math::Min(Filled - Start, CarryFrames);

		for (uint32 c = 0; c < Channels; ++c)
		{
			const float* From = Planar + (size_t)c * PlanarFrames + Start;
			for (uint32 f = 0; f < Count; ++f)
			{
				Voice.Carry[c][f] = From[f];
			}
		}

		Voice.CarryCount = Count;
		Voice.ReadPos = NewPos - (double)Start;
		Voice.EndPos -= (double)Start;
	}

	uint32 FAudioMixer::ResampleVoice(FVoice& Voice, uint32 Frames, EAudioResamplerQuality Quality)
	{
		const uint32 Channels = Math::Clamp(Voice.Source->GetChannelCount(), 1u, MaxChannels);
		const double Ratio = (double)Voice.Block.Ratio;
		const uint32 Carry = Voice.CarryCount;

		const double Last = Voice.ReadPos + (double)(Frames - 1) * Ratio;
		const uint32 Needed = Math::Min((uint32)Math::Floor(Last) + FAudioResampler::LookaheadFrames + 1, PlanarFrames);

		float* Planar = SourcePlanar.GetData();
		for (uint32 c = 0; c < Channels; ++c)
		{
			float* To = Planar + (size_t)c * PlanarFrames;
			for (uint32 f = 0; f < Carry; ++f)
			{
				To[f] = Voice.Carry[c][f];
			}
		}

		uint32 Filled = Carry;
		if (Needed > Carry)
		{
			const uint32 Want = Needed - Carry;
			uint32 Got = 0;
			if (!Voice.bSourceDrained)
			{
				Got = Voice.Source->Pull(SourceScratch.GetData(), Want);

				const float* Interleaved = SourceScratch.GetData();
				for (uint32 c = 0; c < Channels; ++c)
				{
					float* To = Planar + (size_t)c * PlanarFrames + Carry;
					for (uint32 f = 0; f < Got; ++f)
					{
						To[f] = Interleaved[(size_t)f * Channels + c];
					}
				}

				// A live stream that underruns reads as silence; only a source that has truly ended marks where the sound stops.
				if (Got < Want && Voice.Source->IsAtEnd())
				{
					Voice.bSourceDrained = true;
					Voice.EndPos = (double)(Carry + Got);
				}
			}

			for (uint32 c = 0; c < Channels; ++c)
			{
				float* To = Planar + (size_t)c * PlanarFrames;
				for (uint32 f = Carry + Got; f < Needed; ++f)
				{
					To[f] = 0.0f;
				}
			}
			Filled = Needed;
		}

		uint32 Produced = Frames;
		if (Voice.bSourceDrained)
		{
			const double Remaining = Voice.EndPos - Voice.ReadPos;
			Produced = Remaining <= 0.0 ? 0u : (uint32)Math::Min((double)Frames, Math::Ceil(Remaining / Ratio));
		}

		float* Out = VoicePlanar.GetData();
		for (uint32 c = 0; c < Channels; ++c)
		{
			Resampler.Render(Quality, Planar + (size_t)c * PlanarFrames, Voice.ReadPos, Ratio, Produced, Voice.Block.Bucket, Out + (size_t)c * BlockFrames);
		}

		AdvanceCarry(Voice, Planar, Filled, Channels, Frames);
		return Produced;
	}

	void FAudioMixer::SkipVoice(FVoice& Voice, uint32 Frames)
	{
		const double NewPos = Voice.ReadPos + (double)Frames * (double)Voice.Block.Ratio;
		const int64 Keep = Math::Max((int64)Math::Floor(NewPos) - (int64)FAudioResampler::HistoryFrames, (int64)0);
		const uint32 Channels = Math::Clamp(Voice.Source->GetChannelCount(), 1u, MaxChannels);

		if (Keep <= (int64)Voice.CarryCount)
		{
			const uint32 Shift = (uint32)Keep;
			const uint32 Remaining = Voice.CarryCount - Shift;
			for (uint32 c = 0; c < Channels; ++c)
			{
				for (uint32 f = 0; f < Remaining; ++f)
				{
					Voice.Carry[c][f] = Voice.Carry[c][f + Shift];
				}
			}
			Voice.CarryCount = Remaining;
		}
		else
		{
			// The carry is spent, so the source skips straight to where the next audible block's history begins.
			const uint32 Wanted = (uint32)(Keep - (int64)Voice.CarryCount);
			if (!Voice.bSourceDrained)
			{
				const uint32 Skipped = Voice.Source->Skip(Wanted);
				if (Skipped < Wanted && Voice.Source->IsAtEnd())
				{
					Voice.bSourceDrained = true;
					Voice.EndPos = (double)(Voice.CarryCount + Skipped);
				}
			}
			Voice.CarryCount = 0;
		}

		Voice.ReadPos = NewPos - (double)Keep;
		Voice.EndPos -= (double)Keep;
		Voice.PlayedFrames += Frames;
	}

	void FAudioMixer::EnterVirtual(FVoice& Voice)
	{
		for (uint32 s = 0; s < MaxChannels; ++s)
		{
			for (uint32 o = 0; o < MaxChannels; ++o)
			{
				Voice.CurrentGain[s][o] = 0.0f;
			}
			Voice.LowPass[s].Reset();
			Voice.HighPass[s].Reset();
		}
		for (FBinauralEmitter& Emitter : Voice.Binaural)
		{
			Emitter.Reset();
		}
		Voice.CurrentSend = 0.0f;
		Voice.CurrentLowCut = 0.0f;
		Voice.CurrentHighCut = 0.0f;
		Voice.bGainPrimed = true;
		Voice.LastDryGain = 0.0f;
	}

	void FAudioMixer::FilterVoice(FVoice& Voice, uint32 Frames)
	{
		const uint32 Channels = Math::Clamp(Voice.Source->GetChannelCount(), 1u, MaxChannels);
		const float Rate = (float)SampleRate;
		const float Nyquist = Rate * 0.49f;
		const float K = AudioDsp::BlockSmoothing(Frames, Rate, kFilterSmoothingSeconds);
		float* Planar = VoicePlanar.GetData();

		const float LowTarget = Math::Clamp(Voice.Block.LowCut, 20.0f, Nyquist);
		Voice.CurrentLowCut = Voice.CurrentLowCut <= 0.0f ? LowTarget : GlideFrequency(Voice.CurrentLowCut, LowTarget, K);

		if (Voice.CurrentLowCut < Nyquist * 0.98f)
		{
			const AudioDsp::FStateVariableFilter::FCoefficients C = AudioDsp::FStateVariableFilter::Make(Voice.CurrentLowCut, Rate);
			for (uint32 c = 0; c < Channels; ++c)
			{
				float* X = Planar + (size_t)c * BlockFrames;
				AudioDsp::FStateVariableFilter& Filter = Voice.LowPass[c];
				for (uint32 f = 0; f < Frames; ++f)
				{
					X[f] = Filter.LowPass(X[f], C);
				}
			}
		}
		else
		{
			for (uint32 c = 0; c < Channels; ++c)
			{
				Voice.LowPass[c].Reset();
			}
		}

		const float HighTarget = Voice.Block.HighCut > 0.0f ? Math::Clamp(Voice.Block.HighCut, kHighPassFloor, Nyquist) : kHighPassFloor;
		if (Voice.CurrentHighCut <= 0.0f && HighTarget <= kHighPassFloor)
		{
			return;
		}

		Voice.CurrentHighCut = GlideFrequency(Math::Max(Voice.CurrentHighCut, kHighPassFloor), HighTarget, K);
		if (Voice.CurrentHighCut <= kHighPassFloor * 1.05f && HighTarget <= kHighPassFloor)
		{
			Voice.CurrentHighCut = 0.0f;
			for (uint32 c = 0; c < Channels; ++c)
			{
				Voice.HighPass[c].Reset();
			}
			return;
		}

		const AudioDsp::FStateVariableFilter::FCoefficients C = AudioDsp::FStateVariableFilter::Make(Voice.CurrentHighCut, Rate);
		for (uint32 c = 0; c < Channels; ++c)
		{
			float* X = Planar + (size_t)c * BlockFrames;
			AudioDsp::FStateVariableFilter& Filter = Voice.HighPass[c];
			for (uint32 f = 0; f < Frames; ++f)
			{
				X[f] = Filter.HighPass(X[f], C);
			}
		}
	}

	uint32 FAudioMixer::EmitterDirections(const FVoice& Voice, FVector3* OutDirections) const
	{
		const uint32 Channels = Math::Clamp(Voice.Source->GetChannelCount(), 1u, MaxChannels);
		const uint32 Emitters = Channels == 1 ? 1u : 2u;
		const FVector3 Center = Voice.Block.LocalDirection;

		// A script pan swings the image round the listener, a full pan being a quarter turn.
		const float PanAngle = Voice.Attenuation.Pan * Math::HalfPi<float>();

		// A stereo source is two emitters whose spacing narrows with distance, as a real object of fixed width would.
		const float Reference = Math::Max(Voice.Attenuation.MinDistance, 1.0f);
		const float Closeness = Voice.Block.Distance > Reference ? Reference / Voice.Block.Distance : 1.0f;
		const float HalfWidth = Emitters == 1 ? 0.0f : Math::Radians(Voice.Attenuation.StereoSpread) * 0.5f * Closeness;

		for (uint32 e = 0; e < Emitters; ++e)
		{
			const float Angle = PanAngle + (Emitters == 1 ? 0.0f : (e == 0 ? -HalfWidth : HalfWidth));
			const float Cos = Math::Cos(Angle);
			const float Sin = Math::Sin(Angle);
			OutDirections[e] = FVector3(Center.x * Cos + Center.z * Sin, Center.y, Center.z * Cos - Center.x * Sin);
		}
		return Emitters;
	}

	void FAudioMixer::ComputeSpeakerMatrix(const FVoice& Voice, float (*OutMatrix)[MaxChannels]) const
	{
		const uint32 Channels = Math::Clamp(Voice.Source->GetChannelCount(), 1u, MaxChannels);
		const float Gain = Voice.Block.DryGain;

		if (!Voice.bSpatialized)
		{
			ChannelMatrix(Channels, NumChannels, Voice.Attenuation.Pan, Gain, OutMatrix);
			return;
		}

		FVector3 Directions[MaxEmitters];
		const uint32 Emitters = EmitterDirections(Voice, Directions);

		float Gains[MaxEmitters][MaxChannels] = {};
		for (uint32 e = 0; e < Emitters; ++e)
		{
			AudioSpatial::ComputeSpeakerGains(Layout, Directions[e], Voice.Block.Spread, Gains[e]);
		}

		const float Weight = Channels <= 2 ? 1.0f : Math::Sqrt(2.0f / (float)Channels);
		for (uint32 s = 0; s < Channels; ++s)
		{
			const uint32 Emitter = Emitters == 1 ? 0u : (s % 2);
			for (uint32 o = 0; o < NumChannels; ++o)
			{
				OutMatrix[s][o] = Gains[Emitter][o] * Gain * Weight;
			}
		}
	}

	void FAudioMixer::MixSpeakers(FVoice& Voice, uint32 Frames, float BlockAlpha, bool bFadeOut)
	{
		const uint32 Channels = Math::Clamp(Voice.Source->GetChannelCount(), 1u, MaxChannels);

		float Target[MaxChannels][MaxChannels] = {};
		if (!bFadeOut)
		{
			ComputeSpeakerMatrix(Voice, Target);
		}

		if (!Voice.bGainPrimed)
		{
			for (uint32 s = 0; s < Channels; ++s)
			{
				for (uint32 o = 0; o < NumChannels; ++o)
				{
					Voice.CurrentGain[s][o] = Target[s][o];
				}
			}
			Voice.bGainPrimed = true;
		}

		float* Bus = BusAccum.GetData() + (size_t)(uint32)Voice.Bus * BlockFrames * NumChannels;
		const float InvFrames = 1.0f / (float)Frames;

		for (uint32 s = 0; s < Channels; ++s)
		{
			const float* X = VoicePlanar.GetData() + (size_t)s * BlockFrames;
			for (uint32 o = 0; o < NumChannels; ++o)
			{
				const float Start = Voice.CurrentGain[s][o];
				const float End = Start + (Target[s][o] - Start) * BlockAlpha;
				Voice.CurrentGain[s][o] = End;
				if (Start == 0.0f && End == 0.0f)
				{
					continue;
				}

				const float Step = (End - Start) * InvFrames;
				float Gain = Start;
				for (uint32 f = 0; f < Frames; ++f)
				{
					Bus[(size_t)f * NumChannels + o] += X[f] * Gain;
					Gain += Step;
				}
			}
		}
	}

	void FAudioMixer::MixBinaural(FVoice& Voice, uint32 Frames, float BlockAlpha, bool bFadeOut)
	{
		const uint32 Channels = Math::Clamp(Voice.Source->GetChannelCount(), 1u, MaxChannels);

		FVector3 Directions[MaxEmitters];
		const uint32 Emitters = EmitterDirections(Voice, Directions);

		const float* Inputs[MaxEmitters] = { VoicePlanar.GetData(), VoicePlanar.GetData() + BlockFrames };
		if (Channels > 2)
		{
			const float Weight = Math::Sqrt(2.0f / (float)Channels);
			for (uint32 e = 0; e < MaxEmitters; ++e)
			{
				float* Mixed = EmitterPlanar.GetData() + (size_t)e * BlockFrames;
				for (uint32 f = 0; f < Frames; ++f)
				{
					Mixed[f] = 0.0f;
				}
				for (uint32 s = e; s < Channels; s += 2)
				{
					const float* X = VoicePlanar.GetData() + (size_t)s * BlockFrames;
					for (uint32 f = 0; f < Frames; ++f)
					{
						Mixed[f] += X[f] * Weight;
					}
				}
				Inputs[e] = Mixed;
			}
		}

		const float Target = bFadeOut ? 0.0f : Voice.Block.DryGain;
		if (!Voice.bGainPrimed)
		{
			for (uint32 e = 0; e < Emitters; ++e)
			{
				Voice.CurrentGain[e][0] = Target;
			}
			Voice.bGainPrimed = true;
		}

		float* Bus = BusAccum.GetData() + (size_t)(uint32)Voice.Bus * BlockFrames * NumChannels;
		for (uint32 e = 0; e < Emitters; ++e)
		{
			FBinauralEmitter& Emitter = Voice.Binaural[e];
			Emitter.SetTarget(Directions[e], Voice.Block.Spread, (float)SampleRate);

			const float Start = Voice.CurrentGain[e][0];
			const float End = Start + (Target - Start) * BlockAlpha;
			Voice.CurrentGain[e][0] = End;
			Emitter.Render(Inputs[e], Frames, Bus, NumChannels, Start, End);
		}
	}

	void FAudioMixer::MixSend(FVoice& Voice, uint32 Frames, float BlockAlpha, bool bFadeOut)
	{
		const float BusSend = BusReverbSends[(uint32)Voice.Bus].load(Atomic::MemoryOrderRelaxed);
		if (BusSend <= 0.0f && Voice.CurrentSend == 0.0f)
		{
			return;
		}

		const uint32 Channels = Math::Clamp(Voice.Source->GetChannelCount(), 1u, MaxChannels);
		const float Target = (bFadeOut || BusSend <= 0.0f) ? 0.0f : Voice.Block.SendGain / (float)Channels;
		const float Start = Voice.PlayedFrames == 0 ? Target : Voice.CurrentSend;
		const float End = Start + (Target - Start) * BlockAlpha;
		Voice.CurrentSend = End;
		if (Start == 0.0f && End == 0.0f)
		{
			return;
		}

		float* Send = SendAccum.GetData() + (size_t)(uint32)Voice.Bus * BlockFrames;
		const float Step = (End - Start) / (float)Frames;
		for (uint32 s = 0; s < Channels; ++s)
		{
			const float* X = VoicePlanar.GetData() + (size_t)s * BlockFrames;
			float Gain = Start;
			for (uint32 f = 0; f < Frames; ++f)
			{
				Send[f] += X[f] * Gain;
				Gain += Step;
			}
		}
	}

	void FAudioMixer::RenderVoice(FVoice& Voice, uint32 Frames, bool bFadeOut, EAudioOutputMode Mode, EAudioResamplerQuality Quality)
	{
		const uint32 Produced = ResampleVoice(Voice, Frames, Quality);
		if (Produced == 0)
		{
			return;
		}

		FilterVoice(Voice, Produced);

		// A gain edit ramps across the block instead of stepping, which is what removes the click.
		const uint32 RampFrames = Math::Max(GainRampFrames.load(Atomic::MemoryOrderRelaxed), 1u);
		const float BlockAlpha = bFadeOut ? 1.0f : Math::Min((float)Produced / (float)RampFrames, 1.0f);

		const bool bBinaural = Mode == EAudioOutputMode::Headphones && Voice.bSpatialized && NumChannels >= 2;
		if (bBinaural != Voice.bBinauralLast && Voice.PlayedFrames > 0)
		{
			// The two paths keep their gains in different shapes, so a switch fades the new one in from silence.
			EnterVirtual(Voice);
		}
		Voice.bBinauralLast = bBinaural;

		if (bBinaural)
		{
			MixBinaural(Voice, Produced, BlockAlpha, bFadeOut);
		}
		else
		{
			MixSpeakers(Voice, Produced, BlockAlpha, bFadeOut);
		}
		MixSend(Voice, Produced, BlockAlpha, bFadeOut);

		Voice.PlayedFrames += Produced;
		Voice.LastDryGain = bFadeOut ? 0.0f : Voice.Block.DryGain;
	}

	void FAudioMixer::ResetLimiter()
	{
		LimiterEnvelope = 1.0f;
		LimiterFrame = 0;
		LimiterMinHead = 0;
		LimiterMinTail = 0;
		LimiterSum = (double)LimiterLookahead;
		for (uint32 i = 0; i < LimiterRingSize; ++i)
		{
			LimiterRequired[i] = 1.0f;
			LimiterSmoothed[i] = 1.0f;
		}
		for (float& Sample : LimiterDelay)
		{
			Sample = 0.0f;
		}
	}

	void FAudioMixer::ApplyMaster(float* RESTRICT Out, uint32 Frames)
	{
		const float MasterGain = BusMuted[(uint32)EAudioBus::Master].load(Atomic::MemoryOrderRelaxed)
			? 0.0f
			: BusVolumes[(uint32)EAudioBus::Master].load(Atomic::MemoryOrderRelaxed);

		constexpr uint32 Mask = LimiterRingSize - 1;
		const uint32 Lookahead = LimiterLookahead;
		const double InvLookahead = 1.0 / (double)Lookahead;

		// The gain reaches each peak before it plays, as a minimum held over the lookahead and then averaged over it.
		for (uint32 Frame = 0; Frame < Frames; ++Frame)
		{
			const uint32 Now = (uint32)LimiterFrame++;
			const uint32 At = Now & Mask;

			float Peak = 0.0f;
			for (uint32 c = 0; c < NumChannels; ++c)
			{
				const float Sample = MasterAccum[(size_t)Frame * NumChannels + c] * MasterGain;
				LimiterDelay[At * MaxChannels + c] = Sample;
				Peak = Math::Max(Peak, Math::Abs(Sample));
			}

			const float Required = Peak > LimiterCeiling ? LimiterCeiling / Peak : 1.0f;
			LimiterRequired[At] = Required;

			while (LimiterMinTail != LimiterMinHead && LimiterRequired[LimiterMinQueue[(LimiterMinTail - 1) & Mask] & Mask] >= Required)
			{
				--LimiterMinTail;
			}
			LimiterMinQueue[LimiterMinTail & Mask] = Now;
			++LimiterMinTail;
			while (Now - LimiterMinQueue[LimiterMinHead & Mask] > Lookahead)
			{
				++LimiterMinHead;
			}
			const float Held = LimiterRequired[LimiterMinQueue[LimiterMinHead & Mask] & Mask];

			LimiterEnvelope = Held < LimiterEnvelope ? Held : LimiterEnvelope + (Held - LimiterEnvelope) * LimiterRelease;

			const uint32 Oldest = (Now - Lookahead) & Mask;
			LimiterSum += (double)LimiterEnvelope - (double)LimiterSmoothed[Oldest];
			LimiterSmoothed[At] = LimiterEnvelope;
			const float Gain = (float)(LimiterSum * InvLookahead);

			const float* Delayed = LimiterDelay + Oldest * MaxChannels;
			for (uint32 c = 0; c < NumChannels; ++c)
			{
				Out[(size_t)Frame * NumChannels + c] = Math::Clamp(Delayed[c] * Gain, -1.0f, 1.0f);
			}
		}
	}

	void FAudioMixer::RenderBlock(float* RESTRICT Out, uint32 Frames)
	{
		LUMINA_PROFILE_SECTION("Audio::MixBlock");

		const size_t BlockSamples = (size_t)Frames * NumChannels;
		const size_t StrideSamples = (size_t)BlockFrames * NumChannels;

		for (uint32 i = 0; i < NumAudioBuses; ++i)
		{
			Memory::Memzero(BusAccum.GetData() + (size_t)i * StrideSamples, BlockSamples * sizeof(float));
			Memory::Memzero(SendAccum.GetData() + (size_t)i * BlockFrames, (size_t)Frames * sizeof(float));
		}

		SnapshotListeners();
		const EAudioOutputMode Mode = OutputMode.load(Atomic::MemoryOrderRelaxed);
		const EAudioResamplerQuality Quality = ResamplerQuality.load(Atomic::MemoryOrderRelaxed);

		uint32 Active = 0;
		uint32 Candidates = 0;
		{
			LUMINA_PROFILE_SECTION("Audio::PrepareVoices");
			for (uint32 Slot = 0; Slot < MaxVoices; ++Slot)
			{
				FVoice& Voice = Voices[Slot];
				if (!Voice.bActive)
				{
					continue;
				}

				++Active;
				if (Voice.bPaused)
				{
					continue;
				}

				if (Voice.StartDelayFrames > 0)
				{
					Voice.StartDelayFrames -= Math::Min(Voice.StartDelayFrames, (uint64)Frames);
					continue;
				}

				if (!PrepareVoice(Voice, Frames, Mode))
				{
					DeactivateVoice(Voice, Slot);
					--Active;
					continue;
				}

				SlotWorth[Slot].store(Voice.bGenerated || Voice.Source->IsLooping() ? kIrreplaceable : Voice.Block.Audibility, Atomic::MemoryOrderRelaxed);
				OrderSlots[Candidates++] = Slot;
			}
		}

		// Only the loudest voices up to the budget render; ranking happens every block so a voice comes back the moment it matters.
		const uint32 Budget = MaxAudibleVoices.load(Atomic::MemoryOrderRelaxed);
		if (Candidates > Budget)
		{
			Algo::NthElement(OrderSlots, OrderSlots + Budget, OrderSlots + Candidates, [this](uint32 A, uint32 B)
			{
				return Voices[A].Block.Score > Voices[B].Block.Score;
			});
		}

		uint32 Audible = 0;
		{
			LUMINA_PROFILE_SECTION("Audio::RenderVoices");
			for (uint32 i = 0; i < Candidates; ++i)
			{
				const uint32 Slot = OrderSlots[i];
				FVoice& Voice = Voices[Slot];

				const float Threshold = Voice.bAudible ? kVirtualGain : kRealGain;
				const bool bWanted = i < Budget && Voice.Block.Audibility >= Threshold;

				if (bWanted)
				{
					RenderVoice(Voice, Frames, false, Mode, Quality);
					Voice.bAudible = true;
					++Audible;
				}
				else if (Voice.bAudible)
				{
					// One last block ramping to silence, so dropping out of the budget never clicks.
					RenderVoice(Voice, Frames, true, Mode, Quality);
					EnterVirtual(Voice);
					Voice.bAudible = false;
					++Audible;
				}
				else
				{
					SkipVoice(Voice, Frames);
				}

				const bool bFadedOut = Voice.bStopAfterFade && Voice.FadeGain <= 0.0f;
				const bool bEnded = Voice.bGenerated ? Voice.Source->IsAtEnd() : (Voice.bSourceDrained && Voice.ReadPos >= Voice.EndPos);

				if (bFadedOut || bEnded)
				{
					DeactivateVoice(Voice, Slot);
					--Active;
				}
				else
				{
					PublishSlot(Slot, EAudioVoiceState::Playing, Voice.Source->GetCursor());
				}
			}
		}

		ActiveVoices.store(Active, Atomic::MemoryOrderRelaxed);
		AudibleVoices.store(Audible, Atomic::MemoryOrderRelaxed);

		Memory::Memzero(MasterAccum.GetData(), BlockSamples * sizeof(float));
		Memory::Memzero(ReverbInput.GetData(), (size_t)Frames * sizeof(float));

		const float DuckStart = DuckGain;
		const float DuckDecibels = DuckingDecibels.load(Atomic::MemoryOrderRelaxed);
		if (DuckDecibels < 0.0f)
		{
			const float* Speech = BusAccum.GetData() + (size_t)(uint32)EAudioBus::Voice * StrideSamples;
			float Energy = 0.0f;
			for (size_t s = 0; s < BlockSamples; ++s)
			{
				Energy += Speech[s] * Speech[s];
			}

			const uint32 VoiceBus = (uint32)EAudioBus::Voice;
			const float VoiceGain = BusMuted[VoiceBus].load(Atomic::MemoryOrderRelaxed) ? 0.0f : BusVolumes[VoiceBus].load(Atomic::MemoryOrderRelaxed);
			const float Level = AudioDsp::GainToDecibels(Math::Sqrt(Energy / (float)BlockSamples) * VoiceGain);
			const float Seconds = Level > DuckEnvelope ? kDuckAttackSeconds : kDuckReleaseSeconds;
			DuckEnvelope += (Level - DuckEnvelope) * AudioDsp::BlockSmoothing(Frames, (float)SampleRate, Seconds);

			const float Amount = Math::Clamp((DuckEnvelope - kDuckFloorDecibels) / kDuckRangeDecibels, 0.0f, 1.0f);
			DuckGain = AudioDsp::DecibelsToGain(DuckDecibels * Amount);
		}
		else
		{
			DuckEnvelope = kSilenceDecibels;
			DuckGain = 1.0f;
		}

		bool bAnyReverb = false;
		{
			LUMINA_PROFILE_SECTION("Audio::Buses");
			for (uint32 i = 0; i < NumAudioBuses; ++i)
			{
				const float* Source = BusAccum.GetData() + (size_t)i * StrideSamples;

				// Master is summed raw here; its own volume lands on the final mix once, in the limiter.
				const float Gain = (i == (uint32)EAudioBus::Master)
					? 1.0f
					: (BusMuted[i].load(Atomic::MemoryOrderRelaxed) ? 0.0f : BusVolumes[i].load(Atomic::MemoryOrderRelaxed));

				const bool bDucked = i == (uint32)EAudioBus::Music || i == (uint32)EAudioBus::Ambient;
				const float Start = Gain * (bDucked ? DuckStart : 1.0f);
				const float End = Gain * (bDucked ? DuckGain : 1.0f);
				if (Start <= 0.0f && End <= 0.0f)
				{
					continue;
				}

				AccumulateRamped(MasterAccum.GetData(), Source, Start, End, Frames, NumChannels);

				const float Send = BusReverbSends[i].load(Atomic::MemoryOrderRelaxed);
				if (Send > 0.0f)
				{
					bAnyReverb = true;
					AccumulateRamped(ReverbInput.GetData(), SendAccum.GetData() + (size_t)i * BlockFrames, Start * Send, End * Send, Frames, 1);
				}
			}
		}

		if (bAnyReverb && Reverb.IsInitialized())
		{
			LUMINA_PROFILE_SECTION("Audio::Reverb");
			const FMixerListener& Ears = BlockListenerCount > 0 ? BlockListeners[0] : DefaultListener;
			Reverb.ProcessMono(ReverbInput.GetData(), ReverbOutput.GetData(), Frames, Ears.Right, Ears.Up, Ears.Forward);
			AccumulateScaled(MasterAccum.GetData(), ReverbOutput.GetData(), 1.0f, BlockSamples);
		}

		{
			LUMINA_PROFILE_SECTION("Audio::Master");
			ApplyMaster(Out, Frames);
		}
	}

	void FAudioMixer::RenderAudio(float* Out, uint32 FrameCount)
	{
		if (Out == nullptr || FrameCount == 0)
		{
			return;
		}

		if (!IsInitialized())
		{
			Memory::Memzero(Out, (size_t)FrameCount * NumChannels * sizeof(float));
			return;
		}

		LUMINA_PROFILE_SECTION("Audio::Render");

		const uint32 SavedControl = _mm_getcsr();
		_mm_setcsr(SavedControl | kDenormalsOff);

		DrainStarts();
		DrainCommands();

		uint32 Rendered = 0;
		while (Rendered < FrameCount)
		{
			const uint32 Frames = Math::Min(BlockFrames, FrameCount - Rendered);
			RenderBlock(Out + (size_t)Rendered * NumChannels, Frames);
			Rendered += Frames;
		}

		_mm_setcsr(SavedControl);
		RenderCount.fetch_add(1, Atomic::MemoryOrderRelease);
	}
}
