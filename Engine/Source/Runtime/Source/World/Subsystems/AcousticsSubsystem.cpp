#include "RuntimePCH.h"
#include "World/Subsystems/AcousticsSubsystem.h"

#include "Audio/AudioContext.h"
#include "Audio/AudioDsp.h"
#include "Audio/AudioGlobals.h"
#include "Audio/AudioSettings.h"
#include "Core/Math/Scalar.h"
#include "Core/Profiler/Profile.h"
#include "Physics/PhysicsScene.h"
#include "Physics/Ray/RayCast.h"
#include "World/Entity/Components/AcousticsComponents.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/DebugSubsystem.h"
#include "World/World.h"

namespace Lumina
{
	namespace
	{
		constexpr uint32 kProbeRaysPerTick = 16;
		constexpr float  kProbeRange = 50.0f;
		constexpr uint32 kRaysPerVoice = 5;
		constexpr uint32 kDiffractionCandidates = 4;
		constexpr uint32 kMaxWalls = 4;

		// Sabine's constant in seconds per meter, and air absorption per meter at 125 Hz, 1 kHz and 4 kHz.
		constexpr float kSabine = 0.161f;
		constexpr float kMinIncidence = 0.2f;
		constexpr float kAirAbsorption[CAcousticsSubsystem::NumBands] = { 0.0003f, 0.001f, 0.006f };

		constexpr float kMinDecay = 0.12f;
		constexpr float kMaxDecay = 8.0f;
		constexpr float kRoomGlideSeconds = 0.6f;
		constexpr float kOpenCutoff = 20000.0f;
		constexpr float kMinOffsetRadius = 0.35f;
		constexpr float kEndClearance = 0.15f;
		constexpr float kEarlyLevel = 0.6f;
		constexpr float kMaxTracedWet = 4.0f;

		// Transmission loss of a surface with no acoustic material, matching FAcousticSurface's default.
		constexpr float kPlainWallLoss = 10.0f;
		constexpr float kDiffractionReach[] = { 0.5f, 1.0f };
		constexpr float kMinOpeningReach = 1.0f;
		constexpr float kMaxOpeningReach = 20.0f;

		// Openings are dropped once the listener walks this far from where it saw them, and rechecked past the shorter one.
		constexpr float kOpeningKeepDistance = 0.75f;
		constexpr float kOpeningRecheckDistance = 0.1f;

		// Candidates past the wall that hides the voice are tried before any short path on the listener's side of it.
		constexpr float kSameSidePenalty = 1000.0f;

		// Each extra wall darkens the sound further, as a second partition would.
		constexpr float kCutoffPerExtraWall = 0.55f;

		// Diffraction around an edge, losing level and highs with the bend angle in radians.
		constexpr float kBendGainSlope = 1.2f;
		constexpr float kBendCutoffFloor = 500.0f;

		FORCEINLINE float GlideLog(float Current, float Target, float K)
		{
			return Math::Exp(Math::Lerp(Math::Log(Math::Max(Current, 1.0f)), Math::Log(Math::Max(Target, 1.0f)), K));
		}

		FORCEINLINE FVector3 AnyPerpendicular(const FVector3& Direction)
		{
			const FVector3 Axis = Math::Abs(Direction.y) < 0.9f ? FVector3(0.0f, 1.0f, 0.0f) : FVector3(1.0f, 0.0f, 0.0f);
			return Math::Normalize(Math::Cross(Direction, Axis));
		}

		bool SamePropagation(const FAudioPropagation& A, const FAudioPropagation& B)
		{
			return Math::Abs(A.DirectGain - B.DirectGain) < 0.002f
				&& Math::Abs(A.CutoffHz - B.CutoffHz) < 5.0f
				&& Math::Abs(A.ReverbScale - B.ReverbScale) < 0.002f
				&& A.bRedirected == B.bRedirected
				&& Math::Distance(A.ApparentPosition, B.ApparentPosition) < 0.01f
				&& Math::Abs(A.PathLength - B.PathLength) < 0.01f;
		}
	}

