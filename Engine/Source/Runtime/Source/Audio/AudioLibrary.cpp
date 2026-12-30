#include "RuntimePCH.h"

#include "AudioLibrary.h"

#include "Audio/AudioContext.h"
#include "Audio/AudioGlobals.h"
#include "Audio/AudioReverb.h"
#include "Audio/AudioSettings.h"
#include "Audio/SoundPlayback.h"
#include "Config/Config.h"

namespace Lumina
{
    namespace
    {
        // Clamped rather than trusted, since an enum crossing from script can hold anything its width allows.
        EAudioBus SafeBus(EAudioBus Bus)
        {
            const int32 Index = Math::Clamp((int32)Bus, 0, (int32)NumAudioBuses - 1);
            return (EAudioBus)Index;
        }
    }

    SAudioHandle Audio::PlaySound2D(CSoundBase* Sound, float Volume, float Pitch, bool bLoop)
    {
        SAudioPlayParams Params;
        Params.Volume = Volume;
        Params.Pitch = Pitch;
        Params.bLooping = bLoop;
        return Audio::PlaySound(Sound, Params).Handle;
    }

    SAudioHandle Audio::PlaySoundAtLocation(CSoundBase* Sound, FVector3 Location, float Volume,
        float Pitch, float MinDistance, float MaxDistance, bool bLoop)
    {
        SAudioPlayParams Params;
        Params.Volume = Volume;
        Params.Pitch = Pitch;
        Params.bLooping = bLoop;
        Params.bSpatialized = true;
        Params.Position = Location;
        Params.Attenuation.MinDistance = MinDistance;
        Params.Attenuation.MaxDistance = MaxDistance;
        return Audio::PlaySound(Sound, Params).Handle;
    }

    SAudioHandle Audio::PlaySoundEx(CSoundBase* Sound, SAudioPlayParams Params)
    {
        Params.Bus = SafeBus(Params.Bus);
        return Audio::PlaySound(Sound, Params).Handle;
    }

    SAudioPlayParams Audio::DefaultPlayParams()
    {
        return SAudioPlayParams();
    }

    void Audio::Stop(SAudioHandle Handle, bool bAllowFadeOut, float FadeSeconds)
    {
        Audio::Context().StopSound(Handle,
            bAllowFadeOut ? EAudioStopMode::AllowFadeOut : EAudioStopMode::Immediate, FadeSeconds);
    }

    void Audio::StopAll(bool bAllowFadeOut, float FadeSeconds)
    {
        Audio::Context().StopAllSounds(
            bAllowFadeOut ? EAudioStopMode::AllowFadeOut : EAudioStopMode::Immediate, FadeSeconds);
    }

    void Audio::SetVolume(SAudioHandle Handle, float Volume)
    {
        Audio::Context().SetVolume(Handle, Volume);
    }

    void Audio::SetPitch(SAudioHandle Handle, float Pitch)
    {
        Audio::Context().SetPitch(Handle, Pitch);
    }

    void Audio::SetLooping(SAudioHandle Handle, bool bLoop)
    {
        Audio::Context().SetLooping(Handle, bLoop);
    }

    void Audio::SetPaused(SAudioHandle Handle, bool bPaused)
    {
        Audio::Context().SetPaused(Handle, bPaused);
    }

    void Audio::SetPan(SAudioHandle Handle, float Pan)
    {
        Audio::Context().SetPan(Handle, Pan);
    }

    void Audio::SetBus(SAudioHandle Handle, EAudioBus Bus)
    {
        Audio::Context().SetBus(Handle, SafeBus(Bus));
    }

    void Audio::SetPriority(SAudioHandle Handle, uint8 Priority)
    {
        Audio::Context().SetPriority(Handle, Priority);
    }

    void Audio::FadeTo(SAudioHandle Handle, float Volume, float Seconds)
    {
        Audio::Context().FadeTo(Handle, Volume, Seconds);
    }

    void Audio::SeekToFrame(SAudioHandle Handle, uint64 Frame)
    {
        Audio::Context().SeekToFrame(Handle, Frame);
    }

    EAudioVoiceState Audio::GetVoiceState(SAudioHandle Handle)
    {
        return Audio::Context().GetVoiceState(Handle);
    }

    uint64 Audio::GetPlaybackFrame(SAudioHandle Handle)
    {
        return Audio::Context().GetPlaybackFrame(Handle);
    }

    void Audio::SetPosition(SAudioHandle Handle, FVector3 Position)
    {
        Audio::Context().SetPosition(Handle, Position);
    }

    void Audio::SetVelocity(SAudioHandle Handle, FVector3 Velocity)
    {
        Audio::Context().SetVelocity(Handle, Velocity);
    }

    void Audio::SetDirection(SAudioHandle Handle, FVector3 Direction)
    {
        Audio::Context().SetDirection(Handle, Direction);
    }

    void Audio::SetMinMaxDistance(SAudioHandle Handle, float MinDistance, float MaxDistance)
    {
        Audio::Context().SetMinMaxDistance(Handle, MinDistance, MaxDistance);
    }

    void Audio::SetAttenuation(SAudioHandle Handle, SAudioAttenuation Attenuation)
    {
        Audio::Context().SetAttenuation(Handle, Attenuation);
    }

