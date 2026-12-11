#pragma once

#include "Audio/AudioReverb.h"
#include "Audio/AudioTypes.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "AcousticsSubsystem.generated.h"

namespace Lumina
{
	struct FAcousticSurface;
	struct SRayCastSettings;
	class CAudioSettings;

	namespace Physics
	{
		class IPhysicsQueries;
	}

	// Traces the world for sound, measuring the listener's room for the reverb and each voice's path through walls and doorways.
	REFLECT()
	class RUNTIME_API CAcousticsSubsystem : public CWorldSubsystem
	{
		GENERATED_BODY()

	public:

		void OnInitialize() override;
		void OnUpdate(float DeltaTime) override;
		void OnTeardown() override;

		// Reverb and voice paths matter in the editor too, which is always paused.
		bool UpdatesWhilePaused() const override { return true; }

		// Traces one tick for a listener and its voices without touching the audio device, so OnUpdate and tests share it.
		void Simulate(const CAudioSettings& Settings, const FVector3& Listener, const TVector<FAudioTracedVoice>& InVoices, float DeltaTime);

		// The reverb the trace and any reverb volumes have settled on.
		const FAudioReverbParams& GetRoomReverb() const { return Room; }

		// The path a traced voice is heard along, or false when the voice has not been traced.
		bool GetVoicePropagation(SAudioHandle Handle, FAudioPropagation& OutPropagation) const;

		// Fraction of probe rays that found no surface, 1 under open sky.
		FUNCTION()
		float GetOpenness() const { return Openness; }

		FUNCTION()
		uint32 GetRaysLastTick() const { return RaysLastTick; }

		static constexpr uint32 ProbeDirections = 64;
		static constexpr uint32 NumBands = 3;
		static constexpr uint32 MaxOpenings = 96;

	private:

		struct FProbeSample
		{
			FVector3 Direction = FVector3(0.0f, 1.0f, 0.0f);
			float    Distance = 0.0f;
			float    Incidence = 1.0f;
			float    Absorption[NumBands] = {};
			bool     bEscaped = true;
			bool     bValid = false;
		};

		// A point the listener could see when it was probed, kept as a place sound may bend through.
		struct FOpening
		{
			FVector3 Point = FVector3(0.0f);
			FVector3 SeenFrom = FVector3(0.0f);
		};

		struct FVoiceTrace
		{
			uint32   Generation = 0;
			float    Timer = 0.0f;
			float    TargetGain = 1.0f;
			float    TargetCutoff = 0.0f;
			bool     bTargetRedirected = false;
			FVector3 TargetApparent = FVector3(0.0f);
			float    TargetPath = 0.0f;
			float    Gain = 1.0f;
			float    Cutoff = 0.0f;
			FVector3 Apparent = FVector3(0.0f);
			float    Path = 0.0f;
			bool     bRedirected = false;
			FAudioPropagation Current;
			FAudioPropagation Sent;
			bool     bSent = false;
		};

		struct FTraceContext
		{
			Physics::IPhysicsQueries* Scene = nullptr;
			const CAudioSettings* Settings = nullptr;
			FVector3 Listener = FVector3(0.0f);
			uint32 Budget = 0;
		};

		void RunProbe(FTraceContext& Trace, uint32 Rays);
		void UpdateRoom(const CAudioSettings& Settings, const FVector3& Listener, float DeltaTime);
		void TraceVoice(FTraceContext& Trace, const FAudioTracedVoice& Voice, FVoiceTrace& State);
		void GlideVoice(const FAudioTracedVoice& Voice, const FVector3& Listener, FVoiceTrace& State, float DeltaTime);
		void PublishToDevice();
		void DrawDebug(const FVector3& Listener) const;

		FAcousticSurface SurfaceOf(uint32 Entity, const CAudioSettings& Settings) const;
		void InitRay(SRayCastSettings& Ray, const FTraceContext& Trace, const FVector3& Start, const FVector3& End, uint32 IgnoredEntity) const;

		FVector3 SweepDirection(uint32 Index) const;
		void RecordOpening(const FVector3& Listener, const FVector3& Point);

		FVector3 BaseDirections[ProbeDirections];
		FProbeSample Probe[ProbeDirections];
		uint32 ProbeCursor = 0;
		uint32 ProbeSamples = 0;
		uint32 ProbeSweep = 0;

		FOpening Openings[MaxOpenings];
		uint32 OpeningCount = 0;
		uint32 OpeningCursor = 0;

		TVector<FAudioTracedVoice> Voices;
		TVector<FVoiceTrace> VoiceStates;
		uint32 VoiceCursor = 0;

		FAudioReverbParams Room;
		FAudioReverbParams Published;
		bool  bRoomPrimed = false;
		float Openness = 1.0f;
		uint32 RaysLastTick = 0;
		bool bWasActive = false;
	};
}
