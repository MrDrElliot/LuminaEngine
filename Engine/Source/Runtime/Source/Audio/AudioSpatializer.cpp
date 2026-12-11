#include "RuntimePCH.h"
#include "AudioSpatializer.h"

namespace Lumina
{
	namespace
	{
		constexpr float kPinnaReflection[FBinauralEmitter::NumPinnaTaps] = { 0.5f, -1.0f, 0.5f };
		constexpr float kPinnaAmplitude[FBinauralEmitter::NumPinnaTaps]  = { 1.0f, 5.0f, 5.0f };
		constexpr float kPinnaOffset[FBinauralEmitter::NumPinnaTaps]     = { 2.0f, 4.0f, 7.0f };
		constexpr float kPinnaScale[FBinauralEmitter::NumPinnaTaps]      = { 1.0f, 0.5f, 0.5f };
		constexpr float kPinnaRate = 44100.0f;
		constexpr float kShoulderReflection = 0.25f;

		// Head shadow reaches its darkest at 150 degrees off the ear, where the sound wraps round the far side.
		constexpr float kShadowMinimum = 0.1f;
		constexpr float kShadowDarkestAngle = Math::Radians(150.0f);

		// Below this the device has no speakers behind the listener to pan between.
		constexpr uint32 kMinSurroundMains = 3;

		void SortMainsByAzimuth(FSpeakerLayout& Layout)
		{
			for (uint32 i = 1; i < Layout.NumMains; ++i)
			{
				for (uint32 j = i; j > 0 && Layout.MainAzimuth[j] < Layout.MainAzimuth[j - 1]; --j)
				{
					const float Azimuth = Layout.MainAzimuth[j];
					Layout.MainAzimuth[j] = Layout.MainAzimuth[j - 1];
					Layout.MainAzimuth[j - 1] = Azimuth;

					const uint32 Channel = Layout.Mains[j];
					Layout.Mains[j] = Layout.Mains[j - 1];
					Layout.Mains[j - 1] = Channel;
				}
			}
		}

		FORCEINLINE float ReadLinear(const float* Ring, uint32 Mask, int64 WritePos, float Delay)
		{
			const float Whole = Math::Floor(Delay);
			const int64 Index = WritePos - (int64)Whole - 1;
			const float Fraction = 1.0f - (Delay - Whole);
			const float A = Ring[Index & Mask];
			return A + (Ring[(Index + 1) & Mask] - A) * Fraction;
		}
	}

	FSpeakerLayout FSpeakerLayout::ForChannelCount(uint32 Channels)
	{
		FSpeakerLayout Layout;
		Layout.NumChannels = Math::Clamp(Channels, 1u, MaxChannels);

		auto AddMain = [&Layout](uint32 Channel, float Degrees)
		{
			Layout.Mains[Layout.NumMains] = Channel;
			Layout.MainAzimuth[Layout.NumMains] = Math::Radians(Degrees);
			++Layout.NumMains;
		};

		Layout.NumMains = 0;
		switch (Layout.NumChannels)
		{
		case 1:
			AddMain(0, 0.0f);
			break;
		case 2:
			AddMain(0, -30.0f);
			AddMain(1, 30.0f);
			break;
		case 3:
			AddMain(0, -30.0f);
			AddMain(1, 30.0f);
			AddMain(2, 0.0f);
			break;
		case 4:
			AddMain(0, -45.0f);
			AddMain(1, 45.0f);
			AddMain(2, -135.0f);
			AddMain(3, 135.0f);
			break;
		case 5:
			AddMain(0, -30.0f);
			AddMain(1, 30.0f);
			AddMain(2, 0.0f);
			AddMain(3, -110.0f);
			AddMain(4, 110.0f);
			break;
		case 6:
			AddMain(0, -30.0f);
			AddMain(1, 30.0f);
			AddMain(2, 0.0f);
			Layout.LFEChannel = 3;
			AddMain(4, -110.0f);
			AddMain(5, 110.0f);
			break;
		case 7:
			AddMain(0, -30.0f);
			AddMain(1, 30.0f);
			AddMain(2, 0.0f);
			Layout.LFEChannel = 3;
			AddMain(4, -110.0f);
			AddMain(5, 110.0f);
			AddMain(6, 180.0f);
			break;
		default:
			AddMain(0, -30.0f);
			AddMain(1, 30.0f);
			AddMain(2, 0.0f);
			Layout.LFEChannel = 3;
			AddMain(4, -150.0f);
			AddMain(5, 150.0f);
			AddMain(6, -90.0f);
			AddMain(7, 90.0f);
			break;
		}

		SortMainsByAzimuth(Layout);
		return Layout;
	}

