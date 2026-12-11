#include "RuntimePCH.h"
#include "AudioResampler.h"

#include "Core/Math/Math.h"
#include "Core/Math/SIMD/VFloat8.h"

namespace Lumina
{
	namespace
	{
		constexpr float kBucketRatios[FAudioResampler::NumBuckets] = { 1.0f, 1.1892f, 1.4142f, 1.6818f, 2.0f, 2.8284f, 4.0f, 8.0f };

		// Leaves room under the source Nyquist for the transition band, so images stay above 20 kHz at 44.1 kHz.
		constexpr double kCutoffAtUnity = 0.47;
		constexpr double kKaiserBeta = 8.0;

		double BesselI0(double X)
		{
			double Sum = 1.0;
			double Term = 1.0;
			const double Half = X * 0.5;
			for (int32 k = 1; k < 32; ++k)
			{
				Term *= (Half / (double)k) * (Half / (double)k);
				Sum += Term;
				if (Term < Sum * 1e-12)
				{
					break;
				}
			}
			return Sum;
		}

		double Kernel(double Offset, double Cutoff)
		{
			const double HalfWidth = (double)FAudioResampler::HalfTaps;
			const double Normalized = Offset / HalfWidth;
			if (Normalized <= -1.0 || Normalized >= 1.0)
			{
				return 0.0;
			}

			const double Window = BesselI0(kKaiserBeta * Math::Sqrt(1.0 - Normalized * Normalized)) / BesselI0(kKaiserBeta);
			const double X = 2.0 * Cutoff * Offset;
			const double Sinc = Math::Abs(X) < 1e-9 ? 1.0 : Math::Sin(Math::Pi<double>() * X) / (Math::Pi<double>() * X);
			return 2.0 * Cutoff * Sinc * Window;
		}
	}

	void FAudioResampler::Initialize()
	{
		Tables.Init(0.0f, (size_t)NumBuckets * (Phases + 1) * Taps * 2);

		double Row[Taps];
		for (uint32 Bucket = 0; Bucket < NumBuckets; ++Bucket)
		{
			const double Cutoff = kCutoffAtUnity / (double)kBucketRatios[Bucket];

			for (uint32 Phase = 0; Phase <= Phases; ++Phase)
			{
				const double Fraction = (double)Phase / (double)Phases;

				double Sum = 0.0;
				for (uint32 k = 0; k < Taps; ++k)
				{
					Row[k] = Kernel((double)k - (double)HistoryFrames - Fraction, Cutoff);
					Sum += Row[k];
				}

				// Unity gain at every phase, so a sweeping fraction cannot ripple the level of a low tone.
				float* Out = Tables.GetData() + ((size_t)Bucket * (Phases + 1) + Phase) * Taps * 2;
				for (uint32 k = 0; k < Taps; ++k)
				{
					Out[k] = (float)(Row[k] / Sum);
				}
			}

			for (uint32 Phase = 0; Phase < Phases; ++Phase)
			{
				float* Current = Tables.GetData() + ((size_t)Bucket * (Phases + 1) + Phase) * Taps * 2;
				const float* Next = Current + Taps * 2;
				for (uint32 k = 0; k < Taps; ++k)
				{
					Current[Taps + k] = Next[k] - Current[k];
				}
			}
		}
	}

	uint32 FAudioResampler::BucketForRatio(float Ratio)
	{
		for (uint32 Bucket = 0; Bucket < NumBuckets; ++Bucket)
		{
			if (Ratio <= kBucketRatios[Bucket] * 1.0001f)
			{
				return Bucket;
			}
		}
		return NumBuckets - 1;
	}

	float FAudioResampler::SampleSinc(const float* Planar, double Position, uint32 Bucket) const
	{
		using namespace SIMD;

		const double Whole = Math::Floor(Position);
		const float Scaled = (float)(Position - Whole) * (float)Phases;
		const uint32 Phase = Math::Min((uint32)Scaled, Phases - 1);
		const VFloat8 Blend = VFloat8::Broadcast(Scaled - (float)Phase);

		const float* Coefficients = Row(Bucket, Phase);
		const float* Steps = Coefficients + Taps;
		const float* Window = Planar + (int64)Whole - (int64)HistoryFrames;

		VFloat8 Acc = VFloat8::Broadcast(0.0f);
		for (uint32 k = 0; k < Taps; k += 8)
		{
			const VFloat8 Tap = MulAdd(VFloat8::Load(Steps + k), Blend, VFloat8::Load(Coefficients + k));
			Acc = MulAdd(Tap, VFloat8::Load(Window + k), Acc);
		}
		return HorizontalSum(Acc);
	}

	float FAudioResampler::Sample(EAudioResamplerQuality Quality, const float* Planar, double Position, uint32 Bucket) const
	{
		const double Whole = Math::Floor(Position);
		const int64 Index = (int64)Whole;
		const float Fraction = (float)(Position - Whole);

		switch (Quality)
		{
		case EAudioResamplerQuality::Linear:
			return Planar[Index] + (Planar[Index + 1] - Planar[Index]) * Fraction;

		case EAudioResamplerQuality::Cubic:
		{
			const float Xm1 = Planar[Index - 1];
			const float X0  = Planar[Index];
			const float X1  = Planar[Index + 1];
			const float X2  = Planar[Index + 2];
			const float C1 = 0.5f * (X1 - Xm1);
			const float C2 = Xm1 - 2.5f * X0 + 2.0f * X1 - 0.5f * X2;
			const float C3 = 0.5f * (X2 - Xm1) + 1.5f * (X0 - X1);
			return ((C3 * Fraction + C2) * Fraction + C1) * Fraction + X0;
		}

		case EAudioResamplerQuality::Sinc:
		default:
			return SampleSinc(Planar, Position, Bucket);
		}
	}

	void FAudioResampler::Render(EAudioResamplerQuality Quality, const float* Planar, double Start, double Step, uint32 Frames, uint32 Bucket, float* Out) const
	{
		// A voice at the device rate and on a whole frame reads its source unchanged.
		if (Step == 1.0 && Start == Math::Floor(Start))
		{
			const float* From = Planar + (int64)Start;
			for (uint32 Frame = 0; Frame < Frames; ++Frame)
			{
				Out[Frame] = From[Frame];
			}
			return;
		}

		double Position = Start;
		for (uint32 Frame = 0; Frame < Frames; ++Frame)
		{
			Out[Frame] = Sample(Quality, Planar, Position, Bucket);
			Position += Step;
		}
	}
}