	void CAcousticsSubsystem::OnInitialize()
	{
		// A Fibonacci sphere spreads the probe evenly, so no direction of the room is over counted.
		const float GoldenAngle = Math::Pi<float>() * (3.0f - Math::Sqrt(5.0f));
		for (uint32 i = 0; i < ProbeDirections; ++i)
		{
			const float Y = 1.0f - 2.0f * ((float)i + 0.5f) / (float)ProbeDirections;
			const float Ring = Math::Sqrt(Math::Max(1.0f - Y * Y, 0.0f));
			const float Angle = GoldenAngle * (float)i;
			BaseDirections[i] = FVector3(Math::Cos(Angle) * Ring, Y, Math::Sin(Angle) * Ring);
			Probe[i] = FProbeSample();
			Probe[i].Direction = BaseDirections[i];
		}
	}

	FVector3 CAcousticsSubsystem::SweepDirection(uint32 Index) const
	{
		// Each sweep turns and tilts the whole set, so over a few sweeps the probe also finds doorways narrower than its spacing.
		const float Yaw = Math::Pi<float>() * (3.0f - Math::Sqrt(5.0f)) * (float)ProbeSweep;
		const float Tilt = Math::Sin((float)ProbeSweep * 1.3f) * 0.2f;
		const FVector3 Base = BaseDirections[Index];

		const float CosYaw = Math::Cos(Yaw), SinYaw = Math::Sin(Yaw);
		const FVector3 Turned(Base.x * CosYaw + Base.z * SinYaw, Base.y, Base.z * CosYaw - Base.x * SinYaw);
		const float CosTilt = Math::Cos(Tilt), SinTilt = Math::Sin(Tilt);
		return FVector3(Turned.x, Turned.y * CosTilt - Turned.z * SinTilt, Turned.y * SinTilt + Turned.z * CosTilt);
	}

	void CAcousticsSubsystem::RecordOpening(const FVector3& Listener, const FVector3& Point)
	{
		Openings[OpeningCursor] = FOpening{ Point, Listener };
		OpeningCursor = (OpeningCursor + 1) % MaxOpenings;
		OpeningCount = Math::Min(OpeningCount + 1, MaxOpenings);
	}

	void CAcousticsSubsystem::OnTeardown()
	{
		Voices.Reset();
		VoiceStates.Reset();
		OpeningCount = 0;
		OpeningCursor = 0;
	}

	FAcousticSurface CAcousticsSubsystem::SurfaceOf(uint32 Entity, const CAudioSettings& Settings) const
	{
		if (const SAcousticMaterialComponent* Material = GetWorld()->GetEntityRegistry().TryGet<ECS::Read<SAcousticMaterialComponent>>(ECS::FEntity::FromPacked(Entity)))
		{
			return Material->Resolve();
		}

		FAcousticSurface Surface;
		for (float& Band : Surface.Absorption)
		{
			Band = Settings.DefaultAbsorption;
		}
		return Surface;
	}

	void CAcousticsSubsystem::InitRay(SRayCastSettings& Ray, const FTraceContext& Trace, const FVector3& Start, const FVector3& End, uint32 IgnoredEntity) const
	{
		Ray.Start = Start;
		Ray.End = End;
		Ray.LayerMask = Trace.Settings->OcclusionTraceChannel;
		if (IgnoredEntity != Constants::kIndexNoneU32)
		{
			Ray.AddIgnoredEntity(ECS::FEntity::FromPacked(IgnoredEntity));
		}
	}

	void CAcousticsSubsystem::RunProbe(FTraceContext& Trace, uint32 Rays)
	{
		LUMINA_PROFILE_SECTION("Acoustics::Probe");

		for (uint32 i = 0; i < Rays && Trace.Budget > 0; ++i, --Trace.Budget)
		{
			FProbeSample& Sample = Probe[ProbeCursor];
			Sample.Direction = SweepDirection(ProbeCursor);
			ProbeCursor = (ProbeCursor + 1) % ProbeDirections;
			ProbeSweep += ProbeCursor == 0 ? 1u : 0u;

			SRayCastSettings Ray;
			InitRay(Ray, Trace, Trace.Listener, Trace.Listener + Sample.Direction * kProbeRange, Constants::kIndexNoneU32);

			const TOptional<SRayResult> Hit = Trace.Scene->CastRay(Ray);
			if (!Sample.bValid)
			{
				++ProbeSamples;
			}
			Sample.bValid = true;
			Sample.bEscaped = !Hit.IsSet();
			Sample.Distance = Hit.IsSet() ? Math::Max(Hit->Distance, 0.05f) : kProbeRange;
			Sample.Incidence = Hit.IsSet() ? Math::Max(Math::Abs(Math::Dot(Sample.Direction, Hit->Normal)), kMinIncidence) : 1.0f;

			const float Free = Math::Min(Sample.Distance - 0.3f, kMaxOpeningReach);
			for (const float Reach : kDiffractionReach)
			{
				if (Free * Reach >= kMinOpeningReach)
				{
					RecordOpening(Trace.Listener, Trace.Listener + Sample.Direction * (Free * Reach));
				}
			}

			const FAcousticSurface Surface = Hit.IsSet() ? SurfaceOf(Hit->Entity, *Trace.Settings) : FAcousticSurface();
			for (uint32 b = 0; b < NumBands; ++b)
			{
				Sample.Absorption[b] = Sample.bEscaped ? 1.0f : Surface.Absorption[b];
			}
		}
	}

