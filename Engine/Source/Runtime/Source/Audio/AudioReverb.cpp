#include "RuntimePCH.h"
#include "AudioReverb.h"

#include "AudioDsp.h"
#include "Core/Math/Math.h"
#include "Memory/Memory.h"

namespace Lumina
{
	namespace
	{
		// Line lengths at Size 1, spread so no two share a common period and the modes stay dense.
		constexpr float kLineMilliseconds[FAudioReverb::NumLines] =
		{
			19.1f, 21.3f, 23.7f, 26.2f, 28.9f, 31.6f, 34.7f, 37.9f,
			41.2f, 44.8f, 48.5f, 52.6f, 56.9f, 61.4f, 66.1f, 71.3f,
		};

		constexpr float kLineInputSigns[FAudioReverb::NumLines] =
		{
			1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f, -1.0f, -1.0f,
			1.0f, 1.0f, -1.0f, -1.0f, -1.0f, 1.0f, 1.0f, -1.0f,
		};

		// Dattorro's input diffuser lengths, authored at 29761 Hz.
		constexpr float kDiffuserSamples[FAudioReverb::NumDiffusers] = { 142.0f, 107.0f, 379.0f, 277.0f };
		constexpr float kDiffuserGain[FAudioReverb::NumDiffusers] = { 0.75f, 0.75f, 0.625f, 0.625f };
		constexpr float kDiffuserRate = 29761.0f;

		constexpr float kLowCrossoverHz = 250.0f;
		constexpr float kHighCrossoverHz = 4000.0f;
		constexpr float kModulationMs = 0.12f;
		constexpr float kMinDecay = 0.05f;
		constexpr float kMaxDecay = 30.0f;
		constexpr float kMinSize = 0.25f;
		constexpr float kMaxSize = 2.5f;
		constexpr float kLineRingSeconds = 0.36f;
		constexpr float kPreRingSeconds = 0.7f;

		// 60 dB of decay is ln(1000).
		constexpr float kLn1000 = 6.90775528f;

		uint32 NextPowerOfTwo(uint32 Value)
		{
			uint32 Result = 1;
			while (Result < Value)
			{
				Result <<= 1;
			}
			return Result;
		}

		FORCEINLINE float ReadFractional(const float* Ring, uint32 Mask, uint32 Write, float Delay)
		{
			const float Whole = Math::Floor(Delay);
			const uint32 Index = (Write - (uint32)Whole) & Mask;
			const float Fraction = Delay - Whole;
			const float Newer = Ring[Index];
			const float Older = Ring[(Index - 1) & Mask];
			return Newer + (Older - Newer) * Fraction;
		}

		FORCEINLINE float BlockSmoothing(uint32 Frames, float SampleRate, float Seconds)
		{
			return 1.0f - Math::Exp(-(float)Frames / (Seconds * SampleRate));
		}

		float SanitizeDecay(float Seconds)
		{
			return Math::Clamp(Seconds, kMinDecay, kMaxDecay);
		}

		// The tail's energy grows with its length, so the wet level is eased back on long decays to keep halls from swamping the mix.
		float LoudnessTrim(float Decay)
		{
			return Math::Pow(1.0f / Math::Max(Decay, 0.25f), 0.25f);
		}

		// The line filters and diffusers take more from a long tail than a lossless network would, which this exponent was fit to.
		constexpr float kTailEnergyScale = 0.355f;
		constexpr float kTailEnergyExponent = 0.86f;
		constexpr float kLineInputGain = 0.25f;
		constexpr float kLineOutputGain = 0.25f;

		void Allocate(TVector<float>& Ring, uint32& Mask, uint32 Samples)
		{
			const uint32 Size = NextPowerOfTwo(Math::Max(Samples, 4u));
			Ring.Init(0.0f, Size);
			Mask = Size - 1;
		}
	}

