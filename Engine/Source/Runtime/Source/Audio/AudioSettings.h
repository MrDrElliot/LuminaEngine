#pragma once

#include "AudioReverb.h"
#include "AudioTypes.h"
#include "Config/DeveloperSettings.h"
#include "Core/Object/ObjectMacros.h"
#include "Physics/PhysicsTypes.h"
#include "AudioSettings.generated.h"

namespace Lumina
{
	// Bus volumes are the shipped defaults, and a game's options menu writes them back through Audio::SetBusVolume.
	REFLECT(MinimalAPI, ConfigFile = "/Config/AudioSettings.json", DisplayName = "Audio", Category = "Engine")
	class CAudioSettings : public CDeveloperSettings
	{
		GENERATED_BODY()
	public:

		/** Scales every bus. */
		PROPERTY(Editable, Category = "Mix", ClampMin = 0.0f, ClampMax = 1.0f)
		float MasterVolume = 1.0f;

		PROPERTY(Editable, Category = "Mix", ClampMin = 0.0f, ClampMax = 1.0f)
		float MusicVolume = 1.0f;

		PROPERTY(Editable, Category = "Mix", ClampMin = 0.0f, ClampMax = 1.0f)
		float SFXVolume = 1.0f;

		PROPERTY(Editable, Category = "Mix", ClampMin = 0.0f, ClampMax = 1.0f)
		float UIVolume = 1.0f;

		PROPERTY(Editable, Category = "Mix", ClampMin = 0.0f, ClampMax = 1.0f)
		float VoiceVolume = 1.0f;

		PROPERTY(Editable, Category = "Mix", ClampMin = 0.0f, ClampMax = 1.0f)
		float AmbientVolume = 1.0f;

		/** Suspends the output device while the app is in the background. */
		PROPERTY(Editable, Category = "Mix")
		bool bMuteWhenUnfocused = true;

		/** Mixer sample rate. 0 uses the output device's native rate. Changing this rebuilds the device. */
		PROPERTY(Editable, Category = "Output")
		uint32 SampleRate = 48000;

		/** Mixer channel count. 0 uses the output device's native layout. */
		PROPERTY(Editable, Category = "Output")
		uint32 Channels = 0;

		/** Mixer period in frames. 0 lets the backend choose. Smaller = lower latency, more CPU. */
		PROPERTY(Editable, Category = "Output")
		uint32 PeriodFrames = 0;

		/** Hard cap on simultaneous voices. Once this is hit a new voice takes the place of the least important one, and of the quietest among equals. */
		PROPERTY(Editable, Category = "Output", ClampMin = 8, ClampMax = 256)
		uint32 MaxVoices = 128;

		/** Milliseconds of ramp applied to volume changes. Kills clicks on abrupt gain edits. */
		PROPERTY(Editable, Category = "Output", ClampMin = 0.0f, ClampMax = 200.0f)
		float VolumeSmoothingMs = 10.0f;

		/** Global doppler multiplier. 0 disables doppler engine-wide. */
		PROPERTY(Editable, Category = "Spatialization", ClampMin = 0.0f, ClampMax = 10.0f)
		float DopplerScale = 1.0f;

		// Headphones renders spatial voices binaurally; Speakers pans them across the device's layout.
		PROPERTY(Editable, Category = "Spatialization")
		EAudioOutputMode OutputMode = EAudioOutputMode::Speakers;

		PROPERTY(Editable, Category = "Output")
		EAudioResamplerQuality ResamplerQuality = EAudioResamplerQuality::Sinc;

		// Voices past this many, ranked by loudness, keep their place silently instead of rendering.
		PROPERTY(Editable, Category = "Output", ClampMin = 4, ClampMax = 256)
		uint32 MaxAudibleVoices = 64;

		// How far Music and Ambient dip while the Voice bus is speaking. 0 turns ducking off.
		PROPERTY(Editable, Category = "Mix", ClampMin = -30.0f, ClampMax = 0.0f)
		float DialogueDuckingDecibels = -6.0f;

		// When off, voices are heard straight through walls and the reverb stays at the settings below.
		PROPERTY(Editable, Category = "Acoustics")
		bool bOcclusionEnabled = true;

		// Collision layers the acoustics trace treats as solid.
		PROPERTY(Editable, Category = "Acoustics")
		ECollisionProfiles OcclusionTraceChannel = ECollisionProfiles::Static;

		// Ray budget per world tick, shared between the room probe and the voices.
		PROPERTY(Editable, Category = "Acoustics", ClampMin = 8, ClampMax = 1024)
		uint32 AcousticRaysPerTick = 96;

		// Measures the room around the listener and drives the reverb's decay and early reflections from it.
		PROPERTY(Editable, Category = "Acoustics")
		bool bTracedReverb = true;

		// How much sound a surface without an acoustic material soaks up, from 0 for a mirror to 1 for open air.
		PROPERTY(Editable, Category = "Acoustics", ClampMin = 0.01f, ClampMax = 1.0f)
		float DefaultAbsorption = 0.2f;

		// Scales the traced room's tail against the level that room would give physically, 1 being true to the room.
		PROPERTY(Editable, Category = "Acoustics", ClampMin = 0.0f, ClampMax = 4.0f)
		float TracedReverbScale = 1.0f;

		// Draws the room probe, the reflection taps and each traced voice's path.
		PROPERTY(Editable, Category = "Acoustics")
		bool bDrawAcoustics = false;

		// Seconds for the tail to fall by 60 dB when no room is traced.
		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.1f, ClampMax = 20.0f)
		float ReverbDecayTime = 1.2f;

		// High frequency decay as a fraction of the mid decay; lower sounds softer and more furnished.
		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.1f, ClampMax = 1.5f)
		float ReverbHFDecayRatio = 0.6f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 0.3f)
		float ReverbPreDelay = 0.015f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 1.0f)
		float ReverbWidth = 1.0f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 2.0f)
		float ReverbWetLevel = 0.35f;

		/** Per-bus send into the reverb return. 0 leaves the bus dry and costs nothing. */
		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 1.0f)
		float MusicReverbSend = 0.0f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 1.0f)
		float SFXReverbSend = 1.0f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 1.0f)
		float UIReverbSend = 0.0f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 1.0f)
		float VoiceReverbSend = 0.7f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 1.0f)
		float AmbientReverbSend = 0.5f;

		RUNTIME_API float GetBusVolume(EAudioBus Bus) const;
		void SetBusVolume(EAudioBus Bus, float Volume);
		float GetBusReverbSend(EAudioBus Bus) const;

		// The reverb heard when no room is traced, and the base a traced room adjusts.
		FAudioReverbParams MakeReverbParams() const;

		void PostInitSettings() override;
	};
}