	void CAcousticsSubsystem::UpdateRoom(const CAudioSettings& Settings, const FVector3& Listener, float DeltaTime)
	{
		FAudioReverbParams Target = Settings.MakeReverbParams();

		if (Settings.bTracedReverb && ProbeSamples >= ProbeDirections / 2)
		{
			// Each ray covers a patch of wall that grows with distance squared and with how glancingly it lands, and a cone of volume that grows with distance cubed.
			double SumPatch = 0.0;
			double SumD3 = 0.0;
			double Absorbed[NumBands] = {};
			uint32 Count = 0;
			uint32 Escaped = 0;

			for (const FProbeSample& Sample : Probe)
			{
				if (!Sample.bValid)
				{
					continue;
				}
				const double D2 = (double)Sample.Distance * Sample.Distance;
				const double Patch = D2 / Sample.Incidence;
				SumPatch += Patch;
				SumD3 += D2 * Sample.Distance;
				for (uint32 b = 0; b < NumBands; ++b)
				{
					Absorbed[b] += Patch * Sample.Absorption[b];
				}
				++Count;
				Escaped += Sample.bEscaped ? 1u : 0u;
			}

			const float Volume = (float)(4.0 / 3.0 * Math::Pi<double>() * SumD3 / Count);
			const float Surface = (float)(4.0 * Math::Pi<double>() * SumPatch / Count);
			Openness = (float)Escaped / (float)Count;

			float Decay[NumBands] = {};
			for (uint32 b = 0; b < NumBands; ++b)
			{
				const float Alpha = Math::Clamp((float)(Absorbed[b] / Math::Max(SumPatch, 1e-6)), 0.001f, 0.999f);
				const float Eyring = -Surface * Math::Log(1.0f - Alpha) + 4.0f * kAirAbsorption[b] * Volume;
				Decay[b] = Math::Clamp(kSabine * Volume / Math::Max(Eyring, 1e-4f), kMinDecay, kMaxDecay);
			}

			const float MeanFreePath = 4.0f * Volume / Math::Max(Surface, 1e-3f);

			Target.DecayTime    = Decay[1];
			Target.HFDecayRatio = Math::Clamp(Decay[2] / Decay[1], 0.1f, 1.5f);
			Target.LFDecayRatio = Math::Clamp(Decay[0] / Decay[1], 0.5f, 2.0f);
			Target.PreDelay     = Math::Clamp(MeanFreePath / AudioDsp::kSpeedOfSound * 0.5f, 0.004f, 0.08f);
			Target.Size         = Math::Clamp(Math::Pow(Volume, 1.0f / 3.0f) / 6.0f, 0.35f, 2.0f);
			// A diffuse field holds 16 pi over the absorption area times the direct energy at a meter, so open air comes out nearly dry.
			const float AbsorptionArea = kSabine * Volume / Decay[1];
			const float Reverberant = 16.0f * Math::Pi<float>() / Math::Max(AbsorptionArea, 1e-3f);
			const float TailEnergy = FAudioReverb::TailEnergy(Decay[1], Target.Size);
			Target.WetLevel     = Math::Min(Math::Sqrt(Reverberant / Math::Max(TailEnergy, 1e-6f)) * Settings.TracedReverbScale, kMaxTracedWet);
			Target.EarlyLevel   = kEarlyLevel;

			// The nearest wall in each of eight compass sectors, plus the ceiling, gives the first reflections their directions.
			constexpr uint32 Sectors = 8;
			int32 Nearest[Sectors + 1];
			for (int32& Index : Nearest)
			{
				Index = -1;
			}

			for (uint32 i = 0; i < ProbeDirections; ++i)
			{
				const FProbeSample& Sample = Probe[i];
				if (!Sample.bValid || Sample.bEscaped)
				{
					continue;
				}

				int32 Sector = -1;
				if (Sample.Direction.y > 0.8f)
				{
					Sector = Sectors;
				}
				else if (Math::Abs(Sample.Direction.y) < 0.6f)
				{
					const float Azimuth = Math::Atan2(Sample.Direction.x, Sample.Direction.z) + Math::Pi<float>();
					Sector = Math::Min((int32)(Azimuth / Math::TwoPi<float>() * (float)Sectors), (int32)Sectors - 1);
				}

				if (Sector >= 0 && (Nearest[Sector] < 0 || Sample.Distance < Probe[Nearest[Sector]].Distance))
				{
					Nearest[Sector] = (int32)i;
				}
			}

			Target.NumTaps = 0;
			for (int32 Index : Nearest)
			{
				if (Index < 0 || Target.NumTaps >= FAudioReverbParams::MaxTaps)
				{
					continue;
				}
				const FProbeSample& Sample = Probe[Index];
				const float PathLength = 2.0f * Sample.Distance;
				FAudioReflectionTap& Tap = Target.Taps[Target.NumTaps++];
				Tap.Delay = PathLength / AudioDsp::kSpeedOfSound;
				Tap.Gain = Math::Sqrt(1.0f - Sample.Absorption[1]) * Math::Min(1.0f, 1.5f / PathLength);
				Tap.Direction = Sample.Direction;
			}
		}

		// Authored reverb volumes take over in proportion to how deep the listener stands in the strongest one.
		const SAudioReverbVolumeComponent* Override = nullptr;
		float OverrideWeight = 0.0f;
		GetWorld()->GetEntityRegistry().View<ECS::Read<SAudioReverbVolumeComponent>, ECS::Read<SGlobalTransformComponent>>().ForEach(
			[&](ECS::FEntity, const SAudioReverbVolumeComponent& Volume, const SGlobalTransformComponent& Transform)
			{
				const float Weight = Volume.ListenerWeight(Transform, Listener);
				if (Weight > 0.0f && (Override == nullptr || Volume.Priority > Override->Priority || (Volume.Priority == Override->Priority && Weight > OverrideWeight)))
				{
					Override = &Volume;
					OverrideWeight = Weight;
				}
			});

		if (Override != nullptr)
		{
			const float W = OverrideWeight;
			Target.DecayTime    = Math::Lerp(Target.DecayTime, Override->DecayTime, W);
			Target.HFDecayRatio = Math::Lerp(Target.HFDecayRatio, Override->HFDecayRatio, W);
			Target.LFDecayRatio = Math::Lerp(Target.LFDecayRatio, Override->LFDecayRatio, W);
			Target.PreDelay     = Math::Lerp(Target.PreDelay, Override->PreDelay, W);
			Target.Diffusion    = Math::Lerp(Target.Diffusion, Override->Diffusion, W);
			Target.Size         = Math::Lerp(Target.Size, Override->Size, W);
			Target.WetLevel     = Math::Lerp(Target.WetLevel, Override->WetLevel, W);
			if (!Override->bKeepTracedReflections)
			{
				Target.EarlyLevel *= 1.0f - W;
			}
		}

		if (!bRoomPrimed)
		{
			Room = Target;
			bRoomPrimed = true;
		}
		else
		{
			const float K = 1.0f - Math::Exp(-DeltaTime / kRoomGlideSeconds);
			Room.DecayTime    = GlideLog(Room.DecayTime * 1000.0f, Target.DecayTime * 1000.0f, K) / 1000.0f;
			Room.HFDecayRatio = Math::Lerp(Room.HFDecayRatio, Target.HFDecayRatio, K);
			Room.LFDecayRatio = Math::Lerp(Room.LFDecayRatio, Target.LFDecayRatio, K);
			Room.PreDelay     = Math::Lerp(Room.PreDelay, Target.PreDelay, K);
			Room.Diffusion    = Math::Lerp(Room.Diffusion, Target.Diffusion, K);
			Room.Size         = Math::Lerp(Room.Size, Target.Size, K);
			Room.Width        = Target.Width;
			Room.WetLevel     = Math::Lerp(Room.WetLevel, Target.WetLevel, K);
			Room.EarlyLevel   = Math::Lerp(Room.EarlyLevel, Target.EarlyLevel, K);

			// The reverb crossfades a tap that moves far, so taps can follow the walls directly.
			Room.NumTaps = Target.NumTaps;
			for (uint32 i = 0; i < Target.NumTaps; ++i)
			{
				Room.Taps[i] = Target.Taps[i];
			}
		}
	}