	void AudioSpatial::ComputeSpeakerGains(const FSpeakerLayout& Layout, const FVector3& LocalDirection, float Spread, float* OutGains)
	{
		for (uint32 c = 0; c < Layout.NumChannels; ++c)
		{
			OutGains[c] = 0.0f;
		}

		if (Layout.NumMains == 1)
		{
			OutGains[Layout.Mains[0]] = Math::Sqrt(2.0f);
			return;
		}

		const float Horizontal = Math::Sqrt(LocalDirection.x * LocalDirection.x + LocalDirection.z * LocalDirection.z);
		const float Length = Math::Length(LocalDirection);

		// Straight overhead has no azimuth to pan by, so the image opens out into the room as the source climbs.
		const float Overhead = Length > 1e-5f ? 1.0f - Math::Clamp(Horizontal / Length, 0.0f, 1.0f) : 1.0f;
		const float Diffuse = Math::Clamp(Math::Max(Spread, Overhead * Overhead), 0.0f, 1.0f);

		float Point[FSpeakerLayout::MaxChannels] = {};
		if (Horizontal > 1e-5f)
		{
			const float Azimuth = Math::Atan2(LocalDirection.x, LocalDirection.z);

			if (Layout.NumMains == 2 || Layout.NumMains < kMinSurroundMains)
			{
				// A stereo pair folds the rear onto the front, as a pair of speakers cannot place sound behind.
				const float Pan = Math::Clamp(Math::Sin(Azimuth), -1.0f, 1.0f);
				const float Angle = (Pan + 1.0f) * Math::Pi<float>() * 0.25f;
				Point[Layout.Mains[0]] = Math::Cos(Angle);
				Point[Layout.Mains[1]] = Math::Sin(Angle);
			}
			else
			{
				uint32 Lower = Layout.NumMains - 1;
				uint32 Upper = 0;
				for (uint32 i = 0; i + 1 < Layout.NumMains; ++i)
				{
					if (Azimuth >= Layout.MainAzimuth[i] && Azimuth < Layout.MainAzimuth[i + 1])
					{
						Lower = i;
						Upper = i + 1;
						break;
					}
				}

				const float A1 = Layout.MainAzimuth[Lower];
				const float A2 = Layout.MainAzimuth[Upper];
				const float L1x = Math::Sin(A1), L1z = Math::Cos(A1);
				const float L2x = Math::Sin(A2), L2z = Math::Cos(A2);
				const float Px = Math::Sin(Azimuth), Pz = Math::Cos(Azimuth);

				const float Determinant = L1x * L2z - L1z * L2x;
				float G1 = 1.0f;
				float G2 = 0.0f;
				if (Math::Abs(Determinant) > 1e-5f)
				{
					G1 = Math::Max((Px * L2z - Pz * L2x) / Determinant, 0.0f);
					G2 = Math::Max((L1x * Pz - L1z * Px) / Determinant, 0.0f);
				}

				const float Norm = Math::Sqrt(G1 * G1 + G2 * G2);
				if (Norm > 1e-6f)
				{
					Point[Layout.Mains[Lower]] = G1 / Norm;
					Point[Layout.Mains[Upper]] = G2 / Norm;
				}
				else
				{
					Point[Layout.Mains[Lower]] = 1.0f;
				}
			}
		}

		const float UniformPower = 1.0f / (float)Layout.NumMains;
		for (uint32 i = 0; i < Layout.NumMains; ++i)
		{
			const uint32 Channel = Layout.Mains[i];
			const float Power = (1.0f - Diffuse) * Point[Channel] * Point[Channel] + Diffuse * UniformPower;
			OutGains[Channel] = Math::Sqrt(2.0f * Power);
		}
	}

	float AudioSpatial::SourceSpread(float Radius, float Distance, float SpreadDegrees)
	{
		const float Authored = Math::Clamp(SpreadDegrees / 360.0f, 0.0f, 1.0f);
		if (Radius <= 0.0f)
		{
			return Authored;
		}

		if (Distance <= Radius)
		{
			return 1.0f;
		}

		const float Subtended = 2.0f * Math::Asin(Math::Clamp(Radius / Distance, 0.0f, 1.0f));
		return Math::Max(Authored, Math::Clamp(Subtended / Math::Pi<float>(), 0.0f, 1.0f));
	}

