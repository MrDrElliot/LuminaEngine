#pragma once

#include "AudioSpatializer.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
	// One early reflection, arriving Delay seconds after the dry sound from the surface in Direction.
	struct FAudioReflectionTap
	{
		float    Delay = 0.0f;
		float    Gain = 0.0f;
		FVector3 Direction = FVector3(0.0f, 0.0f, 1.0f);
	};

	struct FAudioReverbParams
	{
		static constexpr uint32 MaxTaps = 12;

		// Seconds for the mid band of the tail to fall 60 dB.
		float DecayTime = 1.2f;
		float HFDecayRatio = 0.6f;
		float LFDecayRatio = 1.1f;
		// Seconds between the dry sound and the start of the tail.
		float PreDelay = 0.015f;
		float Diffusion = 0.8f;
		// Scales the network's delay lines, so a larger room thins its echo density.
		float Size = 1.0f;
		float Width = 1.0f;
		float WetLevel = 0.35f;
		float EarlyLevel = 0.0f;
		uint32 NumTaps = 0;
		// World space directions, panned against the listener as it turns.
		FAudioReflectionTap Taps[MaxTaps];
	};

	// Sixteen line feedback delay network with three band decay, plus spatialized early reflections.
	class RUNTIME_API FAudioReverb
	{
	public:
		static constexpr uint32 MaxChannels = FSpeakerLayout::MaxChannels;
		static constexpr uint32 NumLines = 16;
		static constexpr uint32 NumDiffusers = 4;

		FAudioReverb() = default;
		FAudioReverb(const FAudioReverb&) = delete;
		FAudioReverb& operator=(const FAudioReverb&) = delete;
		FAudioReverb(FAudioReverb&&) = delete;
		FAudioReverb& operator=(FAudioReverb&&) = delete;

		// Sizes every delay line for the device rate. Allocates, so keep it off the audio thread.
		bool Initialize(uint32 Channels, uint32 SampleRate);
		void Shutdown();
		bool IsInitialized() const { return bInitialized; }
		uint32 GetChannelCount() const { return Layout.NumChannels; }

		// Safe from any thread; the processing side glides to the new values.
		void SetParams(const FAudioReverbParams& InParams);
		FAudioReverbParams GetParams() const;

		// Writes the wet signal for a mono send, with the early reflections panned in listener space.
		void ProcessMono(const float* In, float* Out, uint32 FrameCount, const FVector3& Right, const FVector3& Up, const FVector3& Forward);

		// Downmixes an interleaved input of GetChannelCount channels and writes the wet signal only.
		void Process(const float* In, float* Out, uint32 FrameCount);

		// Energy of the tail one unit impulse leaves at a wet level of 1, so a caller can set a level from a physical target.
		static float TailEnergy(float DecayTime, float Size);

	private:
		struct FDelayLine
		{
			TVector<float> Ring;
			uint32 Mask = 0;
			uint32 Write = 0;
			float  BaseLength = 0.0f;
			float  LowState = 0.0f;
			float  MidState = 0.0f;
			float  LfoCos = 1.0f;
			float  LfoSin = 0.0f;
			float  LfoRotateCos = 1.0f;
			float  LfoRotateSin = 0.0f;
			float  GainLow = 0.0f;
			float  GainMid = 0.0f;
			float  GainHigh = 0.0f;
			float  InputSign = 1.0f;
		};

		struct FAllpass
		{
			TVector<float> Ring;
			uint32 Mask = 0;
			uint32 Write = 0;
			uint32 Length = 1;
		};

		struct FTapState
		{
			float Delay = 0.0f;
			float Gain = 0.0f;
			float Pan[MaxChannels] = {};
		};

		bool ReadTargets(FAudioReverbParams& Out) const;
		void UpdateBlockState(uint32 FrameCount, const FVector3& Right, const FVector3& Up, const FVector3& Forward);

		FSpeakerLayout Layout;
		float SampleRate = 48000.0f;
		bool  bInitialized = false;

		TVector<float> PreRing;
		uint32 PreMask = 0;
		uint32 PreWrite = 0;

		FAllpass   Diffusers[NumDiffusers];
		FDelayLine Lines[NumLines];
		float OutputSigns[MaxChannels][NumLines] = {};

		FAudioReverbParams Target;
		float CurrentSize = 1.0f;
		float CurrentDecay = 1.2f;
		float CurrentHFRatio = 0.6f;
		float CurrentLFRatio = 1.1f;
		float CurrentPreDelay = 0.015f;
		float CurrentDiffusion = 0.8f;
		float CurrentWet = 0.0f;
		float CurrentEarly = 0.0f;
		float CurrentWidth = 1.0f;
		float LowCoefficient = 0.0f;
		float HighCoefficient = 0.0f;
		float ModulationDepth = 0.0f;
		bool  bStatePrimed = false;
		FTapState Taps[FAudioReverbParams::MaxTaps];

		float MonoScratch[512] = {};

		FAudioReverbParams Published;
		TAtomic<uint32> PublishedVersion{0};
		mutable FMutex WriteLock;
	};
}