	void CAcousticsSubsystem::TraceVoice(FTraceContext& Trace, const FAudioTracedVoice& Voice, FVoiceTrace& State)
	{
		const FVector3 ToVoice = Voice.Position - Trace.Listener;
		const float Distance = Math::Length(ToVoice);
		if (Distance < 0.25f)
		{
			State.TargetGain = 1.0f;
			State.TargetCutoff = 0.0f;
			State.bTargetRedirected = false;
			return;
		}

		const FVector3 Direction = ToVoice / Distance;
		const float Clearance = Math::Min(Voice.SourceRadius + kEndClearance, Distance * 0.45f);
		const FVector3 Start = Trace.Listener + Direction * kEndClearance;
		const FVector3 End = Voice.Position - Direction * Clearance;

		TVector<SRayResult> Hits;
		SRayCastSettings Center;
		InitRay(Center, Trace, Start, End, Voice.EmitterEntity);
		Trace.Scene->CastRayAll(Center, Hits);
		--Trace.Budget;

		// The voice's own occlusion setting is what a plain wall lets through, and a wall's material makes it thinner or thicker.
		uint32 Walls = 0;
		float ThroughGain = 1.0f;
		for (const SRayResult& Hit : Hits)
		{
			if (Walls >= kMaxWalls)
			{
				break;
			}
			++Walls;
			const float Loss = SurfaceOf(Hit.Entity, *Trace.Settings).TransmissionLoss;
			ThroughGain *= Voice.Occlusion.VolumeAttenuation * AudioDsp::DecibelsToGain(kPlainWallLoss - Loss);
		}
		ThroughGain = Math::Clamp(ThroughGain, 0.0f, 1.0f);

		if (Walls == 0)
		{
			State.TargetGain = 1.0f;
			State.TargetCutoff = 0.0f;
			State.bTargetRedirected = false;
			return;
		}

		// A wall that only clips part of a wide source lets the rest through, so four offset rays measure how much is hidden.
		const FVector3 Side = AnyPerpendicular(Direction);
		const FVector3 Lift = Math::Cross(Direction, Side);
		const float Radius = Math::Max(Voice.SourceRadius, kMinOffsetRadius);
		const FVector3 Offsets[4] = { Side * Radius, -Side * Radius, Lift * Radius, -Lift * Radius };

		uint32 Clear = 0;
		for (const FVector3& Offset : Offsets)
		{
			SRayCastSettings Ray;
			InitRay(Ray, Trace, Start, End + Offset, Voice.EmitterEntity);
			Clear += Trace.Scene->CastRayAny(Ray) ? 0u : 1u;
		}
		Trace.Budget -= Math::Min(Trace.Budget, 4u);

		const float Visible = (float)Clear / 5.0f;

		const float ThroughCutoff = Voice.Occlusion.LowPassFrequency * Math::Pow(kCutoffPerExtraWall, (float)(Walls - 1));

		float Gain = Math::Lerp(ThroughGain, 1.0f, Visible);
		float Cutoff = GlideLog(ThroughCutoff, kOpenCutoff, Visible);
		bool bRedirected = false;
		FVector3 Apparent = Voice.Position;
		float Path = Distance;

		// Fully hidden voices look for an opening the listener can see that also sees the voice, and are heard from there.
		if (Clear == 0 && ProbeSamples >= ProbeDirections / 2)
		{
			struct FCandidate
			{
				FVector3 Point;
				float Path;
				float Rank;
				FVector3 SeenFrom;
			};
			FCandidate Best[kDiffractionCandidates];
			uint32 BestCount = 0;

			float Blocker = Distance;
			for (const SRayResult& Hit : Hits)
			{
				Blocker = Math::Min(Blocker, kEndClearance + Hit.Distance);
			}

			for (uint32 o = 0; o < OpeningCount; ++o)
			{
				const FOpening& Opening = Openings[o];
				if (Math::Distance(Opening.SeenFrom, Trace.Listener) > kOpeningKeepDistance)
				{
					continue;
				}

				const FVector3 Point = Opening.Point;
				const float Length = Math::Distance(Trace.Listener, Point) + Math::Distance(Point, Voice.Position);
				if (Length > Distance * 3.0f)
				{
					continue;
				}

				const bool bPastBlocker = Math::Dot(Point - Trace.Listener, Direction) > Blocker;
				const float Rank = Length + (bPastBlocker ? 0.0f : kSameSidePenalty);

				uint32 Slot = BestCount;
				if (BestCount == kDiffractionCandidates)
				{
					Slot = 0;
					for (uint32 c = 1; c < kDiffractionCandidates; ++c)
					{
						Slot = Best[c].Rank > Best[Slot].Rank ? c : Slot;
					}
					if (Best[Slot].Rank <= Rank)
					{
						continue;
					}
				}
				else
				{
					++BestCount;
				}
				Best[Slot] = FCandidate{ Point, Length, Rank, Opening.SeenFrom };
			}

			for (uint32 c = 1; c < BestCount; ++c)
			{
				for (uint32 k = c; k > 0 && Best[k].Rank < Best[k - 1].Rank; --k)
				{
					const FCandidate Swap = Best[k];
					Best[k] = Best[k - 1];
					Best[k - 1] = Swap;
				}
			}

			for (uint32 c = 0; c < BestCount && Trace.Budget > 0; ++c)
			{
				const FVector3 ToSource = Voice.Position - Best[c].Point;
				const float Leg = Math::Length(ToSource);
				if (Leg < 1e-3f)
				{
					continue;
				}

				SRayCastSettings Ray;
				InitRay(Ray, Trace, Best[c].Point, Voice.Position - ToSource / Leg * Clearance, Voice.EmitterEntity);
				--Trace.Budget;
				if (Trace.Scene->CastRayAny(Ray))
				{
					continue;
				}

				if (Math::Distance(Best[c].SeenFrom, Trace.Listener) > kOpeningRecheckDistance && Trace.Budget > 0)
				{
					SRayCastSettings Back;
					InitRay(Back, Trace, Trace.Listener, Best[c].Point, Voice.EmitterEntity);
					--Trace.Budget;
					if (Trace.Scene->CastRayAny(Back))
					{
						continue;
					}
				}

				const FVector3 FirstLeg = Math::Normalize(Best[c].Point - Trace.Listener);
				const float Bend = Math::Acos(Math::Clamp(Math::Dot(FirstLeg, ToSource / Leg), -1.0f, 1.0f));
				const float BendGain = 1.0f / (1.0f + kBendGainSlope * Bend);
				if (BendGain > Gain)
				{
					Gain = BendGain;
					Cutoff = GlideLog(kOpenCutoff, kBendCutoffFloor, Math::Clamp(Bend / Math::Pi<float>(), 0.0f, 1.0f));
					bRedirected = true;
					Apparent = Best[c].Point;
					Path = Best[c].Path;
				}
				break;
			}
		}

		State.TargetGain = Gain;
		State.TargetCutoff = Cutoff >= kOpenCutoff * 0.98f ? 0.0f : Cutoff;
		State.bTargetRedirected = bRedirected;
		State.TargetApparent = Apparent;
		State.TargetPath = Path;
	}

