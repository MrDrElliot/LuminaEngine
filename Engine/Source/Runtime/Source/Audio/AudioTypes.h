#pragma once

#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "Platform/GenericPlatform.h"
#include "AudioTypes.generated.h"

namespace Lumina
{
	// The audio pump decodes from these bytes, so they must stay alive for the duration of playback via TSharedPtr.
	struct FAudioData
	{
		TVector<uint8> Bytes;
	};

	/** Mix group a voice routes through. Every bus feeds Master, so Master's volume scales everything. */
	REFLECT()
	enum class EAudioBus : uint8
	{
		Master,
		Music,
		SFX,
		UI,
		Voice,
		Ambient,
	};

	inline constexpr uint32 NumAudioBuses = 6;

	RUNTIME_API const char* ToString(EAudioBus Bus);

	/** Distance falloff curve applied to a spatialized voice between MinDistance and MaxDistance. */
	REFLECT()
	enum class EAudioAttenuationModel : uint8
	{
		/** No distance falloff; the voice plays at full gain anywhere in the world. */
		None,

		/** 1/d falloff. Physically correct, the default for point sources. */
		Inverse,

		/** Straight ramp from full gain to silence. Predictable, good for gameplay-critical cues. */
		Linear,

		/** Steep power curve; falls off faster than inverse near the source. */
		Exponential,
	};

	// How spatialized voices reach the ears.
	REFLECT()
	enum class EAudioOutputMode : uint8
	{
		// Panned across the output speakers, stereo or surround.
		Speakers,
		// Rendered binaurally through a head model, for headphones.
		Headphones,
	};

	// Interpolator used when a voice plays at a rate other than the device's.
	REFLECT()
	enum class EAudioResamplerQuality : uint8
	{
		// Two point. Cheapest, dulls and aliases the top octave.
		Linear,
		// Four point Catmull-Rom.
		Cubic,
		// Sixteen tap Kaiser windowed sinc with anti-aliasing when pitched up.
		Sinc,
	};

	/** Whether a voice's position is world space or relative to the listener. */
	REFLECT()
	enum class EAudioPositioning : uint8
	{
		Absolute,
		Relative,
	};

	/** 3D falloff, cone and doppler behavior for a single voice. */
	REFLECT()
	struct RUNTIME_API SAudioAttenuation
	{
		GENERATED_BODY()

		PROPERTY(Editable, Category = "Attenuation")
		EAudioAttenuationModel Model = EAudioAttenuationModel::Inverse;

		/** Distance (meters) the voice stays at full gain within. */
		PROPERTY(Editable, Category = "Attenuation", ClampMin = 0.0f)
		float MinDistance = 1.0f;

		/** Distance (meters) the falloff curve reaches its minimum gain at. */
		PROPERTY(Editable, Category = "Attenuation", ClampMin = 0.0f)
		float MaxDistance = 50.0f;

		/** Falloff steepness past MinDistance. Higher = quieter sooner. */
		PROPERTY(Editable, Category = "Attenuation", ClampMin = 0.0f)
		float Rolloff = 1.0f;

		/** Gain floor; keeps distant voices audible when > 0. */
		PROPERTY(Editable, Category = "Attenuation", ClampMin = 0.0f, ClampMax = 1.0f)
		float MinGain = 0.0f;

		PROPERTY(Editable, Category = "Attenuation", ClampMin = 0.0f, ClampMax = 1.0f)
		float MaxGain = 1.0f;

		/** Degrees. The voice plays at full gain inside this cone around its forward axis. */
		PROPERTY(Editable, Category = "Cone", ClampMin = 0.0f, ClampMax = 360.0f)
		float ConeInnerAngle = 360.0f;

		/** Degrees. Gain ramps from full to ConeOuterGain between the inner and outer angle. */
		PROPERTY(Editable, Category = "Cone", ClampMin = 0.0f, ClampMax = 360.0f)
		float ConeOuterAngle = 360.0f;