	bool FAudioReverb::Initialize(uint32 Channels, uint32 InSampleRate)
	{
		if (Channels == 0 || InSampleRate == 0)
		{
			return false;
		}

		Layout = FSpeakerLayout::ForChannelCount(Channels);
		SampleRate = (float)InSampleRate;

		Allocate(PreRing, PreMask, (uint32)(kPreRingSeconds * SampleRate));
		PreWrite = 0;

		for (uint32 i = 0; i < NumDiffusers; ++i)
		{
			FAllpass& Diffuser = Diffusers[i];
			Diffuser.Length = Math::Max((uint32)(kDiffuserSamples[i] * SampleRate / kDiffuserRate), 1u);
			Allocate(Diffuser.Ring, Diffuser.Mask, Diffuser.Length + 1);
			Diffuser.Write = 0;
		}

		const float TwoPi = Math::TwoPi<float>();
		for (uint32 i = 0; i < NumLines; ++i)
		{
			FDelayLine& Line = Lines[i];
			Allocate(Line.Ring, Line.Mask, (uint32)(kLineRingSeconds * SampleRate));
			Line.Write = 0;
			Line.BaseLength = kLineMilliseconds[i] * 0.001f * SampleRate;
			Line.LowState = 0.0f;
			Line.MidState = 0.0f;
			Line.InputSign = kLineInputSigns[i] * kLineInputGain;

			// Slow and unrelated rates, so the modulation breaks up ringing modes without sounding like chorus.
			const float Rate = 0.13f + 0.051f * (float)i;
			const float Step = TwoPi * Rate / SampleRate;
			Line.LfoCos = Math::Cos(TwoPi * (float)i / (float)NumLines);
			Line.LfoSin = Math::Sin(TwoPi * (float)i / (float)NumLines);
			Line.LfoRotateCos = Math::Cos(Step);
			Line.LfoRotateSin = Math::Sin(Step);
		}

		// Rows of a Sylvester Hadamard matrix are orthogonal, so each channel hears an uncorrelated mix of the same tail.
		for (uint32 Channel = 0; Channel < MaxChannels; ++Channel)
		{
			const uint32 RowIndex = (Channel % (NumLines - 1)) + 1;
			for (uint32 Line = 0; Line < NumLines; ++Line)
			{
				uint32 Bits = RowIndex & Line;
				uint32 Parity = 0;
				while (Bits != 0)
				{
					Parity ^= Bits & 1u;
					Bits >>= 1;
				}
				OutputSigns[Channel][Line] = Parity != 0 ? -kLineOutputGain : kLineOutputGain;
			}
		}

		LowCoefficient = 1.0f - Math::Exp(-TwoPi * kLowCrossoverHz / SampleRate);
		HighCoefficient = 1.0f - Math::Exp(-TwoPi * kHighCrossoverHz / SampleRate);
		ModulationDepth = kModulationMs * 0.001f * SampleRate;

		for (FTapState& Tap : Taps)
		{
			Tap = FTapState();
		}

		bStatePrimed = false;
		ReadTargets(Target);
		bInitialized = true;
		return true;
	}

	void FAudioReverb::Shutdown()
	{
		if (!bInitialized)
		{
			return;
		}

		bInitialized = false;
		PreRing.Reset();
		for (FAllpass& Diffuser : Diffusers)
		{
			Diffuser.Ring.Reset();
		}
		for (FDelayLine& Line : Lines)
		{
			Line.Ring.Reset();
		}
	}

	float FAudioReverb::TailEnergy(float DecayTime, float Size)
	{
		const float Decay = SanitizeDecay(DecayTime);
		const float Scale = Math::Clamp(Size, kMinSize, kMaxSize);

		// Each line recirculates a geometric series of its loop gain, read out through its output tap.
		float Lossless = 0.0f;
		for (uint32 i = 0; i < NumLines; ++i)
		{
			const float LoopGainSquared = Math::Exp(-2.0f * kLn1000 * kLineMilliseconds[i] * 0.001f * Scale / Decay);
			Lossless += LoopGainSquared / Math::Max(1.0f - LoopGainSquared, 1e-6f);
		}
		Lossless *= kLineInputGain * kLineInputGain * kLineOutputGain * kLineOutputGain;

		const float Trim = LoudnessTrim(Decay);
		return kTailEnergyScale * Math::Pow(Lossless, kTailEnergyExponent) * Trim * Trim;
	}

	void FAudioReverb::SetParams(const FAudioReverbParams& InParams)
	{
		FScopeLock Lock(WriteLock);

		const uint32 Version = PublishedVersion.load(Atomic::MemoryOrderRelaxed);
		PublishedVersion.store(Version + 1, Atomic::MemoryOrderRelease);
		std::atomic_thread_fence(Atomic::MemoryOrderRelease);

		Published = InParams;
		Published.NumTaps = Math::Min(InParams.NumTaps, FAudioReverbParams::MaxTaps);

		PublishedVersion.store(Version + 2, Atomic::MemoryOrderRelease);
	}