	void CAcousticsSubsystem::GlideVoice(const FAudioTracedVoice& Voice, const FVector3& Listener, FVoiceTrace& State, float DeltaTime)
	{
		const float K = Voice.Occlusion.InterpTime > 0.0f ? 1.0f - Math::Exp(-DeltaTime / Voice.Occlusion.InterpTime) : 1.0f;

		State.Gain = Math::Lerp(State.Gain, State.TargetGain, K);
		const float CurrentCutoff = State.Cutoff > 0.0f ? State.Cutoff : kOpenCutoff;
		const float TargetCutoff = State.TargetCutoff > 0.0f ? State.TargetCutoff : kOpenCutoff;
		const float Cutoff = GlideLog(CurrentCutoff, TargetCutoff, K);
		State.Cutoff = Cutoff >= kOpenCutoff * 0.98f ? 0.0f : Cutoff;

		// The apparent source walks from the voice to the opening and back, so a redirect never jumps across the field.
		const float Direct = Math::Distance(Listener, Voice.Position);
		if (State.bTargetRedirected && !State.bRedirected)
		{
			State.Apparent = Voice.Position;
			State.Path = Direct;
			State.bRedirected = true;
		}

		const FVector3 GoalApparent = State.bTargetRedirected ? State.TargetApparent : Voice.Position;
		State.Apparent = Math::Lerp(State.Apparent, GoalApparent, K);
		State.Path = Math::Lerp(State.Path, State.bTargetRedirected ? State.TargetPath : Direct, K);
		if (!State.bTargetRedirected && Math::Distance(State.Apparent, Voice.Position) < 0.05f)
		{
			State.bRedirected = false;
		}

		FAudioPropagation& Propagation = State.Current;
		Propagation.DirectGain = State.Gain;
		Propagation.CutoffHz = State.Cutoff;
		Propagation.ReverbScale = Math::Sqrt(Math::Max(State.Gain, 0.0f));
		Propagation.bRedirected = State.bRedirected;
		Propagation.ApparentPosition = State.Apparent;
		Propagation.PathLength = State.Path;
	}

