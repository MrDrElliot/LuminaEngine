#pragma once

#include "AudioTypes.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Memory/SmartPtr.h"
#include "Platform/Platform.h"

namespace Lumina
{
    class FProceduralAudioStream;
    class FAudioGraphInstance;
    struct FAudioReverbParams;

	namespace Audio
	{
		RUNTIME_API void Initialize();
		RUNTIME_API void Shutdown();

		// Per-frame pump that drains queued commands and does housekeeping. Call once per frame.
		RUNTIME_API void Update();

		// Push CAudioSettings onto the live context. Safe to call before a device exists.
		RUNTIME_API void ApplySettings();
	}

	struct FAudioDeviceInfo
	{
		uint32 SampleRate = 0;
		uint32 Channels = 0;
		uint32 PeriodFrames = 0;
		uint32 ListenerCount = 0;
	};

	// Thread-safe; commands queue and are drained by a per-frame pump job on the task pool.
	class RUNTIME_API IAudioContext
	{
	public:

		virtual ~IAudioContext() = default;

		// Drain queued audio commands + housekeeping (kicked once per frame). Default no-op.
		virtual void Update() {}

		// The shared bytes stay alive for the voice's lifetime, so the caller's asset can be unloaded mid-playback.
		NODISCARD virtual SAudioHandle PlayAudio(const TSharedPtr<FAudioData>& Data, const SAudioPlayParams& Params) = 0;

		// Loose-file playback (VFS path). Reads on the pump, so a large file briefly occupies a worker.
		NODISCARD virtual SAudioHandle PlayFile(FStringView File, const SAudioPlayParams& Params) = 0;

		NODISCARD virtual SAudioHandle PlayProceduralStream(TSharedPtr<FProceduralAudioStream> Stream, const SAudioPlayParams& Params) = 0;

		// Renders a compiled audio graph in the mixer, pulled on the device thread.
		NODISCARD virtual SAudioHandle PlayAudioGraph(TSharedPtr<FAudioGraphInstance> Instance, const SAudioPlayParams& Params) = 0;

		//~ Parameters on a graph voice addressed by its handle, so a one shot needs no held instance.
		virtual bool SetGraphFloatParameter(SAudioHandle Handle, const FName& Name, float Value) = 0;
		virtual bool SetGraphIntParameter(SAudioHandle Handle, const FName& Name, int32 Value) = 0;
		virtual bool SetGraphBoolParameter(SAudioHandle Handle, const FName& Name, bool Value) = 0;
		virtual bool TriggerGraphParameter(SAudioHandle Handle, const FName& Name) = 0;

		NODISCARD virtual float GetGraphFloatOutput(SAudioHandle Handle, const FName& Name) const = 0;

		// Monotonic count of times a graph raised the named trigger output. Compare against a previous read.
		NODISCARD virtual uint32 GetGraphTriggerOutputCount(SAudioHandle Handle, const FName& Name) const = 0;

		virtual void StopSound(SAudioHandle Handle, EAudioStopMode Mode = EAudioStopMode::Immediate, float FadeSeconds = 0.5f) = 0;
		virtual void StopAllSounds(EAudioStopMode Mode = EAudioStopMode::Immediate, float FadeSeconds = 0.5f) = 0;

		virtual void SetVolume(SAudioHandle Handle, float Volume) = 0;
		virtual void SetPitch(SAudioHandle Handle, float Pitch) = 0;
		virtual void SetLooping(SAudioHandle Handle, bool bLooping) = 0;
		virtual void SetPosition(SAudioHandle Handle, FVector3 Position) = 0;
		virtual void SetVelocity(SAudioHandle Handle, FVector3 Velocity) = 0;
		virtual void SetDirection(SAudioHandle Handle, FVector3 Direction) = 0;
		virtual void SetAttenuation(SAudioHandle Handle, const SAudioAttenuation& Attenuation) = 0;
		virtual void SetMinMaxDistance(SAudioHandle Handle, float MinDistance, float MaxDistance) = 0;
		virtual void SetPan(SAudioHandle Handle, float Pan) = 0;
		virtual void SetPaused(SAudioHandle Handle, bool bPaused) = 0;
		virtual void SetBus(SAudioHandle Handle, EAudioBus Bus) = 0;
		virtual void SetPriority(SAudioHandle Handle, uint8 Priority) = 0;

