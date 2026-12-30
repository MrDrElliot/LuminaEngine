#pragma once

#include "Audio/AudioTypes.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Math/Quat/Quat.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "AudioLibrary.generated.h"

namespace Lumina
{
    class CSoundBase;

    /** Playback and mix control. There is one audio device per process, so none of this takes a world. */
    namespace Audio
    {
        //~ Playback.

        /** A non-spatialized sound such as music or a UI cue. An invalid handle means it did not start. */
        FUNCTION()
        RUNTIME_API SAudioHandle PlaySound2D(CSoundBase* Sound, float Volume = 1.0f, float Pitch = 1.0f,
            bool bLoop = false);

        /** Attenuated between MinDistance and MaxDistance around Location. */
        FUNCTION()
        RUNTIME_API SAudioHandle PlaySoundAtLocation(CSoundBase* Sound, FVector3 Location, float Volume = 1.0f,
            float Pitch = 1.0f, float MinDistance = 1.0f, float MaxDistance = 50.0f, bool bLoop = false);

        /** Full control over bus, attenuation, priority, fades and occlusion. */
        FUNCTION()
        RUNTIME_API SAudioHandle PlaySoundEx(CSoundBase* Sound, SAudioPlayParams Params);

        /** The engine defaults, so script starts from full volume on the SFX bus rather than from zeros. */
        FUNCTION()
        RUNTIME_API SAudioPlayParams DefaultPlayParams();

        FUNCTION()
        RUNTIME_API void Stop(SAudioHandle Handle, bool bAllowFadeOut = false, float FadeSeconds = 0.5f);

        FUNCTION()
        RUNTIME_API void StopAll(bool bAllowFadeOut = false, float FadeSeconds = 0.5f);

        //~ One voice.

        FUNCTION()
        RUNTIME_API void SetVolume(SAudioHandle Handle, float Volume);

        FUNCTION()
        RUNTIME_API void SetPitch(SAudioHandle Handle, float Pitch);

        FUNCTION()
        RUNTIME_API void SetLooping(SAudioHandle Handle, bool bLoop);

        FUNCTION()
        RUNTIME_API void SetPaused(SAudioHandle Handle, bool bPaused);

        FUNCTION()
        RUNTIME_API void SetPan(SAudioHandle Handle, float Pan);

        FUNCTION()
        RUNTIME_API void SetBus(SAudioHandle Handle, EAudioBus Bus);

        /** Lower priorities give up their voice first when every voice is taken. */
        FUNCTION()
        RUNTIME_API void SetPriority(SAudioHandle Handle, uint8 Priority);

        FUNCTION()
        RUNTIME_API void FadeTo(SAudioHandle Handle, float Volume, float Seconds);

        FUNCTION()
        RUNTIME_API void SeekToFrame(SAudioHandle Handle, uint64 Frame);

        FUNCTION()
        RUNTIME_API EAudioVoiceState GetVoiceState(SAudioHandle Handle);

        FUNCTION()
        RUNTIME_API uint64 GetPlaybackFrame(SAudioHandle Handle);

        //~ Spatialization.

        FUNCTION()
        RUNTIME_API void SetPosition(SAudioHandle Handle, FVector3 Position);

        FUNCTION()
        RUNTIME_API void SetVelocity(SAudioHandle Handle, FVector3 Velocity);

        FUNCTION()
        RUNTIME_API void SetDirection(SAudioHandle Handle, FVector3 Direction);

        FUNCTION()
        RUNTIME_API void SetMinMaxDistance(SAudioHandle Handle, float MinDistance, float MaxDistance);

        FUNCTION()
        RUNTIME_API void SetAttenuation(SAudioHandle Handle, SAudioAttenuation Attenuation);

        FUNCTION()
        RUNTIME_API void SetLowPassCutoff(SAudioHandle Handle, float CutoffHz);

        FUNCTION()
        RUNTIME_API void SetHighPassCutoff(SAudioHandle Handle, float CutoffHz);

        //~ Graph parameters, so a one shot fired without a component can still be driven.

        FUNCTION()
        RUNTIME_API bool SetGraphFloat(SAudioHandle Handle, const FName& Name, float Value);

        FUNCTION()
        RUNTIME_API bool SetGraphInt(SAudioHandle Handle, const FName& Name, int32 Value);

        FUNCTION()
        RUNTIME_API bool SetGraphBool(SAudioHandle Handle, const FName& Name, bool Value);

        FUNCTION()
        RUNTIME_API bool TriggerGraph(SAudioHandle Handle, const FName& Name);

        FUNCTION()
        RUNTIME_API float GetGraphFloatOutput(SAudioHandle Handle, const FName& Name);

        FUNCTION()
        RUNTIME_API uint32 GetGraphTriggerCount(SAudioHandle Handle, const FName& Name);

        //~ The mix.

        FUNCTION()
        RUNTIME_API int32 GetActiveVoiceCount();

        FUNCTION()
        RUNTIME_API void SetBusVolume(EAudioBus Bus, float Volume);

        /** Zero when there is no audio device, which is the contract script has always had here. */
        FUNCTION()
        RUNTIME_API float GetBusVolume(EAudioBus Bus);

        FUNCTION()
        RUNTIME_API void SetBusMuted(EAudioBus Bus, bool bMuted);

        FUNCTION()
        RUNTIME_API bool IsBusMuted(EAudioBus Bus);

        /** Speeds up or slows down everything on the bus at once, such as the world's sounds in slow motion. */
        FUNCTION()
        RUNTIME_API void SetBusPitch(EAudioBus Bus, float Pitch);

        /** Takes everything above the cutoff out of what the bus plays, 20000 to open it again. The master bus muffles them all. */
        FUNCTION()
        RUNTIME_API void SetBusLowPass(EAudioBus Bus, float CutoffHz);

        FUNCTION()
        RUNTIME_API void SetBusReverbSend(EAudioBus Bus, float SendLevel);

        FUNCTION()
        RUNTIME_API float GetBusReverbSend(EAudioBus Bus);

        FUNCTION()
        RUNTIME_API void SetReverbParams(float DecayTime, float HFDecayRatio, float PreDelay, float WetLevel);

        FUNCTION()
        RUNTIME_API void SetOutputMode(EAudioOutputMode Mode);

        FUNCTION()
        RUNTIME_API EAudioOutputMode GetOutputMode();

        FUNCTION()
        RUNTIME_API void SetDialogueDucking(float Decibels);

        FUNCTION()
        RUNTIME_API uint32 GetAudibleVoiceCount();

        FUNCTION()
        RUNTIME_API void SetDopplerScale(float Scale);

        FUNCTION()
        RUNTIME_API float GetDopplerScale();

        FUNCTION()
        RUNTIME_API void SetSuspended(bool bSuspended);

        FUNCTION()
        RUNTIME_API bool IsSuspended();

        /** Where the first listener hears from, false before a world has placed one. */
        FUNCTION()
        RUNTIME_API bool GetListenerPose(FVector3& OutPosition, FQuat& OutRotation);

        /** Writes the live bus volumes back into CAudioSettings and persists them, the options-menu save. */
        FUNCTION()
        RUNTIME_API void SaveMixSettings();
    }
}