	bool CAcousticsSubsystem::GetVoicePropagation(SAudioHandle Handle, FAudioPropagation& OutPropagation) const
	{
		if (Handle.Index >= (uint32)VoiceStates.Num() || VoiceStates[Handle.Index].Generation != Handle.Generation)
		{
			return false;
		}
		OutPropagation = VoiceStates[Handle.Index].Current;
		return true;
	}

	void CAcousticsSubsystem::PublishToDevice()
	{
		const bool bRoomChanged = !bWasActive
			|| Math::Abs(Room.DecayTime - Published.DecayTime) > 0.01f
			|| Math::Abs(Room.WetLevel - Published.WetLevel) > 0.002f
			|| Math::Abs(Room.PreDelay - Published.PreDelay) > 0.0005f
			|| Math::Abs(Room.HFDecayRatio - Published.HFDecayRatio) > 0.005f
			|| Math::Abs(Room.EarlyLevel - Published.EarlyLevel) > 0.005f
			|| Math::Abs(Room.Size - Published.Size) > 0.01f
			|| Room.NumTaps != Published.NumTaps
			|| (Room.NumTaps > 0 && Math::Abs(Room.Taps[0].Delay - Published.Taps[0].Delay) > 0.0002f);
		if (bRoomChanged)
		{
			Audio::Context().SetReverbParams(Room);
			Published = Room;
		}
		bWasActive = true;

		for (const FAudioTracedVoice& Voice : Voices)
		{
			FVoiceTrace& State = VoiceStates[Voice.Handle.Index];
			if (!State.bSent || !SamePropagation(State.Current, State.Sent))
			{
				Audio::Context().SetPropagation(Voice.Handle, State.Current);
				State.Sent = State.Current;
				State.bSent = true;
			}
		}
	}