    void Audio::SetLowPassCutoff(SAudioHandle Handle, float CutoffHz)
    {
        Audio::Context().SetLowPassCutoff(Handle, CutoffHz);
    }

    void Audio::SetHighPassCutoff(SAudioHandle Handle, float CutoffHz)
    {
        Audio::Context().SetHighPassCutoff(Handle, CutoffHz);
    }

    bool Audio::SetGraphFloat(SAudioHandle Handle, const FName& Name, float Value)
    {
        return Audio::Context().SetGraphFloatParameter(Handle, Name, Value);
    }

    bool Audio::SetGraphInt(SAudioHandle Handle, const FName& Name, int32 Value)
    {
        return Audio::Context().SetGraphIntParameter(Handle, Name, Value);
    }

    bool Audio::SetGraphBool(SAudioHandle Handle, const FName& Name, bool Value)
    {
        return Audio::Context().SetGraphBoolParameter(Handle, Name, Value);
    }

    bool Audio::TriggerGraph(SAudioHandle Handle, const FName& Name)
    {
        return Audio::Context().TriggerGraphParameter(Handle, Name);
    }

    float Audio::GetGraphFloatOutput(SAudioHandle Handle, const FName& Name)
    {
        return Audio::Context().GetGraphFloatOutput(Handle, Name);
    }

    uint32 Audio::GetGraphTriggerCount(SAudioHandle Handle, const FName& Name)
    {
        return Audio::Context().GetGraphTriggerOutputCount(Handle, Name);
    }

    int32 Audio::GetActiveVoiceCount()
    {
        return (int32)Audio::Context().GetActiveVoiceCount();
    }

    void Audio::SetBusVolume(EAudioBus Bus, float Volume)
    {
        Audio::Context().SetBusVolume(SafeBus(Bus), Volume);
    }

    float Audio::GetBusVolume(EAudioBus Bus)
    {
        return Audio::Context().GetBusVolume(SafeBus(Bus));
    }

    void Audio::SetBusMuted(EAudioBus Bus, bool bMuted)
    {
        Audio::Context().SetBusMuted(SafeBus(Bus), bMuted);
    }

    bool Audio::IsBusMuted(EAudioBus Bus)
    {
        return Audio::Context().IsBusMuted(SafeBus(Bus));
    }

    void Audio::SetBusPitch(EAudioBus Bus, float Pitch)
    {
        Audio::Context().SetBusPitch(SafeBus(Bus), Pitch);
    }

    void Audio::SetBusLowPass(EAudioBus Bus, float CutoffHz)
    {
        Audio::Context().SetBusLowPass(SafeBus(Bus), CutoffHz);
    }

    void Audio::SetBusReverbSend(EAudioBus Bus, float SendLevel)
    {
        Audio::Context().SetBusReverbSend(SafeBus(Bus), SendLevel);
    }

    float Audio::GetBusReverbSend(EAudioBus Bus)
    {
        return Audio::Context().GetBusReverbSend(SafeBus(Bus));
    }

    void Audio::SetReverbParams(float DecayTime, float HFDecayRatio, float PreDelay, float WetLevel)
    {
        FAudioReverbParams Params = Audio::Context().GetReverbParams();
        Params.DecayTime = DecayTime;
        Params.HFDecayRatio = HFDecayRatio;
        Params.PreDelay = PreDelay;
        Params.WetLevel = WetLevel;
        Audio::Context().SetReverbParams(Params);
    }

    void Audio::SetOutputMode(EAudioOutputMode Mode)
    {
        Audio::Context().SetOutputMode(Mode);
    }

    EAudioOutputMode Audio::GetOutputMode()
    {
        return Audio::Context().GetOutputMode();
    }

    void Audio::SetDialogueDucking(float Decibels)
    {
        Audio::Context().SetDialogueDucking(Decibels);
    }

    uint32 Audio::GetAudibleVoiceCount()
    {
        return Audio::Context().GetAudibleVoiceCount();
    }

    void Audio::SetDopplerScale(float Scale)
    {
        Audio::Context().SetDopplerScale(Scale);
    }

    float Audio::GetDopplerScale()
    {
        return Audio::Context().GetDopplerScale();
    }

    void Audio::SetSuspended(bool bSuspended)
    {
        Audio::Context().SetSuspended(bSuspended);
    }

    bool Audio::IsSuspended()
    {
        return Audio::Context().IsSuspended();
    }

    bool Audio::GetListenerPose(FVector3& OutPosition, FQuat& OutRotation)
    {
        OutPosition = FVector3(0.0f);
        OutRotation = FQuat::Identity();
        return Audio::Context().GetListenerPose(0, OutPosition, OutRotation);
    }

    void Audio::SaveMixSettings()
    {
        // Collapsing this would overwrite the user's saved mix with defaults on a headless save.
        if (!Audio::HasDevice() || Global::GConfig == nullptr)
        {
            return;
        }

        CAudioSettings* Settings = GetMutableDefault<CAudioSettings>();
        if (Settings == nullptr)
        {
            return;
        }

        for (uint32 Index = 0; Index < NumAudioBuses; ++Index)
        {
            Settings->SetBusVolume((EAudioBus)Index, Audio::Context().GetBusVolume((EAudioBus)Index));
        }

        Global::GConfig->SaveSettings(CAudioSettings::StaticClass());
    }
}
