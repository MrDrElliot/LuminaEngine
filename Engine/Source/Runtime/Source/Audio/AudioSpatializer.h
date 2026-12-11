#pragma once

#include "AudioDsp.h"
#include "Core/Math/Math.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
	// Where each output channel sits around the listener, in the WAVEFORMATEXTENSIBLE channel order the device uses.
	struct RUNTIME_API FSpeakerLayout
	{
		static constexpr uint32 MaxChannels = 8;

		uint32 NumChannels = 2;
		uint32 NumMains = 2;
		// Main speakers sorted by azimuth, the angle in radians clockwise from straight ahead.
		uint32 Mains[MaxChannels] = {};
		float  MainAzimuth[MaxChannels] = {};
		int32  LFEChannel = -1;

		static FSpeakerLayout ForChannelCount(uint32 Channels);

		bool IsLFE(uint32 Channel) const { return LFEChannel >= 0 && (uint32)LFEChannel == Channel; }
	};

	namespace AudioSpatial
	{
		// Listener space has X to the right, Y up and Z forward.
		inline FVector3 ToListenerSpace(const FVector3& World, const FVector3& Right, const FVector3& Up, const FVector3& Forward)
		{
			return FVector3(Math::Dot(World, Right), Math::Dot(World, Up), Math::Dot(World, Forward));
		}

		// Constant power gains whose squares sum to two, so a source straight ahead plays at unity on a stereo pair.
		RUNTIME_API void ComputeSpeakerGains(const FSpeakerLayout& Layout, const FVector3& LocalDirection, float Spread, float* OutGains);

		// How wide a source of Radius looks from Distance, as a 0 to 1 spread that reaches one once the listener is inside it.
		RUNTIME_API float SourceSpread(float Radius, float Distance, float SpreadDegrees);
	}

	// Brown and Duda's structural head model, giving time and level differences, pinna and shoulder echoes per ear.
	class RUNTIME_API FBinauralEmitter
	{
	public:
		static constexpr uint32 RingSize = 256;
		static constexpr uint32 NumPinnaTaps = 3;
		static constexpr float HeadRadius = 0.0875f;

		void Reset();

		// Aims the emitter for the next block; the delays and filters glide there across it.
		void SetTarget(const FVector3& LocalDirection, float Spread, float SampleRate);

		// Adds the left and right ear signals into the first two channels of Out.
		void Render(const float* In, uint32 Frames, float* Out, uint32 OutChannels, float GainStart, float GainEnd);

		// Interaural delay in samples, the right ear's arrival minus the left's.
		float GetInterauralDelay() const { return Ears[1].Target.Delay - Ears[0].Target.Delay; }

	private:
		struct FEarParams
		{
			float Delay = 1.0f;
			float ShadowB0 = 1.0f;
			float ShadowB1 = 0.0f;
			float PinnaDelay[NumPinnaTaps] = {};
			float PinnaGain[NumPinnaTaps] = {};
			float ShoulderDelay = 1.0f;
			float ShoulderGain = 0.0f;
		};

		struct FEar
		{
			float Ring[RingSize] = {};
			FEarParams Current;
			FEarParams Target;
			float ShadowX1 = 0.0f;
			float ShadowY1 = 0.0f;
		};

		FEar   Ears[2];
		float  ShadowA1 = 0.0f;
		uint32 WritePos = 0;
		bool   bPrimed = false;
	};
}