	void CAcousticsSubsystem::OnUpdate(float DeltaTime)
	{
		LUMINA_PROFILE_SECTION("Acoustics::Update");

		RaysLastTick = 0;
		CWorld* World = GetWorld();
		const CAudioSettings* Settings = GetDefault<CAudioSettings>();
		if (World == nullptr || Settings == nullptr || !Audio::HasDevice() || !Audio::Context().IsOwnerAudible(World->GetAudioOwner()))
		{
			bWasActive = false;
			return;
		}

		FVector3 Listener;
		FQuat ListenerRotation;
		if (!Audio::Context().GetListenerPose(0, Listener, ListenerRotation))
		{
			return;
		}

		Audio::Context().GatherTracedVoices(World->GetAudioOwner(), Voices);
		Simulate(*Settings, Listener, Voices, DeltaTime);
		PublishToDevice();

		if (Settings->bDrawAcoustics)
		{
			DrawDebug(Listener);
		}
	}

	void CAcousticsSubsystem::Simulate(const CAudioSettings& Settings, const FVector3& Listener, const TVector<FAudioTracedVoice>& InVoices, float DeltaTime)
	{
		CWorld* World = GetWorld();

		FTraceContext Trace;
		Trace.Scene = World != nullptr ? World->GetPhysicsScene() : nullptr;
		Trace.Settings = &Settings;
		Trace.Listener = Listener;
		Trace.Budget = Trace.Scene != nullptr ? Settings.AcousticRaysPerTick : 0;
		const uint32 StartBudget = Trace.Budget;

		// The probe also finds the openings occluded voices bend through, so it runs for either feature.
		if ((Settings.bTracedReverb || Settings.bOcclusionEnabled) && Trace.Scene != nullptr)
		{
			RunProbe(Trace, Math::Min(kProbeRaysPerTick, Trace.Budget / 2));
		}

		UpdateRoom(Settings, Listener, DeltaTime);

		{
			LUMINA_PROFILE_SECTION("Acoustics::Voices");

			const bool bTrace = Settings.bOcclusionEnabled && Trace.Scene != nullptr;
			const uint32 Count = (uint32)InVoices.Num();
			for (uint32 n = 0; n < Count; ++n)
			{
				const FAudioTracedVoice& Voice = InVoices[(VoiceCursor + n) % Count];
				if ((uint32)VoiceStates.Num() <= Voice.Handle.Index)
				{
					VoiceStates.SetNum(Voice.Handle.Index + 1);
				}

				FVoiceTrace& State = VoiceStates[Voice.Handle.Index];
				if (State.Generation != Voice.Handle.Generation)
				{
					State = FVoiceTrace();
					State.Generation = Voice.Handle.Generation;
				}

				State.Timer -= DeltaTime;
				if (!bTrace)
				{
					State.TargetGain = 1.0f;
					State.TargetCutoff = 0.0f;
					State.bTargetRedirected = false;
				}
				else if (State.Timer <= 0.0f && Trace.Budget >= kRaysPerVoice && Math::Distance(Voice.Position, Listener) <= Voice.MaxDistance * 1.1f)
				{
					TraceVoice(Trace, Voice, State);
					State.Timer = Voice.Occlusion.TraceInterval;
				}

				GlideVoice(Voice, Listener, State, DeltaTime);
			}
			VoiceCursor = Count > 0 ? (VoiceCursor + 1) % Count : 0;
		}

		RaysLastTick = StartBudget - Trace.Budget;
	}

