#pragma once

#include "AudioTypes.h"
#include "Containers/Vector.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
	// Polyphase Kaiser windowed sinc tables, one per downsampling cutoff, built once per mixer.
	class RUNTIME_API FAudioResampler
	{
	public:
		static constexpr uint32 Taps = 32;
		static constexpr uint32 HalfTaps = Taps / 2;
		static constexpr uint32 Phases = 256;
		static constexpr uint32 NumBuckets = 8;

		// Frames a read at Position needs on either side of floor(Position).
		static constexpr uint32 HistoryFrames = HalfTaps - 1;
		static constexpr uint32 LookaheadFrames = HalfTaps;

		void Initialize();
		bool IsInitialized() const { return !Tables.IsEmpty(); }

		// The table whose cutoff is low enough that a voice played Ratio times faster cannot alias.
		static uint32 BucketForRatio(float Ratio);

		// Reads Planar between floor(Position) - HistoryFrames and floor(Position) + LookaheadFrames.
		float Sample(EAudioResamplerQuality Quality, const float* Planar, double Position, uint32 Bucket) const;

		// Fills Frames outputs from positions Start, Start + Step, and so on.
		void Render(EAudioResamplerQuality Quality, const float* Planar, double Start, double Step, uint32 Frames, uint32 Bucket, float* Out) const;

	private:
		// Each phase row stores its coefficients followed by the step to the next phase, so blending phases is one fused multiply add.
		const float* Row(uint32 Bucket, uint32 Phase) const
		{
			return Tables.GetData() + ((size_t)Bucket * (Phases + 1) + Phase) * Taps * 2;
		}

		float SampleSinc(const float* Planar, double Position, uint32 Bucket) const;

		TVector<float> Tables;
	};
}