	void FBinauralEmitter::Reset()
	{
		for (FEar& Ear : Ears)
		{
			for (float& Sample : Ear.Ring)
			{
				Sample = 0.0f;
			}
			Ear.ShadowX1 = 0.0f;
			Ear.ShadowY1 = 0.0f;
		}
		WritePos = 0;
		bPrimed = false;
	}

	void FBinauralEmitter::SetTarget(const FVector3& LocalDirection, float Spread, float SampleRate)
	{
		const float Length = Math::Length(LocalDirection);
		const FVector3 Direction = Length > 1e-5f ? LocalDirection / Length : FVector3(0.0f, 0.0f, 1.0f);
		const float Diffuse = Math::Clamp(Spread, 0.0f, 1.0f);

		// The bilinear head shadow keeps its pole fixed, so only the zero moves with the angle.
		const float Omega = AudioDsp::kSpeedOfSound / HeadRadius;
		ShadowA1 = (Omega - SampleRate) / (Omega + SampleRate);

		const float Elevation = Math::Degrees(Math::Asin(Math::Clamp(Direction.y, -1.0f, 1.0f)));
		const float AzimuthDegrees = Math::Degrees(Math::Atan2(Direction.x, Direction.z));
		const float Front = Math::Clamp(Direction.z * 2.0f + 1.0f, 0.0f, 1.0f);
		const float HeadDelay = HeadRadius / AudioDsp::kSpeedOfSound * SampleRate;

		float Delays[2];
		for (uint32 EarIndex = 0; EarIndex < 2; ++EarIndex)
		{
			const float Side = EarIndex == 0 ? -1.0f : 1.0f;
			const float Incidence = Math::Acos(Math::Clamp(Direction.x * Side, -1.0f, 1.0f));

			// Woodworth's path round a rigid sphere.
			const float HalfPi = Math::HalfPi<float>();
			Delays[EarIndex] = Incidence < HalfPi
				? HeadDelay * (1.0f - Math::Cos(Incidence))
				: HeadDelay * (1.0f + Incidence - HalfPi);

			const float Alpha = (1.0f + kShadowMinimum * 0.5f) + (1.0f - kShadowMinimum * 0.5f) * Math::Cos(Incidence / kShadowDarkestAngle * Math::Pi<float>());
			const float Shaded = Math::Lerp(Alpha, 1.0f, Diffuse);

			FEarParams& Target = Ears[EarIndex].Target;
			Target.ShadowB0 = (Omega + Shaded * SampleRate) / (Omega + SampleRate);
			Target.ShadowB1 = (Omega - Shaded * SampleRate) / (Omega + SampleRate);

			// Brown and Duda fit the pinna over the front half, so a rear source mirrors and its echoes weaken.
			const float EarAzimuth = AzimuthDegrees * Side;
			const float Mirrored = Math::Abs(EarAzimuth) <= 90.0f ? EarAzimuth : Math::Sign(EarAzimuth) * (180.0f - Math::Abs(EarAzimuth));
			const float PinnaWeight = (1.0f - Diffuse) * Math::Lerp(0.5f, 1.0f, Front);
			for (uint32 Tap = 0; Tap < NumPinnaTaps; ++Tap)
			{
				const float Samples = kPinnaAmplitude[Tap] * Math::Cos(Math::Radians(Mirrored * 0.5f)) *
					Math::Sin(Math::Radians(kPinnaScale[Tap] * (90.0f - Elevation))) + kPinnaOffset[Tap];
				Target.PinnaDelay[Tap] = Math::Max(Samples, 0.0f) * SampleRate / kPinnaRate;
				Target.PinnaGain[Tap] = kPinnaReflection[Tap] * PinnaWeight;
			}

			const float Around = Math::Abs(AzimuthDegrees);
			const float Bend = (Elevation - 80.0f) * 180.0f / (180.0f + Around);
			const float ShoulderMs = 1.2f * (180.0f - Around) / 180.0f * (1.0f - 0.00004f * Bend * Bend);
			Target.ShoulderDelay = Math::Max(ShoulderMs, 0.0f) * 0.001f * SampleRate;
			Target.ShoulderGain = kShoulderReflection * (1.0f - Diffuse);
		}

		const float Mean = (Delays[0] + Delays[1]) * 0.5f;
		for (uint32 EarIndex = 0; EarIndex < 2; ++EarIndex)
		{
			FEarParams& Target = Ears[EarIndex].Target;
			Target.Delay = 1.0f + Math::Lerp(Delays[EarIndex], Mean, Diffuse);

			// Keeps every echo inside the ring at very high device rates.
			const float Room = (float)RingSize - 4.0f - Target.Delay;
			Target.ShoulderDelay = Math::Min(Target.ShoulderDelay, Room);
			for (uint32 Tap = 0; Tap < NumPinnaTaps; ++Tap)
			{
				Target.PinnaDelay[Tap] = Math::Min(Target.PinnaDelay[Tap], Room);
			}
		}

		if (!bPrimed)
		{
			for (FEar& Ear : Ears)
			{
				Ear.Current = Ear.Target;
			}
			bPrimed = true;
		}
	}