	FAudioReverbParams FAudioReverb::GetParams() const
	{
		FScopeLock Lock(WriteLock);
		return Published;
	}

	bool FAudioReverb::ReadTargets(FAudioReverbParams& Out) const
	{
		// Retries a torn read rather than blocking the writer, and keeps the last good targets if it never settles.
		for (uint32 Attempt = 0; Attempt < 4; ++Attempt)
		{
			const uint32 Before = PublishedVersion.load(Atomic::MemoryOrderAcquire);
			if ((Before & 1u) != 0)
			{
				continue;
			}

			FAudioReverbParams Copy = Published;
			std::atomic_thread_fence(Atomic::MemoryOrderAcquire);

			if (PublishedVersion.load(Atomic::MemoryOrderAcquire) == Before)
			{
				Out = Copy;
				return true;
			}
		}
		return false;
	}

	void FAudioReverb::UpdateBlockState(uint32 FrameCount, const FVector3& Right, const FVector3& Up, const FVector3& Forward)
	{
		ReadTargets(Target);

		const float MaxSizeForRing = ((float)Lines[0].Mask - ModulationDepth - 8.0f) / (kLineMilliseconds[NumLines - 1] * 0.001f * SampleRate);
		const float SizeTarget = Math::Clamp(Target.Size, kMinSize, Math::Min(kMaxSize, MaxSizeForRing));
		const float PreDelayTarget = Math::Clamp(Target.PreDelay, 0.0f, (float)(PreMask - 8) / SampleRate);

		// A fresh reverb starts in its room rather than gliding in from the defaults.
		const bool bSnap = !bStatePrimed;
		bStatePrimed = true;

		const float SizeK  = bSnap ? 1.0f : BlockSmoothing(FrameCount, SampleRate, 0.4f);
		const float DecayK = bSnap ? 1.0f : BlockSmoothing(FrameCount, SampleRate, 0.15f);
		const float LevelK = bSnap ? 1.0f : BlockSmoothing(FrameCount, SampleRate, 0.08f);

		CurrentSize      += (SizeTarget - CurrentSize) * SizeK;
		CurrentPreDelay  += (PreDelayTarget - CurrentPreDelay) * SizeK;
		CurrentDecay     += (SanitizeDecay(Target.DecayTime) - CurrentDecay) * DecayK;
		CurrentHFRatio   += (Math::Clamp(Target.HFDecayRatio, 0.05f, 2.0f) - CurrentHFRatio) * DecayK;
		CurrentLFRatio   += (Math::Clamp(Target.LFDecayRatio, 0.05f, 3.0f) - CurrentLFRatio) * DecayK;
		CurrentDiffusion += (Math::Clamp(Target.Diffusion, 0.0f, 1.0f) - CurrentDiffusion) * DecayK;
		CurrentWidth     += (Math::Clamp(Target.Width, 0.0f, 1.0f) - CurrentWidth) * LevelK;

		const float RTMid  = CurrentDecay;
		const float RTLow  = SanitizeDecay(CurrentDecay * CurrentLFRatio);
		const float RTHigh = SanitizeDecay(CurrentDecay * CurrentHFRatio);

		for (FDelayLine& Line : Lines)
		{
			const float Length = Line.BaseLength * CurrentSize;
			Line.GainLow  = Math::Exp(-kLn1000 * Length / (RTLow * SampleRate));
			Line.GainMid  = Math::Exp(-kLn1000 * Length / (RTMid * SampleRate));
			Line.GainHigh = Math::Exp(-kLn1000 * Length / (RTHigh * SampleRate));
		}

		CurrentWet += (Math::Max(Target.WetLevel, 0.0f) * LoudnessTrim(CurrentDecay) - CurrentWet) * LevelK;
		CurrentEarly += (Math::Max(Target.EarlyLevel, 0.0f) - CurrentEarly) * LevelK;

		const float TapK = bSnap ? 1.0f : BlockSmoothing(FrameCount, SampleRate, 0.06f);
		const float JumpSamples = 0.001f * SampleRate;
		const float MaxTapDelay = (float)(PreMask - 8);
		for (uint32 i = 0; i < FAudioReverbParams::MaxTaps; ++i)
		{
			FTapState& Tap = Taps[i];
			const bool bWanted = i < Target.NumTaps;
			const FAudioReflectionTap& Wanted = Target.Taps[i];
			const float WantedDelay = bWanted ? Math::Clamp(Wanted.Delay * SampleRate, 1.0f, MaxTapDelay) : Tap.Delay;
			float WantedGain = bWanted ? Math::Max(Wanted.Gain, 0.0f) : 0.0f;

			// A tap that jumps to a new wall fades out and back in, since gliding its delay that far would sweep its pitch.
			if (bSnap)
			{
				Tap.Delay = WantedDelay;
			}
			else if (Math::Abs(WantedDelay - Tap.Delay) > JumpSamples)
			{
				WantedGain = 0.0f;
				if (Tap.Gain < 1e-4f)
				{
					Tap.Delay = WantedDelay;
				}
			}
			else
			{
				Tap.Delay += (WantedDelay - Tap.Delay) * TapK;
			}
			Tap.Gain += (WantedGain - Tap.Gain) * TapK;

			if (bWanted)
			{
				float Gains[MaxChannels] = {};
				const FVector3 Local = AudioSpatial::ToListenerSpace(Wanted.Direction, Right, Up, Forward);
				AudioSpatial::ComputeSpeakerGains(Layout, Local, 0.2f, Gains);
				for (uint32 c = 0; c < Layout.NumChannels; ++c)
				{
					Tap.Pan[c] = Gains[c] * 0.70710678f;
				}
			}
		}
	}

