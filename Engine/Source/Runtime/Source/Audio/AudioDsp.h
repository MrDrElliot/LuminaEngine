#pragma once

#include "Core/Math/Math.h"
#include "Platform/GenericPlatform.h"

namespace Lumina::AudioDsp
{
	inline constexpr float kSpeedOfSound = 343.3f;

	inline float DecibelsToGain(float Decibels)
	{
		return Math::Exp(Decibels * 0.115129255f);
	}

	inline float GainToDecibels(float Gain)
	{
		return 8.68588964f * Math::Log(Math::Max(Gain, 1e-9f));
	}

	// Per-sample coefficient of a one-pole smoother that covers 63 percent of a step in Seconds.
	inline float SmoothingCoefficient(float Seconds, float SampleRate)
	{
		return Seconds > 0.0f ? 1.0f - Math::Exp(-1.0f / (Seconds * SampleRate)) : 1.0f;
	}

	// Zavalishin's topology-preserving state-variable filter, which stays stable while its cutoff sweeps every block.
	struct FStateVariableFilter
	{
		float Ic1 = 0.0f;
		float Ic2 = 0.0f;

		void Reset()
		{
			Ic1 = 0.0f;
			Ic2 = 0.0f;
		}

		struct FCoefficients
		{
			float A1 = 1.0f;
			float A2 = 0.0f;
			float A3 = 0.0f;
			float K  = 1.41421356f;
		};

		static FCoefficients Make(float CutoffHz, float SampleRate, float Q = 0.70710678f)
		{
			const float Nyquist = SampleRate * 0.49f;
			const float G = Math::Tan(Math::Pi<float>() * Math::Clamp(CutoffHz, 10.0f, Nyquist) / SampleRate);

			FCoefficients C;
			C.K  = 1.0f / Math::Max(Q, 0.05f);
			C.A1 = 1.0f / (1.0f + G * (G + C.K));
			C.A2 = G * C.A1;
			C.A3 = G * C.A2;
			return C;
		}

		FORCEINLINE float LowPass(float In, const FCoefficients& C)
		{
			const float V3 = In - Ic2;
			const float V1 = C.A1 * Ic1 + C.A2 * V3;
			const float V2 = Ic2 + C.A2 * Ic1 + C.A3 * V3;
			Ic1 = 2.0f * V1 - Ic1;
			Ic2 = 2.0f * V2 - Ic2;
			return V2;
		}

		FORCEINLINE float HighPass(float In, const FCoefficients& C)
		{
			const float V3 = In - Ic2;
			const float V1 = C.A1 * Ic1 + C.A2 * V3;
			const float V2 = Ic2 + C.A2 * Ic1 + C.A3 * V3;
			Ic1 = 2.0f * V1 - Ic1;
			Ic2 = 2.0f * V2 - Ic2;
			return In - C.K * V1 - V2;
		}
	};

	// First order section y = B0 x + B1 x[-1] - A1 y[-1], the shape of a head shadow or a tilt shelf.
	struct FOnePoleZero
	{
		float B0 = 1.0f;
		float B1 = 0.0f;
		float A1 = 0.0f;
		float X1 = 0.0f;
		float Y1 = 0.0f;

		FORCEINLINE float Process(float In)
		{
			const float Out = B0 * In + B1 * X1 - A1 * Y1;
			X1 = In;
			Y1 = Out;
			return Out;
		}

		void Reset()
		{
			X1 = 0.0f;
			Y1 = 0.0f;
		}
	};

	// Four point Hermite read between Ring[Index - 1] and Ring[Index + 2], with the ring length a power of two.
	FORCEINLINE float HermiteRead(const float* Ring, uint32 Mask, int64 Index, float Fraction)
	{
		const float Xm1 = Ring[(Index - 1) & Mask];
		const float X0  = Ring[Index & Mask];
		const float X1  = Ring[(Index + 1) & Mask];
		const float X2  = Ring[(Index + 2) & Mask];

		const float C1 = 0.5f * (X1 - Xm1);
		const float C2 = Xm1 - 2.5f * X0 + 2.0f * X1 - 0.5f * X2;
		const float C3 = 0.5f * (X2 - Xm1) + 1.5f * (X0 - X1);
		return ((C3 * Fraction + C2) * Fraction + C1) * Fraction + X0;
	}

	// Reads Delay samples behind WritePos, where WritePos is the index the newest sample was written to.
	FORCEINLINE float ReadDelay(const float* Ring, uint32 Mask, int64 WritePos, float Delay)
	{
		const float Whole = Math::Floor(Delay);
		const int64 Index = WritePos - (int64)Whole - 1;
		// The fraction runs backward in time, so the pair straddling the read point is Index and Index + 1.
		return HermiteRead(Ring, Mask, Index, 1.0f - (Delay - Whole));
	}

	// Per-block smoothing factor that reaches a target with time constant Seconds, whatever the block size.
	FORCEINLINE float BlockSmoothing(uint32 Frames, float SampleRate, float Seconds)
	{
		return 1.0f - Math::Exp(-(float)Frames / (Seconds * SampleRate));
	}
}
