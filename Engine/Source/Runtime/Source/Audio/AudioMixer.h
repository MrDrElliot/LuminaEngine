#pragma once

#include "AudioCommand.h"
#include "AudioDevice.h"
#include "AudioResampler.h"
#include "AudioReverb.h"
#include "AudioSpatializer.h"
#include "AudioTypes.h"
#include "Containers/BoundedQueue.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Threading/Atomic.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
	class IAudioSource;

	// Everything the pump hands the mixer to start one voice. The source stays owned by the caller.
	struct FMixerVoiceDesc
	{
		uint32           Slot = 0;
		uint32           Generation = 0;
		IAudioSource*    Source = nullptr;
		bool             bGenerated = false;
		SAudioPlayParams Params;
		uint64           Owner = 0;
	};

	// One listener's pose, published by the pump and sampled by the mixer once per block.
	struct FMixerListener
	{
		FVector3 Position = FVector3(0.0f);
		FVector3 Forward  = FVector3(0.0f, 0.0f, 1.0f);
		FVector3 Up       = FVector3(0.0f, 1.0f, 0.0f);
		FVector3 Right    = FVector3(1.0f, 0.0f, 0.0f);
		FVector3 Velocity = FVector3(0.0f);
		bool     bEnabled = false;
	};

	// Block mixer rendering on the device thread; the pump reaches it only through queues and atomics.
	class RUNTIME_API FAudioMixer final : public IAudioRenderCallback
	{
	public:

		static constexpr uint32 MaxVoices    = 256;
		static constexpr uint32 MaxChannels  = 8;
		static constexpr uint32 MaxListeners = 4;

		// Matches kAudioGraphBlockFrames, so a graph voice never has to re-chunk what it renders.
		static constexpr uint32 BlockFrames = 256;

		// Bounds the resampler scratch, so a wild pitch cannot ask for an unbounded source read.
		static constexpr float MinRatio = 0.0625f;
		static constexpr float MaxRatio = 8.0f;

		FAudioMixer();
		~FAudioMixer() override;

		FAudioMixer(const FAudioMixer&) = delete;
		FAudioMixer& operator=(const FAudioMixer&) = delete;
		FAudioMixer(FAudioMixer&&) = delete;
		FAudioMixer& operator=(FAudioMixer&&) = delete;

		bool Initialize(uint32 InSampleRate, uint32 InChannels);
		void Shutdown();

		bool IsInitialized() const { return bInitialized.load(Atomic::MemoryOrderAcquire); }

		uint32 GetSampleRate() const { return SampleRate; }
		uint32 GetChannelCount() const { return NumChannels; }

		void RenderAudio(float* Out, uint32 FrameCount) override;

		//~ Pump side. Every call here is lock free and allocation free.
		bool StartVoice(const FMixerVoiceDesc& Desc);
		bool PostCommand(const FAudioCommand& Cmd);

		// Free means the mixer has let go of the slot's source and the pump may release it.
		EAudioVoiceState GetSlotState(uint32 Slot) const;
		uint64 GetSlotFrame(uint32 Slot) const;

		// The voice the device thread has actually started in this slot, zero before any.
		uint32 GetSlotGeneration(uint32 Slot) const;

		// What a voice is worth to the listener, how loud it would come out, or kIrreplaceable for one nothing would start again if it were cut.
		static constexpr float kIrreplaceable = 3.402823466e+38f;
		float GetSlotWorth(uint32 Slot) const;

		// True while the device thread may still read the source of this exact voice.
		bool IsVoiceLive(uint32 Slot, uint32 Generation) const;

		uint32 GetActiveVoiceCount() const { return ActiveVoices.load(Atomic::MemoryOrderRelaxed); }

		// Bumped once per device callback, so the pump can tell when an unhooked source is safe to free.
		uint64 GetRenderCount() const { return RenderCount.load(Atomic::MemoryOrderAcquire); }

		void SetBusVolume(EAudioBus Bus, float Volume);
		float GetBusVolume(EAudioBus Bus) const;
		void SetBusMuted(EAudioBus Bus, bool bMuted);
		bool IsBusMuted(EAudioBus Bus) const;
		void SetBusPitch(EAudioBus Bus, float Pitch);

		void SetAudibleOwner(uint64 Owner) { AudibleOwner.store(Owner, Atomic::MemoryOrderRelaxed); }
		bool IsOwnerAudible(uint64 Owner) const
		{
			const uint64 Audible = AudibleOwner.load(Atomic::MemoryOrderRelaxed);
			return Owner == 0 || Audible == 0 || Owner == Audible;
		}
		void SetBusLowPass(EAudioBus Bus, float CutoffHz);
		void SetBusReverbSend(EAudioBus Bus, float Send);
		float GetBusReverbSend(EAudioBus Bus) const;

		void SetReverbParams(const FAudioReverbParams& Params);
		FAudioReverbParams GetReverbParams() const;

		void SetDopplerScale(float Scale);
		float GetDopplerScale() const { return DopplerScale.load(Atomic::MemoryOrderRelaxed); }

		void SetListener(uint32 Index, FVector3 Position, FQuat Rotation, FVector3 Velocity);
		void SetListenerEnabled(uint32 Index, bool bEnabled);
		uint32 GetListenerCount() const { return MaxListeners; }

		void SetVolumeSmoothing(float Milliseconds);

		// Voices past this many, ranked by how loud they are at the listener, keep time silently instead of rendering.
		void SetMaxAudibleVoices(uint32 MaxCount);
		uint32 GetAudibleVoiceCount() const { return AudibleVoices.load(Atomic::MemoryOrderRelaxed); }

		void SetOutputMode(EAudioOutputMode Mode) { OutputMode.store(Mode, Atomic::MemoryOrderRelaxed); }
		EAudioOutputMode GetOutputMode() const { return OutputMode.load(Atomic::MemoryOrderRelaxed); }

		void SetResamplerQuality(EAudioResamplerQuality Quality) { ResamplerQuality.store(Quality, Atomic::MemoryOrderRelaxed); }
		EAudioResamplerQuality GetResamplerQuality() const { return ResamplerQuality.load(Atomic::MemoryOrderRelaxed); }

		// Decibels the Music and Ambient buses dip by while the Voice bus is speaking; zero turns ducking off.
		void SetDialogueDucking(float Decibels) { DuckingDecibels.store(Math::Min(Decibels, 0.0f), Atomic::MemoryOrderRelaxed); }

		bool GetListener(uint32 Index, FMixerListener& Out) const;

		// Frames the master limiter holds back so it can see each peak coming.
		uint32 GetLatencyFrames() const { return LimiterLookahead; }

	private:

		static constexpr uint32 CarryFrames = FAudioResampler::HistoryFrames + FAudioResampler::LookaheadFrames + 4;
		static constexpr uint32 MaxEmitters = 2;
		// One block at MaxRatio plus the sinc window's lookahead.
		static constexpr uint32 SourceReadFrames = (uint32)(BlockFrames * MaxRatio) + FAudioResampler::Taps + 8;
		static constexpr uint32 PlanarFrames = CarryFrames + SourceReadFrames;

		// What one block of a voice needs, worked out before deciding whether it renders or goes virtual.
		struct FVoiceBlock
		{
			FMixerListener Listener;
			float    Ratio = 1.0f;
			uint32   Bucket = 0;
			float    DryGain = 0.0f;
			float    SendGain = 0.0f;
			float    LowCut = 0.0f;
			float    HighCut = 0.0f;
			FVector3 LocalDirection = FVector3(0.0f, 0.0f, 1.0f);
			float    Spread = 0.0f;
			float    Distance = 0.0f;
			float    Audibility = 0.0f;
			float    Score = 0.0f;
		};

		// Mixer-owned voice state. Touched only on the device thread once the voice is live.
		struct FVoice
		{
			IAudioSource* Source = nullptr;
			uint32 Generation = 0;
			bool bActive = false;
			bool bPaused = false;
			bool bSpatialized = false;
			bool bGenerated = false;
			EAudioBus Bus = EAudioBus::SFX;
			uint64    Owner = 0;
			uint8     Priority = 128;

			float BaseVolume = 1.0f;
			// FadeTo ramps BaseVolume here, leaving FadeGain to the start and stop envelopes.
			float VolumeTarget = 1.0f;
			float VolumeRamp = 0.0f;
			float Pitch = 1.0f;

			FVector3 Position  = FVector3(0.0f);
			FVector3 Velocity  = FVector3(0.0f);
			FVector3 Direction = FVector3(0.0f, 0.0f, 1.0f);
			SAudioAttenuation Attenuation;
			FAudioPropagation Propagation;

			// Source frames kept planar across blocks, so the sinc window always has its history and lookahead.
			float  Carry[MaxChannels][CarryFrames] = {};
			uint32 CarryCount = 0;
			double ReadPos = 0.0;
			double EndPos = 0.0;
			bool   bPrimed = false;
			bool   bSourceDrained = false;

			float LowPassCutoff = 0.0f;
			float HighPassCutoff = 0.0f;
			float CurrentLowCut = 0.0f;
			float CurrentHighCut = 0.0f;
			AudioDsp::FStateVariableFilter LowPass[MaxChannels];
			AudioDsp::FStateVariableFilter HighPass[MaxChannels];

			// Source channel to output channel; a binaural voice keeps one gain per emitter in column zero.
			float CurrentGain[MaxChannels][MaxChannels] = {};
			float CurrentSend = 0.0f;
			bool  bGainPrimed = false;
			bool  bBinauralLast = false;
			bool  bAudible = false;
			float LastDryGain = 0.0f;
			FBinauralEmitter Binaural[MaxEmitters];

			float FadeGain = 1.0f;
			float FadeTarget = 1.0f;
			float FadeStep = 0.0f;
			bool  bStopAfterFade = false;

			uint64 StartDelayFrames = 0;
			uint64 PlayedFrames = 0;

			FVoiceBlock Block;
		};

		void RenderBlock(float* RESTRICT Out, uint32 Frames);
		void DrainStarts();
		void DrainCommands();
		void ApplyCommand(const FAudioCommand& Cmd);
		void ResetResampler(FVoice& Voice);

		// Works out the block's gains, filters and pitch; returns false once the voice can never sound again.
		bool PrepareVoice(FVoice& Voice, uint32 Frames, EAudioOutputMode Mode);
		void RenderVoice(FVoice& Voice, uint32 Frames, bool bFadeOut, EAudioOutputMode Mode, EAudioResamplerQuality Quality);
		void SkipVoice(FVoice& Voice, uint32 Frames);
		void EnterVirtual(FVoice& Voice);
		void AdvanceCarry(FVoice& Voice, const float* Planar, uint32 Filled, uint32 Channels, uint32 Frames);
		uint32 EmitterDirections(const FVoice& Voice, FVector3* OutDirections) const;
		uint32 ResampleVoice(FVoice& Voice, uint32 Frames, EAudioResamplerQuality Quality);
		void FilterVoice(FVoice& Voice, uint32 Frames);
		void MixSpeakers(FVoice& Voice, uint32 Frames, float BlockAlpha, bool bFadeOut);
		void MixBinaural(FVoice& Voice, uint32 Frames, float BlockAlpha, bool bFadeOut);
		void MixSend(FVoice& Voice, uint32 Frames, float BlockAlpha, bool bFadeOut);
		void ComputeSpeakerMatrix(const FVoice& Voice, float (*OutMatrix)[MaxChannels]) const;
		float ComputeVoicePitch(const FVoice& Voice, const FMixerListener& Listener, const FVector3& ToVoice) const;
		void ApplyMaster(float* RESTRICT Out, uint32 Frames);
		void ResetLimiter();
		void StopVoice(FVoice& Voice, uint32 Slot, const FAudioCommand& Cmd);
		void DeactivateVoice(FVoice& Voice, uint32 Slot);
		void PublishSlot(uint32 Slot, EAudioVoiceState State, uint64 Frame);
		void ReadListener(uint32 Index, FMixerListener& Out) const;
		void SnapshotListeners();
		const FMixerListener& NearestListener(const FVector3& Position) const;

		uint32 SampleRate  = 48000;
		uint32 NumChannels = 2;

		// Each voice holds its binaural delay rings, so the pool lives on the heap rather than inside the mixer.
		TVector<FVoice> Voices;
		FSpeakerLayout Layout;
		FAudioResampler Resampler;

		FMixerListener BlockListeners[MaxListeners];
		uint32 BlockListenerCount = 0;
		FMixerListener DefaultListener;

		// A stereo-linked lookahead limiter on the master, so a pile of explosions ducks the mix instead of clipping it.
		static constexpr float LimiterCeiling = 0.89f;
		static constexpr float LimiterReleaseSeconds = 0.12f;
		static constexpr float LimiterLookaheadSeconds = 0.002f;
		static constexpr uint32 LimiterRingSize = 512;
		float  LimiterRelease = 0.0f;
		float  LimiterEnvelope = 1.0f;
		uint32 LimiterLookahead = 1;
		double LimiterSum = 0.0;
		float  LimiterDelay[LimiterRingSize * MaxChannels] = {};
		float  LimiterRequired[LimiterRingSize] = {};
		float  LimiterSmoothed[LimiterRingSize] = {};
		uint32 LimiterMinQueue[LimiterRingSize] = {};
		uint32 LimiterMinHead = 0;
		uint32 LimiterMinTail = 0;
		uint64 LimiterFrame = 0;

		float DuckEnvelope = 0.0f;
		float DuckGain = 1.0f;

		TVector<float> BusAccum;
		TVector<float> SendAccum;
		TVector<float> MasterAccum;
		TVector<float> ReverbInput;
		TVector<float> ReverbOutput;
		TVector<float> SourcePlanar;
		TVector<float> VoicePlanar;
		TVector<float> EmitterPlanar;
		TVector<float> SourceScratch;
		uint32 OrderSlots[MaxVoices] = {};

		FAudioReverb Reverb;

		TBoundedMPSCQueue<FMixerVoiceDesc> StartQueue;
		TBoundedMPSCQueue<FAudioCommand>   CommandQueue;

		TAtomic<uint8>  SlotState[MaxVoices];
		TAtomic<uint64> SlotFrame[MaxVoices];
		TAtomic<float>  SlotWorth[MaxVoices];

		// Stored after SlotState, so a reader that loads it first is guaranteed that voice's state or a later one.
		TAtomic<uint32> SlotGeneration[MaxVoices];

		TAtomic<float> BusVolumes[NumAudioBuses];
		TAtomic<bool>  BusMuted[NumAudioBuses];
		TAtomic<uint64> AudibleOwner{0};
		TAtomic<float> BusPitches[NumAudioBuses];
		TAtomic<float> BusLowPasses[NumAudioBuses];
		TAtomic<float> BusReverbSends[NumAudioBuses];

		// Seqlock per listener; odd means a write is in flight, so the reader retries.
		FMixerListener  Listeners[MaxListeners];
		TAtomic<uint32> ListenerVersion[MaxListeners];

		TAtomic<uint64> RenderCount{0};
		TAtomic<uint32> ActiveVoices{0};
		TAtomic<uint32> MaxAudibleVoices{64};
		TAtomic<uint32> AudibleVoices{0};
		TAtomic<EAudioOutputMode> OutputMode{EAudioOutputMode::Speakers};
		TAtomic<EAudioResamplerQuality> ResamplerQuality{EAudioResamplerQuality::Sinc};
		TAtomic<float> DuckingDecibels{0.0f};
		TAtomic<float>  DopplerScale{1.0f};
		TAtomic<uint32> GainRampFrames{0};
		TAtomic<bool>   bInitialized{false};

		FAudioReverbParams PendingReverbParams;
	};
}