		PROPERTY(Editable, Category = "Cone", ClampMin = 0.0f, ClampMax = 1.0f)
		float ConeOuterGain = 0.0f;

		/** Pitch shift from relative listener/emitter motion. 0 disables doppler. */
		PROPERTY(Editable, Category = "Attenuation", ClampMin = 0.0f, ClampMax = 10.0f)
		float DopplerFactor = 1.0f;

		/** How much the listener's facing attenuates the voice. 0 = ignore facing. */
		PROPERTY(Editable, Category = "Attenuation", ClampMin = 0.0f, ClampMax = 1.0f)
		float DirectionalFactor = 0.0f;

		/** Stereo pan applied after spatialization. -1 = hard left, +1 = hard right. */
		PROPERTY(Editable, Category = "Attenuation", ClampMin = -1.0f, ClampMax = 1.0f)
		float Pan = 0.0f;

		PROPERTY(Editable, Category = "Attenuation")
		EAudioPositioning Positioning = EAudioPositioning::Absolute;

		// Meters. A source this wide spreads across the listener as they come within it, instead of collapsing to a point.
		PROPERTY(Editable, Category = "Spatialization", ClampMin = 0.0f)
		float SourceRadius = 0.0f;

		// Degrees of extra width at any distance, for sources such as rain or a crowd that never sound like a point.
		PROPERTY(Editable, Category = "Spatialization", ClampMin = 0.0f, ClampMax = 360.0f)
		float Spread = 0.0f;

		// Degrees between the left and right channels of a spatialized stereo sound.
		PROPERTY(Editable, Category = "Spatialization", ClampMin = 0.0f, ClampMax = 180.0f)
		float StereoSpread = 60.0f;

		// How strongly distance dulls the high frequencies. 1 is air at room conditions, 0 turns it off.
		PROPERTY(Editable, Category = "Spatialization", ClampMin = 0.0f, ClampMax = 10.0f)
		float AirAbsorption = 1.0f;

		// Scales this voice's send into the room reverb, on top of its bus send.
		PROPERTY(Editable, Category = "Spatialization", ClampMin = 0.0f, ClampMax = 4.0f)
		float ReverbSend = 1.0f;
	};

	/** How the acoustics subsystem traces a spatialized voice through the world's geometry. */
	REFLECT()
	struct RUNTIME_API SAudioOcclusion
	{
		GENERATED_BODY()

		/** Trace the paths from the listener to this voice, muffling it through walls and bending it around openings. */
		PROPERTY(Editable, Category = "Occlusion")
		bool bEnabled = true;

		/** Low-pass cutoff (Hz) after passing through one wall. Each further wall lowers it again. */
		PROPERTY(Editable, Category = "Occlusion", ClampMin = 80.0f, ClampMax = 22000.0f)
		float LowPassFrequency = 900.0f;

		/** Gain kept after passing through one wall. */
		PROPERTY(Editable, Category = "Occlusion", ClampMin = 0.0f, ClampMax = 1.0f)
		float VolumeAttenuation = 0.3f;

		/** Seconds to blend fully between occluded and unoccluded. Keeps the filter from popping. */
		PROPERTY(Editable, Category = "Occlusion", ClampMin = 0.0f)
		float InterpTime = 0.25f;

		/** Seconds between trace refreshes. Traces are staggered across voices. */
		PROPERTY(Editable, Category = "Occlusion", ClampMin = 0.0f)
		float TraceInterval = 0.1f;
	};

	/** Identifies one playing voice. Index is the context's voice slot, Generation disambiguates reuse. */
	REFLECT()
	struct SAudioHandle
	{
		GENERATED_BODY()

		PROPERTY(Hidden)
		uint32 Generation = 0;

		PROPERTY(Hidden)
		uint32 Index      = 0;

		constexpr bool IsValid() const { return Generation != 0; }

