using Lumina;

namespace LuminaSharp;

/// Play sounds, s&amp;box style. Returns a PlayingSound you can adjust or stop. There is one audio device per process, so none of this is per world.
public static class Sound
{
    public static PlayingSound Play(CSoundBase? Clip, float Volume = 1.0f, float Pitch = 1.0f, bool Loop = false)
        => new(Audio.PlaySound2D(Clip!, Volume, Pitch, Loop));

    public static PlayingSound PlayAt(CSoundBase? Clip, FVector3 Location, float Volume = 1.0f, float Pitch = 1.0f,
        float MinDistance = 1.0f, float MaxDistance = 50.0f, bool Loop = false)
        => new(Audio.PlaySoundAtLocation(Clip!, Location, Volume, Pitch, MinDistance, MaxDistance, Loop));

    // By asset path, so a one-off sound needs no LoadObject of its own. Nothing loads in a process with no audio device.
    public static PlayingSound Play(string ClipPath, float Volume = 1.0f, float Pitch = 1.0f, bool Loop = false)
        => Engine.IsHeadless ? default : Play(ObjectCore.LoadObject<CSoundBase>(ClipPath), Volume, Pitch, Loop);

    public static PlayingSound PlayAt(string ClipPath, FVector3 Location, float Volume = 1.0f, float Pitch = 1.0f,
        float MinDistance = 1.0f, float MaxDistance = 50.0f, bool Loop = false)
        => Engine.IsHeadless ? default : PlayAt(ObjectCore.LoadObject<CSoundBase>(ClipPath), Location, Volume, Pitch, MinDistance, MaxDistance, Loop);

    /// Play with the full parameter set, so bus, attenuation, cone, priority and fades.
    public static PlayingSound PlayEx(CSoundBase? Clip, SAudioPlayParams Params)
        => new(Audio.PlaySoundEx(Clip!, Params));

    /// Play a one-shot on a specific mix group without building a full parameter set.
    public static PlayingSound PlayOnBus(CSoundBase? Clip, EAudioBus Bus, float Volume = 1.0f, float Pitch = 1.0f)
    {
        SAudioPlayParams Params = SAudioPlayParams.Default();
        Params.Bus = Bus;
        Params.Volume = Volume;
        Params.Pitch = Pitch;
        return PlayEx(Clip, Params);
    }
}

/// A live voice. Holds only its handle, so it stays valid past the callback that started it, and every setter no-ops once the voice is gone.
public readonly struct PlayingSound
{
    public readonly SAudioHandle Handle;

    internal PlayingSound(SAudioHandle Handle)
    {
        this.Handle = Handle;
    }

    public bool IsValid => Handle.IsValid;

    public bool IsPlaying => Audio.GetVoiceState(Handle) == EAudioVoiceState.Playing;

    public EAudioVoiceState State => Audio.GetVoiceState(Handle);

    /// Playback position in PCM frames.
    public ulong PlaybackFrame => Audio.GetPlaybackFrame(Handle);

    public float Volume { set => Audio.SetVolume(Handle, value); }
    public float Pitch { set => Audio.SetPitch(Handle, value); }
    public float Pan { set => Audio.SetPan(Handle, value); }
    public FVector3 Position { set => Audio.SetPosition(Handle, value); }
    public FVector3 Velocity { set => Audio.SetVelocity(Handle, value); }
    public FVector3 Direction { set => Audio.SetDirection(Handle, value); }
    public bool Looping { set => Audio.SetLooping(Handle, value); }
    public bool Paused { set => Audio.SetPaused(Handle, value); }
    public EAudioBus Bus { set => Audio.SetBus(Handle, value); }
    public float LowPassCutoff { set => Audio.SetLowPassCutoff(Handle, value); }
    public float HighPassCutoff { set => Audio.SetHighPassCutoff(Handle, value); }

    public void SetAttenuation(SAudioAttenuation Attenuation) => Audio.SetAttenuation(Handle, Attenuation);

    public void SetMinMaxDistance(float MinDistance, float MaxDistance)
        => Audio.SetMinMaxDistance(Handle, MinDistance, MaxDistance);

    public void FadeTo(float Volume, float Seconds) => Audio.FadeTo(Handle, Volume, Seconds);

    public void SeekToFrame(ulong Frame) => Audio.SeekToFrame(Handle, Frame);

    public void Stop(bool FadeOut = false, float FadeSeconds = 0.5f)
        => Audio.Stop(Handle, FadeOut, FadeSeconds);

    //~ Graph parameters, for a one shot played from a CAudioGraph rather than a wave.

    public bool SetFloat(string Name, float Value) => Audio.SetGraphFloat(Handle, Name, Value);
    public bool SetInt(string Name, int Value) => Audio.SetGraphInt(Handle, Name, Value);
    public bool SetBool(string Name, bool Value) => Audio.SetGraphBool(Handle, Name, Value);
    public bool Trigger(string Name) => Audio.TriggerGraph(Handle, Name);

    public float GetFloatOutput(string Name) => Audio.GetGraphFloatOutput(Handle, Name);

    /// Monotonic fire count of a graph trigger output. Compare against your own last read.
    public uint GetTriggerCount(string Name) => Audio.GetGraphTriggerCount(Handle, Name);
}