		// What the acoustics trace found between the listener and the voice; the mixer glides to it.
		virtual void SetPropagation(SAudioHandle Handle, const FAudioPropagation& Propagation) = 0;

		// For non-occlusion effects such as underwater, and 0 bypasses the filter.
		virtual void SetLowPassCutoff(SAudioHandle Handle, float CutoffHz) = 0;

		// Thins out the low end, for small radios, phones and intercoms; 0 bypasses the filter.
		virtual void SetHighPassCutoff(SAudioHandle Handle, float CutoffHz) = 0;

		// Ramps the voice's volume to Volume over Seconds, the same volume SetVolume sets, which a later SetVolume overrides.
		virtual void FadeTo(SAudioHandle Handle, float Volume, float Seconds) = 0;

		// Seeks a playing (non-procedural) sound to the given PCM frame.
		virtual void SeekToFrame(SAudioHandle Handle, uint64 Frame) = 0;

		NODISCARD virtual EAudioVoiceState GetVoiceState(SAudioHandle Handle) const = 0;
		NODISCARD virtual uint64 GetPlaybackFrame(SAudioHandle Handle) const = 0;
		NODISCARD virtual uint32 GetActiveVoiceCount() const = 0;
		NODISCARD virtual uint32 GetMaxVoiceCount() const = 0;
		NODISCARD virtual uint64 GetDroppedVoiceCount() const = 0;

		NODISCARD bool IsPlaying(SAudioHandle Handle) const { return GetVoiceState(Handle) == EAudioVoiceState::Playing; }

		virtual void UpdateListener(uint32 ListenerIndex, FVector3 Position, FQuat Rotation, FVector3 Velocity) = 0;
		virtual void SetListenerEnabled(uint32 ListenerIndex, bool bEnabled) = 0;
		NODISCARD virtual uint32 GetListenerCount() const = 0;

		virtual void SetBusVolume(EAudioBus Bus, float Volume) = 0;
		NODISCARD virtual float GetBusVolume(EAudioBus Bus) const = 0;
		virtual void SetBusMuted(EAudioBus Bus, bool bMuted) = 0;
		NODISCARD virtual bool IsBusMuted(EAudioBus Bus) const = 0;
		virtual void SetBusPitch(EAudioBus Bus, float Pitch) = 0;

		// Voices started and listener moves made from now on belong to Owner, which is how one world's audio is told apart from another's. Zero is nobody's.
		virtual void SetVoiceOwner(uint64 Owner) = 0;

		// Only Owner's voices and nobody's are heard and only they move the listener; the rest keep playing silently so they are in step when heard again. Zero hears everyone.
		virtual void SetAudibleOwner(uint64 Owner) = 0;
		NODISCARD virtual bool IsOwnerAudible(uint64 Owner) const = 0;

		// Everything on the bus is heard without what lies above this many hertz, and the master bus muffles them all.
		virtual void SetBusLowPass(EAudioBus Bus, float CutoffHz) = 0;

		// 0 disables the bus's wet branch. The reverb network is built on first use.
		virtual void SetBusReverbSend(EAudioBus Bus, float SendLevel) = 0;
		NODISCARD virtual float GetBusReverbSend(EAudioBus Bus) const = 0;

		virtual void SetReverbParams(const FAudioReverbParams& Params) = 0;
		NODISCARD virtual FAudioReverbParams GetReverbParams() const = 0;

		// Global multiplier on every voice's doppler factor. 0 disables doppler engine-wide.
		virtual void SetDopplerScale(float Scale) = 0;
		NODISCARD virtual float GetDopplerScale() const = 0;

		// Stops the output device without dropping voices; used when the app loses focus.
		virtual void SetSuspended(bool bSuspended) = 0;
		NODISCARD virtual bool IsSuspended() const = 0;

		virtual void SetMaxVoiceCount(uint32 MaxVoices) = 0;

		// Voices past this many, ranked by loudness at the listener, keep their place silently instead of rendering.
		virtual void SetMaxAudibleVoices(uint32 MaxVoices) {}
		NODISCARD virtual uint32 GetAudibleVoiceCount() const { return 0; }

		virtual void SetOutputMode(EAudioOutputMode Mode) {}
		NODISCARD virtual EAudioOutputMode GetOutputMode() const { return EAudioOutputMode::Speakers; }
		virtual void SetResamplerQuality(EAudioResamplerQuality Quality) {}
		virtual void SetDialogueDucking(float Decibels) {}