	void FAudioReverb::ProcessMono(const float* In, float* Out, uint32 FrameCount, const FVector3& Right, const FVector3& Up, const FVector3& Forward)
	{
		if (!bInitialized || Out == nullptr)
		{
			return;
		}

		const uint32 Channels = Layout.NumChannels;
		Memory::Memzero(Out, (size_t)FrameCount * Channels * sizeof(float));

		UpdateBlockState(FrameCount, Right, Up, Forward);

		const float PreDelaySamples = Math::Max(CurrentPreDelay * SampleRate, 1.0f);
		float DiffuserGain[NumDiffusers];
		for (uint32 i = 0; i < NumDiffusers; ++i)
		{
			DiffuserGain[i] = kDiffuserGain[i] * CurrentDiffusion;
		}

		float LineLength[NumLines];
		for (uint32 i = 0; i < NumLines; ++i)
		{
			LineLength[i] = Lines[i].BaseLength * CurrentSize;
		}

		const float Wet = CurrentWet;
		const float Early = CurrentEarly;
		const bool bStereo = Channels == 2;
		const float WidthMain = 0.5f + 0.5f * CurrentWidth;
		const float WidthCross = 0.5f - 0.5f * CurrentWidth;
		const float LowK = LowCoefficient;
		const float HighK = HighCoefficient;

		uint32 ActiveTaps = 0;
		uint32 TapIndex[FAudioReverbParams::MaxTaps];
		for (uint32 i = 0; i < FAudioReverbParams::MaxTaps; ++i)
		{
			if (Taps[i].Gain > 1e-5f && Early > 0.0f)
			{
				TapIndex[ActiveTaps++] = i;
			}
		}

		for (uint32 Frame = 0; Frame < FrameCount; ++Frame)
		{
			const float Input = In != nullptr ? In[Frame] : 0.0f;
			PreWrite = (PreWrite + 1) & PreMask;
			PreRing[PreWrite] = Input;

			float* Frame0 = Out + (size_t)Frame * Channels;

			for (uint32 t = 0; t < ActiveTaps; ++t)
			{
				const FTapState& Tap = Taps[TapIndex[t]];
				const float Reflection = ReadFractional(PreRing.GetData(), PreMask, PreWrite, Tap.Delay) * Tap.Gain * Early;
				for (uint32 c = 0; c < Channels; ++c)
				{
					Frame0[c] += Reflection * Tap.Pan[c];
				}
			}

			float Diffused = ReadFractional(PreRing.GetData(), PreMask, PreWrite, PreDelaySamples);
			for (uint32 i = 0; i < NumDiffusers; ++i)
			{
				FAllpass& Diffuser = Diffusers[i];
				const float Delayed = Diffuser.Ring[(Diffuser.Write - Diffuser.Length) & Diffuser.Mask];
				const float Feed = Diffused + Delayed * DiffuserGain[i];
				Diffuser.Write = (Diffuser.Write + 1) & Diffuser.Mask;
				Diffuser.Ring[Diffuser.Write] = Feed;
				Diffused = Delayed - Feed * DiffuserGain[i];
			}

			float Decayed[NumLines];
			float Sum = 0.0f;
			for (uint32 i = 0; i < NumLines; ++i)
			{
				FDelayLine& Line = Lines[i];

				const float Cos = Line.LfoCos * Line.LfoRotateCos - Line.LfoSin * Line.LfoRotateSin;
				const float Sin = Line.LfoSin * Line.LfoRotateCos + Line.LfoCos * Line.LfoRotateSin;
				Line.LfoCos = Cos;
				Line.LfoSin = Sin;

				const float Read = ReadFractional(Line.Ring.GetData(), Line.Mask, Line.Write, LineLength[i] + ModulationDepth * (1.0f + Sin));

				Line.LowState += (Read - Line.LowState) * LowK;
				const float Rest = Read - Line.LowState;
				Line.MidState += (Rest - Line.MidState) * HighK;
				const float High = Rest - Line.MidState;

				const float Value = Line.GainLow * Line.LowState + Line.GainMid * Line.MidState + Line.GainHigh * High;
				Decayed[i] = Value;
				Sum += Value;
			}

			// Householder feedback mixes every line into every other at the cost of one sum.
			const float Reflect = Sum * (2.0f / (float)NumLines);
			for (uint32 i = 0; i < NumLines; ++i)
			{
				FDelayLine& Line = Lines[i];
				Line.Write = (Line.Write + 1) & Line.Mask;
				Line.Ring[Line.Write] = Decayed[i] - Reflect + Diffused * Line.InputSign;
			}

			if (bStereo)
			{
				float TailLeft = 0.0f;
				float TailRight = 0.0f;
				for (uint32 i = 0; i < NumLines; ++i)
				{
					TailLeft += OutputSigns[0][i] * Decayed[i];
					TailRight += OutputSigns[1][i] * Decayed[i];
				}
				Frame0[0] += Wet * (TailLeft * WidthMain + TailRight * WidthCross);
				Frame0[1] += Wet * (TailRight * WidthMain + TailLeft * WidthCross);
			}
			else
			{
				for (uint32 c = 0; c < Channels; ++c)
				{
					if (Layout.IsLFE(c))
					{
						continue;
					}

					float Tail = 0.0f;
					for (uint32 i = 0; i < NumLines; ++i)
					{
						Tail += OutputSigns[c][i] * Decayed[i];
					}
					Frame0[c] += Wet * Tail;
				}
			}
		}

		// Renormalizes each rotating phasor so float error cannot grow or shrink its amplitude.
		for (FDelayLine& Line : Lines)
		{
			const float Magnitude = Math::Sqrt(Line.LfoCos * Line.LfoCos + Line.LfoSin * Line.LfoSin);
			if (Magnitude > 0.0f)
			{
				Line.LfoCos /= Magnitude;
				Line.LfoSin /= Magnitude;
			}
		}
	}

	void FAudioReverb::Process(const float* In, float* Out, uint32 FrameCount)
	{
		if (!bInitialized || Out == nullptr)
		{
			return;
		}

		const uint32 Channels = Layout.NumChannels;
		const float Downmix = 1.0f / (float)Channels;
		constexpr uint32 Chunk = sizeof(MonoScratch) / sizeof(float);

		uint32 Done = 0;
		while (Done < FrameCount)
		{
			const uint32 Frames = Math::Min(Chunk, FrameCount - Done);
			for (uint32 Frame = 0; Frame < Frames; ++Frame)
			{
				float Sum = 0.0f;
				if (In != nullptr)
				{
					const float* At = In + (size_t)(Done + Frame) * Channels;
					for (uint32 c = 0; c < Channels; ++c)
					{
						Sum += At[c];
					}
				}
				MonoScratch[Frame] = Sum * Downmix;
			}

			ProcessMono(MonoScratch, Out + (size_t)Done * Channels, Frames,
				FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f));
			Done += Frames;
		}
	}
}