	void FBinauralEmitter::Render(const float* In, uint32 Frames, float* Out, uint32 OutChannels, float GainStart, float GainEnd)
	{
		if (Frames == 0)
		{
			return;
		}

		constexpr uint32 Mask = RingSize - 1;
		const float InvFrames = 1.0f / (float)Frames;
		const float GainStep = (GainEnd - GainStart) * InvFrames;

		for (uint32 EarIndex = 0; EarIndex < 2; ++EarIndex)
		{
			FEar& Ear = Ears[EarIndex];
			const FEarParams& From = Ear.Current;
			const FEarParams& To = Ear.Target;

			const float DelayStep = (To.Delay - From.Delay) * InvFrames;
			const float B0Step = (To.ShadowB0 - From.ShadowB0) * InvFrames;
			const float B1Step = (To.ShadowB1 - From.ShadowB1) * InvFrames;
			const float ShoulderStep = (To.ShoulderDelay - From.ShoulderDelay) * InvFrames;

			float PinnaStep[NumPinnaTaps];
			float PinnaGainStep[NumPinnaTaps];
			for (uint32 Tap = 0; Tap < NumPinnaTaps; ++Tap)
			{
				PinnaStep[Tap] = (To.PinnaDelay[Tap] - From.PinnaDelay[Tap]) * InvFrames;
				PinnaGainStep[Tap] = (To.PinnaGain[Tap] - From.PinnaGain[Tap]) * InvFrames;
			}

			float Delay = From.Delay;
			float B0 = From.ShadowB0;
			float B1 = From.ShadowB1;
			float Shoulder = From.ShoulderDelay;
			float PinnaDelay[NumPinnaTaps];
			float PinnaGain[NumPinnaTaps];
			for (uint32 Tap = 0; Tap < NumPinnaTaps; ++Tap)
			{
				PinnaDelay[Tap] = From.PinnaDelay[Tap];
				PinnaGain[Tap] = From.PinnaGain[Tap];
			}

			float X1 = Ear.ShadowX1;
			float Y1 = Ear.ShadowY1;
			float Gain = GainStart;
			uint32 Write = WritePos;

			for (uint32 Frame = 0; Frame < Frames; ++Frame)
			{
				const float Input = In[Frame];
				const float Shaded = B0 * Input + B1 * X1 - ShadowA1 * Y1;
				X1 = Input;
				Y1 = Shaded;

				Write = (Write + 1) & Mask;
				Ear.Ring[Write] = Shaded;

				float Sample = AudioDsp::ReadDelay(Ear.Ring, Mask, Write, Delay);
				for (uint32 Tap = 0; Tap < NumPinnaTaps; ++Tap)
				{
					Sample += PinnaGain[Tap] * ReadLinear(Ear.Ring, Mask, Write, Delay + PinnaDelay[Tap]);
				}
				Sample += To.ShoulderGain * ReadLinear(Ear.Ring, Mask, Write, Delay + Shoulder);

				Out[Frame * OutChannels + EarIndex] += Sample * Gain;

				Delay += DelayStep;
				B0 += B0Step;
				B1 += B1Step;
				Shoulder += ShoulderStep;
				for (uint32 Tap = 0; Tap < NumPinnaTaps; ++Tap)
				{
					PinnaDelay[Tap] += PinnaStep[Tap];
					PinnaGain[Tap] += PinnaGainStep[Tap];
				}
				Gain += GainStep;
			}

			Ear.ShadowX1 = X1;
			Ear.ShadowY1 = Y1;
			Ear.Current = To;
		}

		WritePos = (WritePos + Frames) & Mask;
	}
}