		// Every live voice of Owner that asked to be traced, and the pose last given to the listener.
		virtual void GatherTracedVoices(uint64 Owner, TVector<FAudioTracedVoice>& OutVoices) const { OutVoices.Reset(); }
		virtual bool GetListenerPose(uint32 ListenerIndex, FVector3& OutPosition, FQuat& OutRotation) const { return false; }

		// Ramp applied to volume changes on newly started voices. Kills clicks on abrupt gain edits.
		virtual void SetVolumeSmoothing(float Milliseconds) = 0;

		// Applied on the pump, so this returns before the device has actually changed, and 0 means device native.
		virtual void ApplyDeviceConfig(uint32 SampleRate, uint32 Channels, uint32 PeriodFrames) = 0;
		NODISCARD virtual FAudioDeviceInfo GetDeviceInfo() const = 0;

		// Hands the mix to the caller while the device plays silence, so a recording advances audio exactly in step with its frames.
		virtual bool BeginOfflineRender(uint32& OutSampleRate, uint32& OutChannels) { return false; }

		// Mixes the next FrameCount frames into OutInterleaved; valid only between Begin and EndOfflineRender.
		virtual uint32 RenderOffline(float* OutInterleaved, uint32 FrameCount) { return 0; }

		virtual void EndOfflineRender() {}

		// Playback starts by passing the returned stream to PlayProceduralStream.
		NODISCARD virtual TSharedPtr<FProceduralAudioStream> CreateProceduralStream(
			uint32 SampleRate, uint32 ChannelCount, uint32 BufferFrames) = 0;

		void SetMasterVolume(float Volume) { SetBusVolume(EAudioBus::Master, Volume); }
		NODISCARD float GetMasterVolume() const { return GetBusVolume(EAudioBus::Master); }

		NODISCARD SAudioHandle PlayAudio2D(const TSharedPtr<FAudioData>& Data,
			float Volume = 1.0f, float Pitch = 1.0f, bool bLooping = false, uint64 StartFrame = 0)
		{
			SAudioPlayParams Params;
			Params.Volume     = Volume;
			Params.Pitch      = Pitch;
			Params.bLooping   = bLooping;
			Params.StartFrame = StartFrame;
			return PlayAudio(Data, Params);
		}

		NODISCARD SAudioHandle PlayAudioAtLocation(const TSharedPtr<FAudioData>& Data, FVector3 Location,
			float Volume = 1.0f, float Pitch = 1.0f, float MinDistance = 1.0f, float MaxDistance = 50.0f,
			bool bLooping = false, uint64 StartFrame = 0)
		{
			SAudioPlayParams Params;
			Params.Volume                   = Volume;
			Params.Pitch                    = Pitch;
			Params.bLooping                 = bLooping;
			Params.bSpatialized             = true;
			Params.Position                 = Location;
			Params.StartFrame               = StartFrame;
			Params.Attenuation.MinDistance  = MinDistance;
			Params.Attenuation.MaxDistance  = MaxDistance;
			return PlayAudio(Data, Params);
		}

		NODISCARD SAudioHandle PlaySound2D(FStringView File, float Volume = 1.0f, float Pitch = 1.0f, bool bLooping = false)
		{
			SAudioPlayParams Params;
			Params.Volume   = Volume;
			Params.Pitch    = Pitch;
			Params.bLooping = bLooping;
			return PlayFile(File, Params);
		}

		NODISCARD SAudioHandle PlaySoundAtLocation(FStringView File, FVector3 Location,
			float Volume = 1.0f, float Pitch = 1.0f, float MinDistance = 1.0f, float MaxDistance = 50.0f, bool bLooping = false)
		{
			SAudioPlayParams Params;
			Params.Volume                   = Volume;
			Params.Pitch                    = Pitch;
			Params.bLooping                 = bLooping;
			Params.bSpatialized             = true;
			Params.Position                 = Location;
			Params.Attenuation.MinDistance  = MinDistance;
			Params.Attenuation.MaxDistance  = MaxDistance;
			return PlayFile(File, Params);
		}

		void UpdateListenerPosition(FVector3 Location, FQuat Rotation)
		{
			UpdateListener(0, Location, Rotation, FVector3(0.0f));
		}
	};
}