		constexpr bool operator==(const SAudioHandle& Other) const
		{
			return Generation == Other.Generation && Index == Other.Index;
		}

		constexpr bool operator!=(const SAudioHandle& Other) const
		{
			return !(*this == Other);
		}

		static constexpr SAudioHandle Invalid() { return SAudioHandle{}; }
	};

	/** Published per voice slot so the game thread can query a voice without touching the mixer. */
	REFLECT()
	enum class EAudioVoiceState : uint8
	{
		Free,
		Playing,
		Paused,
	};

	/** Everything needed to start a voice. Passed by value into the pump's pending-play queue. */
	REFLECT()
	struct SAudioPlayParams
	{
		GENERATED_BODY()

		PROPERTY(Hidden)
		float Volume = 1.0f;
		PROPERTY(Hidden)
		float Pitch = 1.0f;
		PROPERTY(Hidden)
		bool bLooping = false;
		PROPERTY(Hidden)
		bool bSpatialized = false;
		PROPERTY(Hidden)
		bool bStartPaused = false;

		PROPERTY(Hidden)
		FVector3 Position = FVector3(0.0f);
		PROPERTY(Hidden)
		FVector3 Velocity = FVector3(0.0f);
		PROPERTY(Hidden)
		FVector3 Direction = FVector3(0.0f, 0.0f, 1.0f);

		PROPERTY(Hidden)
		EAudioBus Bus = EAudioBus::SFX;
		PROPERTY(Hidden)
		SAudioAttenuation Attenuation;

		/** Voices are evicted lowest-priority-first when every slot is taken. */
		PROPERTY(Hidden)
		uint8 Priority = 128;

		/** PCM frame to begin playback at. */
		PROPERTY(Hidden)
		uint64 StartFrame = 0;

		PROPERTY(Hidden)
		float FadeInSeconds = 0.0f;

		/** Delays the voice without occupying the mixer, e.g. for scheduled one-shots. */
		PROPERTY(Hidden)
		float StartDelaySeconds = 0.0f;

		PROPERTY(Hidden)
		SAudioOcclusion Occlusion;

		// The entity making the sound, which the acoustics trace looks past so a voice is never muffled by its own body.
		PROPERTY(Hidden)
		uint32 EmitterEntity = Constants::kIndexNoneU32;
	};

	enum class EAudioCommandType : uint8
	{
		StopSound,
		StopAll,
		SetVolume,
		SetPitch,
		SetLooping,
		SetPosition,
		SetVelocity,
		SetDirection,
		SetAttenuation,
		SetMinMaxDistance,
		SetPan,
		SetPaused,
		SetPropagation,
		SetLowPassCutoff,
		SetHighPassCutoff,
		FadeTo,
		SeekToFrame,
		SetBus,
		SetPriority,
		UpdateListener,
		SetListenerEnabled,
	};

	// What the acoustics trace found between the listener and one voice.
	struct FAudioPropagation
	{
		float DirectGain = 1.0f;
		// Zero leaves the direct path unfiltered.
		float CutoffHz = 0.0f;
		float ReverbScale = 1.0f;
		// A voice heard round an opening plays from ApparentPosition, PathLength away, instead of from itself.
		bool     bRedirected = false;
		FVector3 ApparentPosition = FVector3(0.0f);
		float    PathLength = 0.0f;
	};

	// A live spatialized voice the acoustics trace is asked to follow.
	struct FAudioTracedVoice
	{
		SAudioHandle    Handle;
		uint64          Owner = 0;
		FVector3        Position = FVector3(0.0f);
		float           SourceRadius = 0.0f;
		float           MaxDistance = 50.0f;
		SAudioOcclusion Occlusion;
		uint32          EmitterEntity = Constants::kIndexNoneU32;
	};

	enum class EAudioStopMode : uint8
	{
		Immediate,
		AllowFadeOut,
	};
}