	void CAcousticsSubsystem::DrawDebug(const FVector3& Listener) const
	{
		CDebugSubsystem* Debug = GetWorld()->GetDebug();
		if (Debug == nullptr)
		{
			return;
		}

		const FVector4 Readout(0.85f, 1.0f, 0.85f, 1.0f);
		Debug->DrawText(Format("Room  decay {:.2f} s  hf {:.2f}  size {:.2f}  wet {:.2f}  open {:.2f}  taps {}", Published.DecayTime, Published.HFDecayRatio, Published.Size, Published.WetLevel, Openness, Published.NumTaps), Readout);

		const FVector4 Open(0.3f, 0.6f, 1.0f, 0.35f);
		const FVector4 Wall(1.0f, 0.75f, 0.2f, 0.8f);
		for (const FProbeSample& Sample : Probe)
		{
			if (Sample.bValid)
			{
				Debug->DrawLine(Listener, Listener + Sample.Direction * Math::Min(Sample.Distance, 6.0f), Sample.bEscaped ? Open : Wall, 1.0f, 0.0f, false);
			}
		}

		for (uint32 i = 0; i < Published.NumTaps; ++i)
		{
			const FAudioReflectionTap& Tap = Published.Taps[i];
			const float Reach = Tap.Delay * AudioDsp::kSpeedOfSound * 0.5f;
			Debug->DrawSphere(Listener + Tap.Direction * Reach, 0.15f, FVector4(0.2f, 1.0f, 0.4f, 1.0f), 1.0f, 0.0f, false);
		}

		for (const FAudioTracedVoice& Voice : Voices)
		{
			if (Voice.Handle.Index >= (uint32)VoiceStates.Num())
			{
				continue;
			}
			const FVoiceTrace& State = VoiceStates[Voice.Handle.Index];
			const FVector4 Color = FVector4(1.0f - State.Gain, State.Gain, 0.2f, 1.0f);
			Debug->DrawWorldText(Format("{:.0f} dB  {:.0f} Hz{}", AudioDsp::GainToDecibels(State.Gain), State.Cutoff > 0.0f ? State.Cutoff : 20000.0f, State.bRedirected ? "  via opening" : ""), Voice.Position + FVector3(0.0f, 0.4f, 0.0f), Color, 0.8f, true);
			if (State.bRedirected)
			{
				Debug->DrawLine(Listener, State.Apparent, Color, 2.0f, 0.0f, false);
				Debug->DrawLine(State.Apparent, Voice.Position, Color, 2.0f, 0.0f, false);
			}
			else
			{
				Debug->DrawLine(Listener, Voice.Position, Color, 2.0f, 0.0f, false);
			}
		}
	}
}
