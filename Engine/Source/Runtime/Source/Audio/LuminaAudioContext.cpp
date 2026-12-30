#include "RuntimePCH.h"
#include "LuminaAudioContext.h"

#include "AudioSource.h"
#include "FileSystem/FileSystem.h"
#include "Graph/AudioGraphInstance.h"
#include "Log/Log.h"
#include "Memory/MemoryTracking.h"
#include "ProceduralAudioStream.h"
#include "TaskSystem/TaskSystem.h"

#include <cstring>
#include <thread>

namespace Lumina
{
	namespace
	{
		constexpr uint32 kMaxPlaysPerPump    = 32;
		constexpr uint32 kMaxCommandsPerPump = 512;

		// A source is freed once the device thread has started a later block than the one that retired it.
		constexpr uint64 kRetireRenderDelay = 2;

		constexpr uint32 kContextCommandQueueCapacity = 4096;
		constexpr uint32 kPendingPlayCapacity  = 256;
	}

	FLuminaAudioContext::FLuminaAudioContext()
	{
		LUMINA_MEMORY_SCOPE("Audio");

		CommandQueue.Initialize(kContextCommandQueueCapacity);
		PendingPlays.Initialize(kPendingPlayCapacity);
		FreeSlots.Initialize(MaxVoiceSlots);

		ResetVoiceSlots();
		PumpDone.Signal();

		if (CreateDeviceAndMixer(0, 0, 0))
		{
			bRunning.store(true, Atomic::MemoryOrderRelease);
		}
	}

	FLuminaAudioContext::~FLuminaAudioContext()
	{
		bRunning.store(false, Atomic::MemoryOrderRelease);

		PumpDone.Wait();

		DestroyDeviceAndMixer();

		for (uint32 Slot = 0; Slot < MaxVoiceSlots; ++Slot)
		{
			SlotSources[Slot].reset();
		}
		RetiredSources.Reset();
	}

	bool FLuminaAudioContext::CreateDeviceAndMixer(uint32 SampleRate, uint32 Channels, uint32 PeriodFrames)
	{
		FAudioDeviceConfig DeviceConfig;
		DeviceConfig.SampleRate   = SampleRate;
		DeviceConfig.Channels     = Channels;
		DeviceConfig.PeriodFrames = PeriodFrames;

		// The mixer opens first, because the backend starts calling back the moment the device does.
		if (!Mixer.Initialize(SampleRate != 0 ? SampleRate : 48000, Channels != 0 ? Channels : 2))
		{
			LOG_ERROR("[Audio] mixer initialization failed");
			return false;
		}

		Device = Audio::CreateDevice(DeviceConfig, &Router);
		if (!Device)
		{
			LOG_WARN("[Audio] no output device; the mixer will run silent");
			return true;
		}

		if (Device->GetSampleRate() != Mixer.GetSampleRate() || Device->GetChannelCount() != Mixer.GetChannelCount())
		{
			// The endpoint settled on a different format, so the mixer is rebuilt to match it exactly, with the render thread parked.
			const uint32 DeviceSampleRate = Device->GetSampleRate();
			const uint32 DeviceChannels = Device->GetChannelCount();
			Device->Stop();
			Mixer.Shutdown();
			if (!Mixer.Initialize(DeviceSampleRate, DeviceChannels))
			{
				LOG_ERROR("[Audio] mixer could not adopt the device format");
				Device.reset();
				return false;
			}
			if (!Device->Start())
			{
				LOG_WARN("[Audio] output device failed to restart; the mixer will run silent");
				Device.reset();
			}
		}

		return true;
	}

	void FLuminaAudioContext::DestroyDeviceAndMixer()
	{
		if (Device)
		{
			Device->Stop();
			Device.reset();
		}

		Mixer.Shutdown();
		FlushRetiredSources(true);
	}

	void FLuminaAudioContext::ResetVoiceSlots()
	{
		FScopeLock Lock(SlotLock);

		uint32 Discard = 0;
		while (FreeSlots.TryDequeue(Discard))
		{
		}

		for (uint32 Slot = 0; Slot < MaxVoiceSlots; ++Slot)
		{
			SlotState[Slot].store((uint8)EAudioVoiceState::Free, Atomic::MemoryOrderRelaxed);
			SlotGeneration[Slot].store(0, Atomic::MemoryOrderRelaxed);
			SlotSourceGeneration[Slot] = 0;
			SlotPriority[Slot].store(0, Atomic::MemoryOrderRelaxed);
			SlotCanceled[Slot].store(false, Atomic::MemoryOrderRelaxed);
			FreeSlots.Enqueue(Slot);
		}

		ActiveVoices.store(0, Atomic::MemoryOrderRelease);
	}

	bool FLuminaAudioContext::AcquireVoiceSlot(uint8 Priority, SAudioHandle& OutHandle)
	{
		auto ClaimSlot = [&](uint32 Slot, bool bTookFreeSlot)
		{
			uint32 Generation = NextGeneration.fetch_add(1, Atomic::MemoryOrderRelaxed);
			if (Generation == 0)
			{
				Generation = NextGeneration.fetch_add(1, Atomic::MemoryOrderRelaxed);
			}

			SlotCanceled[Slot].store(false, Atomic::MemoryOrderRelaxed);
			SlotPriority[Slot].store(Priority, Atomic::MemoryOrderRelaxed);
			SlotGeneration[Slot].store(Generation, Atomic::MemoryOrderRelaxed);
			SlotState[Slot].store((uint8)EAudioVoiceState::Playing, Atomic::MemoryOrderRelease);

			if (bTookFreeSlot)
			{
				ActiveVoices.fetch_add(1, Atomic::MemoryOrderRelaxed);
			}

			OutHandle.Generation = Generation;
			OutHandle.Index      = Slot;
			return true;
		};

		uint32 FreeSlot = 0;
		auto TakeFreeSlot = [&]()
		{
			return ActiveVoices.load(Atomic::MemoryOrderRelaxed) < MaxActiveVoices.load(Atomic::MemoryOrderRelaxed) && FreeSlots.TryDequeue(FreeSlot);
		};

		if (TakeFreeSlot())
		{
			return ClaimSlot(FreeSlot, true);
		}

		FScopeLock Lock(SlotLock);

		if (TakeFreeSlot())
		{
			return ClaimSlot(FreeSlot, true);
		}

		// The least important voice gives way, and among equals the one missed least. One as important as the new sound only does when it was ending anyway, so a loop is never cut for a footstep.
		uint32 Victim = MaxVoiceSlots;
		uint8 VictimPriority = Priority;
		float VictimWorth = FAudioMixer::kIrreplaceable;
		for (uint32 i = 0; i < MaxVoiceSlots; ++i)
		{
			if (SlotState[i].load(Atomic::MemoryOrderRelaxed) == (uint8)EAudioVoiceState::Free)
			{
				continue;
			}
			const uint8 SlotPri = SlotPriority[i].load(Atomic::MemoryOrderRelaxed);
			// Until the mixer starts a voice, its slot still tells of the one before.
			const float Worth = Mixer.GetSlotGeneration(i) == SlotGeneration[i].load(Atomic::MemoryOrderRelaxed) ? Mixer.GetSlotWorth(i) : FAudioMixer::kIrreplaceable;
			if (SlotPri < VictimPriority || (SlotPri == VictimPriority && Worth < VictimWorth))
			{
				VictimPriority = SlotPri;
				VictimWorth = Worth;
				Victim = i;
			}
		}

		if (Victim == MaxVoiceSlots)
		{
			DroppedVoices.fetch_add(1, Atomic::MemoryOrderRelaxed);
			return false;
		}

		// Claimed under SlotLock, so a release of the victim's old voice either frees it before the search or sees the new generation and backs off.
		return ClaimSlot(Victim, false);
	}

	void FLuminaAudioContext::ReleaseVoiceSlot(uint32 Slot, uint32 Generation)
	{
		ForgetGraphInstance(SAudioHandle{ Generation, Slot });

		FScopeLock Lock(SlotLock);

		// A newer voice may already own this slot through a priority takeover; leave its claim intact.
		if (SlotGeneration[Slot].load(Atomic::MemoryOrderRelaxed) != Generation)
		{
			return;
		}

		SlotState[Slot].store((uint8)EAudioVoiceState::Free, Atomic::MemoryOrderRelease);
		SlotPriority[Slot].store(0, Atomic::MemoryOrderRelaxed);
		ActiveVoices.fetch_sub(1, Atomic::MemoryOrderRelaxed);
		FreeSlots.Enqueue(Slot);
	}

	void FLuminaAudioContext::RetireSlotSource(uint32 Slot)
	{
		if (!SlotSources[Slot])
		{
			return;
		}

		FRetiredSource Retired;
		Retired.Source = Move(SlotSources[Slot]);
		Retired.RenderCountAtRetire = Mixer.GetRenderCount();
		Retired.Slot = Slot;
		Retired.Generation = SlotSourceGeneration[Slot];

		SlotSources[Slot].reset();
		RetiredSources.Add(Move(Retired));
	}

	void FLuminaAudioContext::FlushRetiredSources(bool bForce)
	{
		if (RetiredSources.IsEmpty())
		{
			return;
		}

		// Only a destroyed device is past reading them, since a suspended one resumes with every voice still holding its source.
		const bool bDeviceIdle = !Device || !Mixer.IsInitialized();
		const uint64 Now = Mixer.GetRenderCount();

		for (int32 i = RetiredSources.Num(); i > 0; --i)
		{
			const int32 Index = i - 1;
			// A takeover that fails after retiring leaves the old voice playing, so its source also waits for that voice to end.
			const FRetiredSource& Retired = RetiredSources[Index];
			const bool bReleased = Now > Retired.RenderCountAtRetire + kRetireRenderDelay && !Mixer.IsVoiceLive(Retired.Slot, Retired.Generation);
			if (bForce || bDeviceIdle || bReleased)
			{
				RetiredSources.RemoveAt(IntCastChecked<int32>((ptrdiff_t)Index));
			}
		}
	}

	void FLuminaAudioContext::PostToMixer(const FAudioCommand& Cmd)
	{
		if (!CommandQueue.TryEnqueue(Cmd))
		{
			LOG_WARN_ONCE("Audio: the command queue is full; dropping a voice command");
		}
	}

	void FLuminaAudioContext::Update()
	{
		SweepGraphInstances();

		if (!bRunning.load(Atomic::MemoryOrderAcquire) || !Jobs::IsRuntimeRunning())
		{
			return;
		}

		if (PumpDone.IsSignaled())
		{
			PumpDone.Reset();
			Jobs::Spawn(Jobs::EJobPriority::Normal, PumpDone, &FLuminaAudioContext::PumpTask, this);
		}
	}

	Jobs::TTask<void> FLuminaAudioContext::PumpTask(FLuminaAudioContext* Self)
	{
		Self->PumpOnce();
		co_return;
	}

	void FLuminaAudioContext::PumpOnce()
	{
		LUMINA_PROFILE_SECTION_COLORED("Audio::Pump", tracy::Color::Orange);

		// A lost endpoint (device unplugged, default output moved) rebuilds rather than going silent.
		if (Device && Device->NeedsRestart())
		{
			bDeviceConfigDirty.store(true, Atomic::MemoryOrderRelease);
		}

		ApplyPendingDeviceConfig();

		if (!Mixer.IsInitialized())
		{
			return;
		}

		FPendingPlay Play;
		uint32 PlaysProcessed = 0;
		while (PlaysProcessed < kMaxPlaysPerPump && PendingPlays.TryDequeue(Play))
		{
			ProcessPendingPlay(Play);
			++PlaysProcessed;
		}

		FAudioCommand Cmd;
		uint32 CommandsProcessed = 0;
		while (CommandsProcessed < kMaxCommandsPerPump && CommandQueue.TryDequeue(Cmd))
		{
			ProcessCommand(Cmd);
			++CommandsProcessed;
		}

		CollectFinishedVoices();
		FlushRetiredSources(false);
	}

	void FLuminaAudioContext::ProcessCommand(const FAudioCommand& Cmd)
	{
		if (Cmd.Type == EAudioCommandType::UpdateListener)
		{
			// Written here rather than in the mixer, because the seqlock needs a single writer.
			Mixer.SetListener(Cmd.ByteValue, Cmd.Vector, Cmd.Rotation, Cmd.VectorB);
			return;
		}

		if (Cmd.Type == EAudioCommandType::SetListenerEnabled)
		{
			Mixer.SetListenerEnabled(Cmd.ByteValue, Cmd.bValue);
			return;
		}

		if (Cmd.Type == EAudioCommandType::SetPriority)
		{
			if (Cmd.Handle.Index < MaxVoiceSlots &&
				SlotGeneration[Cmd.Handle.Index].load(Atomic::MemoryOrderRelaxed) == Cmd.Handle.Generation)
			{
				SlotPriority[Cmd.Handle.Index].store(Cmd.ByteValue, Atomic::MemoryOrderRelaxed);
			}
			return;
		}

		if (Cmd.Type == EAudioCommandType::StopAll)
		{
			Mixer.PostCommand(Cmd);
			return;
		}

		if (Cmd.Type == EAudioCommandType::StopSound && Cmd.Handle.Index < MaxVoiceSlots)
		{
			SlotCanceled[Cmd.Handle.Index].store(true, Atomic::MemoryOrderRelaxed);
		}

		Mixer.PostCommand(Cmd);
	}

	void FLuminaAudioContext::ProcessPendingPlay(FPendingPlay& Play)
	{
		LUMINA_MEMORY_SCOPE("Audio");

		const uint32 Slot = Play.Handle.Index;

		// A priority takeover lands on a slot the device thread is still rendering, so its source retires rather than dies.
		RetireSlotSource(Slot);

		// The voice was stopped or flushed before the pump ever saw it.
		if (Play.StopEpoch != StopEpoch.load(Atomic::MemoryOrderRelaxed) || SlotCanceled[Slot].load(Atomic::MemoryOrderRelaxed))
		{
			ReleaseVoiceSlot(Slot, Play.Handle.Generation);
			return;
		}

		// Nothing drains the start queue while the device is down or being reopened, so decoding the voice would only fill it.
		if (!Device || !Device->IsRunning() || Device->NeedsRestart())
		{
			LOG_WARN_ONCE("Audio: no output device is running; voices are dropped until it reopens");
			ReleaseVoiceSlot(Slot, Play.Handle.Generation);
			DroppedVoices.fetch_add(1, Atomic::MemoryOrderRelaxed);
			return;
		}

		TSharedPtr<IAudioSource> Source;
		bool bGenerated = false;

		if (Play.Graph)
		{
			Source = MakeShared<FAudioGraphSource>(Play.Graph);
			bGenerated = true;
		}
		else if (Play.Stream)
		{
			Source = MakeShared<FProceduralAudioSource>(Play.Stream);
			bGenerated = true;
		}
		else
		{
			TSharedPtr<FWaveAudioSource> Wave = MakeShared<FWaveAudioSource>();
			bool bOpened = false;

			if (Play.Data)
			{
				bOpened = Wave->Open(Play.Data);
			}
			else
			{
				TVector<uint8> Bytes;
				if (!VFS::ReadFile(Bytes, FStringView(Play.Path)))
				{
					LOG_WARN("Audio: failed to read file '{}'", *Play.Path);
					ReleaseVoiceSlot(Slot, Play.Handle.Generation);
					return;
				}
				bOpened = Wave->Open(Move(Bytes));
			}

			if (!bOpened)
			{
				LOG_WARN("Audio: failed to decode audio data");
				ReleaseVoiceSlot(Slot, Play.Handle.Generation);
				return;
			}

			Source = Wave;
		}

		FMixerVoiceDesc Desc;
		Desc.Slot       = Slot;
		Desc.Generation = Play.Handle.Generation;
		Desc.Source     = Source.get();
		Desc.bGenerated = bGenerated;
		Desc.Params     = Play.Params;
		Desc.Owner      = Play.Owner;

		// Published before the start is queued, so the device thread never sees a slot without its source.
		SlotSources[Slot] = Move(Source);
		SlotSourceGeneration[Slot] = Play.Handle.Generation;

		if (!Mixer.StartVoice(Desc))
		{
			LOG_WARN_ONCE("Audio: the mixer start queue is full; dropping voices");

			// The device thread never saw a voice that did not enqueue, so its source can die now rather than wait out a render count that may be frozen.
			SlotSources[Slot].reset();
			ReleaseVoiceSlot(Slot, Play.Handle.Generation);
			DroppedVoices.fetch_add(1, Atomic::MemoryOrderRelaxed);
			return;
		}

		SlotState[Slot].store(
			Play.Params.bStartPaused ? (uint8)EAudioVoiceState::Paused : (uint8)EAudioVoiceState::Playing,
			Atomic::MemoryOrderRelease);
	}

	void FLuminaAudioContext::CollectFinishedVoices()
	{
		// With no device nothing will ever drain the start queue, so a queued voice is collected at once, but a suspended device drains it on resume.
		const bool bDeviceIdle = !Device;

		for (uint32 Slot = 0; Slot < MaxVoiceSlots; ++Slot)
		{
			if (!SlotSources[Slot])
			{
				continue;
			}

			// The slot still shows the previous voice's Free until the device thread starts this one, however many renders that takes.
			if (!bDeviceIdle && Mixer.GetSlotGeneration(Slot) != SlotSourceGeneration[Slot])
			{
				continue;
			}

			const EAudioVoiceState MixerState = Mixer.GetSlotState(Slot);
			if (MixerState != EAudioVoiceState::Free)
			{
				SlotState[Slot].store((uint8)MixerState, Atomic::MemoryOrderRelease);
				continue;
			}

			// Releases the voice that finished, since a steal whose play is still queued has already moved SlotGeneration to the new voice.
			const uint32 Generation = SlotSourceGeneration[Slot];

			RetireSlotSource(Slot);
			ReleaseVoiceSlot(Slot, Generation);
		}
	}

	void FLuminaAudioContext::ApplyPendingDeviceConfig()
	{
		if (!bDeviceConfigDirty.exchange(false, Atomic::MemoryOrderAcqRel))
		{
			return;
		}

		const uint32 SampleRate   = PendingSampleRate.load(Atomic::MemoryOrderRelaxed);
		const uint32 Channels     = PendingChannels.load(Atomic::MemoryOrderRelaxed);
		const uint32 PeriodFrames = PendingPeriodFrames.load(Atomic::MemoryOrderRelaxed);

		if (Device && Device->GetSampleRate() == (SampleRate != 0 ? SampleRate : Device->GetSampleRate())
			&& Device->GetChannelCount() == (Channels != 0 ? Channels : Device->GetChannelCount())
			&& !Device->NeedsRestart())
		{
			return;
		}

		LOG_INFO("[Audio] rebuilding the output device");

		StopAllSounds(EAudioStopMode::Immediate, 0.0f);

		FAudioCommand Flush;
		while (CommandQueue.TryDequeue(Flush))
		{
		}

		DestroyDeviceAndMixer();

		for (uint32 Slot = 0; Slot < MaxVoiceSlots; ++Slot)
		{
			SlotSources[Slot].reset();
		}
		ResetVoiceSlots();

		if (!CreateDeviceAndMixer(SampleRate, Channels, PeriodFrames))
		{
			bRunning.store(false, Atomic::MemoryOrderRelease);
		}
	}

	SAudioHandle FLuminaAudioContext::PlayAudio(const TSharedPtr<FAudioData>& Data, const SAudioPlayParams& Params)
	{
		if (!Data || Data->Bytes.IsEmpty())
		{
			return SAudioHandle::Invalid();
		}

		SAudioHandle Handle;
		if (!AcquireVoiceSlot(Params.Priority, Handle))
		{
			return SAudioHandle::Invalid();
		}

		FPendingPlay Play;
		Play.Handle    = Handle;
		Play.Params    = Params;
		Play.Data      = Data;
		Play.StopEpoch = StopEpoch.load(Atomic::MemoryOrderRelaxed);
		Play.Owner     = VoiceOwner.load(Atomic::MemoryOrderRelaxed);

		if (!PendingPlays.TryEnqueue(Play))
		{
			LOG_WARN_ONCE("Audio: the pending play queue is full; dropping a voice");
			ReleaseVoiceSlot(Handle.Index, Handle.Generation);
			DroppedVoices.fetch_add(1, Atomic::MemoryOrderRelaxed);
			return SAudioHandle::Invalid();
		}

		TrackVoice(Handle, Play.Owner, Play.Params);
		return Handle;
	}

	SAudioHandle FLuminaAudioContext::PlayFile(FStringView File, const SAudioPlayParams& Params)
	{
		if (File.IsEmpty())
		{
			return SAudioHandle::Invalid();
		}

		SAudioHandle Handle;
		if (!AcquireVoiceSlot(Params.Priority, Handle))
		{
			return SAudioHandle::Invalid();
		}

		FPendingPlay Play;
		Play.Handle    = Handle;
		Play.Params    = Params;
		Play.Path      = FString(File);
		Play.StopEpoch = StopEpoch.load(Atomic::MemoryOrderRelaxed);
		Play.Owner     = VoiceOwner.load(Atomic::MemoryOrderRelaxed);

		if (!PendingPlays.TryEnqueue(Play))
		{
			LOG_WARN_ONCE("Audio: the pending play queue is full; dropping a voice");
			ReleaseVoiceSlot(Handle.Index, Handle.Generation);
			DroppedVoices.fetch_add(1, Atomic::MemoryOrderRelaxed);
			return SAudioHandle::Invalid();
		}

		TrackVoice(Handle, Play.Owner, Play.Params);
		return Handle;
	}

	SAudioHandle FLuminaAudioContext::PlayProceduralStream(TSharedPtr<FProceduralAudioStream> Stream, const SAudioPlayParams& Params)
	{
		if (!Stream || !Stream->IsValid())
		{
			return SAudioHandle::Invalid();
		}

		SAudioHandle Handle;
		if (!AcquireVoiceSlot(Params.Priority, Handle))
		{
			return SAudioHandle::Invalid();
		}

		FPendingPlay Play;
		Play.Handle    = Handle;
		Play.Params    = Params;
		Play.Stream    = Move(Stream);
		Play.StopEpoch = StopEpoch.load(Atomic::MemoryOrderRelaxed);
		Play.Owner     = VoiceOwner.load(Atomic::MemoryOrderRelaxed);

		if (!PendingPlays.TryEnqueue(Play))
		{
			LOG_WARN_ONCE("Audio: the pending play queue is full; dropping a voice");
			ReleaseVoiceSlot(Handle.Index, Handle.Generation);
			DroppedVoices.fetch_add(1, Atomic::MemoryOrderRelaxed);
			return SAudioHandle::Invalid();
		}

		TrackVoice(Handle, Play.Owner, Play.Params);
		return Handle;
	}

	SAudioHandle FLuminaAudioContext::PlayAudioGraph(TSharedPtr<FAudioGraphInstance> Instance, const SAudioPlayParams& Params)
	{
		if (!Instance || !Instance->IsInitialized())
		{
			return SAudioHandle::Invalid();
		}

		SAudioHandle Handle;
		if (!AcquireVoiceSlot(Params.Priority, Handle))
		{
			return SAudioHandle::Invalid();
		}

		{
			FScopeLock Lock(GraphInstanceLock);
			GraphInstances[MakeGraphKey(Handle)] = Instance;
		}

		FPendingPlay Play;
		Play.Handle    = Handle;
		Play.Params    = Params;
		Play.Graph     = Move(Instance);
		Play.StopEpoch = StopEpoch.load(Atomic::MemoryOrderRelaxed);
		Play.Owner     = VoiceOwner.load(Atomic::MemoryOrderRelaxed);

		if (!PendingPlays.TryEnqueue(Play))
		{
			LOG_WARN_ONCE("Audio: the pending play queue is full; dropping a voice");
			ReleaseVoiceSlot(Handle.Index, Handle.Generation);
			DroppedVoices.fetch_add(1, Atomic::MemoryOrderRelaxed);
			return SAudioHandle::Invalid();
		}

		TrackVoice(Handle, Play.Owner, Play.Params);
		return Handle;
	}

	TSharedPtr<FAudioGraphInstance> FLuminaAudioContext::FindGraphInstance(SAudioHandle Handle) const
	{
		FScopeLock Lock(GraphInstanceLock);
		const auto It = GraphInstances.Find(MakeGraphKey(Handle));
		return It != nullptr ? (*It) : nullptr;
	}

	void FLuminaAudioContext::ForgetGraphInstance(SAudioHandle Handle)
	{
		FScopeLock Lock(GraphInstanceLock);
		GraphInstances.Remove(MakeGraphKey(Handle));
	}

	int32 FLuminaAudioContext::GetGraphInstanceCount() const
	{
		FScopeLock Lock(GraphInstanceLock);
		return GraphInstances.Num();
	}

	void FLuminaAudioContext::SweepGraphInstances()
	{
		FScopeLock Lock(GraphInstanceLock);

		for (auto It = GraphInstances.begin(); It != GraphInstances.end();)
		{
			const uint32 Slot = (uint32)(It->Key & 0xFFFFFFFFull);
			const uint32 Generation = (uint32)(It->Key >> 32);

			if (Slot >= MaxVoiceSlots || SlotGeneration[Slot].load(Atomic::MemoryOrderRelaxed) != Generation)
			{
				It = GraphInstances.Remove(It);
			}
			else
			{
				++It;
			}
		}
	}

	bool FLuminaAudioContext::SetGraphFloatParameter(SAudioHandle Handle, const FName& Name, float Value)
	{
		const TSharedPtr<FAudioGraphInstance> Instance = FindGraphInstance(Handle);
		return Instance && Instance->SetFloatParameter(Name, Value);
	}

	bool FLuminaAudioContext::SetGraphIntParameter(SAudioHandle Handle, const FName& Name, int32 Value)
	{
		const TSharedPtr<FAudioGraphInstance> Instance = FindGraphInstance(Handle);
		return Instance && Instance->SetIntParameter(Name, Value);
	}

	bool FLuminaAudioContext::SetGraphBoolParameter(SAudioHandle Handle, const FName& Name, bool Value)
	{
		const TSharedPtr<FAudioGraphInstance> Instance = FindGraphInstance(Handle);
		return Instance && Instance->SetBoolParameter(Name, Value);
	}

	bool FLuminaAudioContext::TriggerGraphParameter(SAudioHandle Handle, const FName& Name)
	{
		const TSharedPtr<FAudioGraphInstance> Instance = FindGraphInstance(Handle);
		return Instance && Instance->TriggerParameter(Name);
	}

	float FLuminaAudioContext::GetGraphFloatOutput(SAudioHandle Handle, const FName& Name) const
	{
		const TSharedPtr<FAudioGraphInstance> Instance = FindGraphInstance(Handle);
		return Instance ? Instance->GetFloatOutput(Name) : 0.0f;
	}

	uint32 FLuminaAudioContext::GetGraphTriggerOutputCount(SAudioHandle Handle, const FName& Name) const
	{
		const TSharedPtr<FAudioGraphInstance> Instance = FindGraphInstance(Handle);
		return Instance ? Instance->GetTriggerOutputCount(Name) : 0;
	}

	void FLuminaAudioContext::StopSound(SAudioHandle Handle, EAudioStopMode Mode, float FadeSeconds)
	{
		if (Handle.IsValid())
		{
			PostToMixer(FAudioCommand::MakeStop(Handle, Mode, FadeSeconds));
		}
	}

	void FLuminaAudioContext::StopAllSounds(EAudioStopMode Mode, float FadeSeconds)
	{
		StopEpoch.fetch_add(1, Atomic::MemoryOrderRelaxed);
		PostToMixer(FAudioCommand::MakeStopAll(Mode, FadeSeconds));
	}

	void FLuminaAudioContext::SetVolume(SAudioHandle Handle, float Volume)
	{
		PostToMixer(FAudioCommand::MakeFloat(EAudioCommandType::SetVolume, Handle, Volume));
	}

	void FLuminaAudioContext::SetPitch(SAudioHandle Handle, float Pitch)
	{
		PostToMixer(FAudioCommand::MakeFloat(EAudioCommandType::SetPitch, Handle, Pitch));
	}

	void FLuminaAudioContext::SetLooping(SAudioHandle Handle, bool bLooping)
	{
		PostToMixer(FAudioCommand::MakeBool(EAudioCommandType::SetLooping, Handle, bLooping));
	}

	void FLuminaAudioContext::SetPosition(SAudioHandle Handle, FVector3 Position)
	{
		UpdateTracked(Handle, &Position, nullptr);
		PostToMixer(FAudioCommand::MakeVector(EAudioCommandType::SetPosition, Handle, Position));
	}

	void FLuminaAudioContext::SetVelocity(SAudioHandle Handle, FVector3 Velocity)
	{
		PostToMixer(FAudioCommand::MakeVector(EAudioCommandType::SetVelocity, Handle, Velocity));
	}

	void FLuminaAudioContext::SetDirection(SAudioHandle Handle, FVector3 Direction)
	{
		PostToMixer(FAudioCommand::MakeVector(EAudioCommandType::SetDirection, Handle, Direction));
	}

	void FLuminaAudioContext::SetAttenuation(SAudioHandle Handle, const SAudioAttenuation& Attenuation)
	{
		UpdateTracked(Handle, nullptr, &Attenuation);
		PostToMixer(FAudioCommand::MakeAttenuation(Handle, Attenuation));
	}

	void FLuminaAudioContext::SetMinMaxDistance(SAudioHandle Handle, float MinDistance, float MaxDistance)
	{
		PostToMixer(FAudioCommand::MakeFloat2(EAudioCommandType::SetMinMaxDistance, Handle, MinDistance, MaxDistance));
	}

	void FLuminaAudioContext::SetPan(SAudioHandle Handle, float Pan)
	{
		PostToMixer(FAudioCommand::MakeFloat(EAudioCommandType::SetPan, Handle, Pan));
	}

	void FLuminaAudioContext::SetPaused(SAudioHandle Handle, bool bPaused)
	{
		PostToMixer(FAudioCommand::MakeBool(EAudioCommandType::SetPaused, Handle, bPaused));
	}

	void FLuminaAudioContext::SetBus(SAudioHandle Handle, EAudioBus Bus)
	{
		PostToMixer(FAudioCommand::MakeSetBus(Handle, Bus));
	}

	void FLuminaAudioContext::SetPriority(SAudioHandle Handle, uint8 Priority)
	{
		PostToMixer(FAudioCommand::MakeSetPriority(Handle, Priority));
	}

	void FLuminaAudioContext::SetPropagation(SAudioHandle Handle, const FAudioPropagation& Propagation)
	{
		PostToMixer(FAudioCommand::MakePropagation(Handle, Propagation));
	}

	void FLuminaAudioContext::SetLowPassCutoff(SAudioHandle Handle, float CutoffHz)
	{
		PostToMixer(FAudioCommand::MakeFloat(EAudioCommandType::SetLowPassCutoff, Handle, CutoffHz));
	}

	void FLuminaAudioContext::SetHighPassCutoff(SAudioHandle Handle, float CutoffHz)
	{
		PostToMixer(FAudioCommand::MakeFloat(EAudioCommandType::SetHighPassCutoff, Handle, CutoffHz));
	}

	void FLuminaAudioContext::TrackVoice(SAudioHandle Handle, uint64 Owner, const SAudioPlayParams& Params)
	{
		const bool bTraced = Params.bSpatialized && Params.Occlusion.bEnabled && Params.Attenuation.Positioning == EAudioPositioning::Absolute;

		FScopeLock Lock(TracedLock);
		FTracedSlot& Slot = TracedSlots[Handle.Index];
		Slot.bTraced = bTraced;
		Slot.Voice.Handle = Handle;
		Slot.Voice.Owner = Owner;
		Slot.Voice.Position = Params.Position;
		Slot.Voice.SourceRadius = Params.Attenuation.SourceRadius;
		Slot.Voice.MaxDistance = Params.Attenuation.MaxDistance;
		Slot.Voice.Occlusion = Params.Occlusion;
		Slot.Voice.EmitterEntity = Params.EmitterEntity;
	}

	void FLuminaAudioContext::UpdateTracked(SAudioHandle Handle, const FVector3* Position, const SAudioAttenuation* Attenuation)
	{
		if (!Handle.IsValid() || Handle.Index >= MaxVoiceSlots)
		{
			return;
		}

		FScopeLock Lock(TracedLock);
		FTracedSlot& Slot = TracedSlots[Handle.Index];
		if (!Slot.bTraced || Slot.Voice.Handle.Generation != Handle.Generation)
		{
			return;
		}

		if (Position != nullptr)
		{
			Slot.Voice.Position = *Position;
		}
		if (Attenuation != nullptr)
		{
			Slot.Voice.SourceRadius = Attenuation->SourceRadius;
			Slot.Voice.MaxDistance = Attenuation->MaxDistance;
		}
	}

	void FLuminaAudioContext::GatherTracedVoices(uint64 Owner, TVector<FAudioTracedVoice>& OutVoices) const
	{
		OutVoices.Reset();

		FScopeLock Lock(TracedLock);
		for (uint32 i = 0; i < MaxVoiceSlots; ++i)
		{
			const FTracedSlot& Slot = TracedSlots[i];
			if (!Slot.bTraced || Slot.Voice.Owner != Owner)
			{
				continue;
			}

			if (SlotGeneration[i].load(Atomic::MemoryOrderRelaxed) != Slot.Voice.Handle.Generation
				|| SlotState[i].load(Atomic::MemoryOrderRelaxed) == (uint8)EAudioVoiceState::Free)
			{
				continue;
			}

			OutVoices.Add(Slot.Voice);
		}
	}

	bool FLuminaAudioContext::GetListenerPose(uint32 ListenerIndex, FVector3& OutPosition, FQuat& OutRotation) const
	{
		if (ListenerIndex >= FAudioMixer::MaxListeners)
		{
			return false;
		}

		FScopeLock Lock(TracedLock);
		const FListenerPose& Pose = ListenerPoses[ListenerIndex];
		OutPosition = Pose.Position;
		OutRotation = Pose.Rotation;
		return Pose.bSet;
	}

	void FLuminaAudioContext::FadeTo(SAudioHandle Handle, float Volume, float Seconds)
	{
		PostToMixer(FAudioCommand::MakeFloat2(EAudioCommandType::FadeTo, Handle, Volume, Seconds));
	}

	void FLuminaAudioContext::SeekToFrame(SAudioHandle Handle, uint64 Frame)
	{
		PostToMixer(FAudioCommand::MakeSeekToFrame(Handle, Frame));
	}

	EAudioVoiceState FLuminaAudioContext::GetVoiceState(SAudioHandle Handle) const
	{
		if (!Handle.IsValid() || Handle.Index >= MaxVoiceSlots)
		{
			return EAudioVoiceState::Free;
		}

		if (SlotGeneration[Handle.Index].load(Atomic::MemoryOrderRelaxed) != Handle.Generation)
		{
			return EAudioVoiceState::Free;
		}

		return (EAudioVoiceState)SlotState[Handle.Index].load(Atomic::MemoryOrderAcquire);
	}

	uint64 FLuminaAudioContext::GetPlaybackFrame(SAudioHandle Handle) const
	{
		if (!Handle.IsValid() || Handle.Index >= MaxVoiceSlots)
		{
			return 0;
		}

		if (SlotGeneration[Handle.Index].load(Atomic::MemoryOrderRelaxed) != Handle.Generation)
		{
			return 0;
		}

		return Mixer.GetSlotFrame(Handle.Index);
	}

	void FLuminaAudioContext::UpdateListener(uint32 ListenerIndex, FVector3 Position, FQuat Rotation, FVector3 Velocity)
	{
		// A silenced world keeps placing its own sounds, but the shared ears belong to the world being heard.
		if (!IsOwnerAudible(VoiceOwner.load(Atomic::MemoryOrderRelaxed)))
		{
			return;
		}
		if (ListenerIndex < FAudioMixer::MaxListeners)
		{
			FScopeLock Lock(TracedLock);
			ListenerPoses[ListenerIndex] = FListenerPose{ Position, Rotation, true };
		}
		PostToMixer(FAudioCommand::MakeUpdateListener(ListenerIndex, Position, Rotation, Velocity));
	}

	void FLuminaAudioContext::SetListenerEnabled(uint32 ListenerIndex, bool bEnabled)
	{
		if (!IsOwnerAudible(VoiceOwner.load(Atomic::MemoryOrderRelaxed)))
		{
			return;
		}
		PostToMixer(FAudioCommand::MakeSetListenerEnabled(ListenerIndex, bEnabled));
	}

	void FLuminaAudioContext::FDeviceRouter::RenderAudio(float* OutInterleaved, uint32 FrameCount)
	{
		// Counted before the flag is read, so BeginOfflineRender can wait out a call already inside the mixer.
		InsideRender.fetch_add(1);
		if (bOffline.load())
		{
			std::memset(OutInterleaved, 0, (size_t)FrameCount * Mixer->GetChannelCount() * sizeof(float));
		}
		else
		{
			Mixer->RenderAudio(OutInterleaved, FrameCount);
		}
		InsideRender.fetch_sub(1);
	}

	bool FLuminaAudioContext::BeginOfflineRender(uint32& OutSampleRate, uint32& OutChannels)
	{
		if (!Mixer.IsInitialized() || Router.bOffline.exchange(true))
		{
			return false;
		}
		while (Router.InsideRender.load() != 0)
		{
			std::this_thread::yield();
		}
		OutSampleRate = Mixer.GetSampleRate();
		OutChannels = Mixer.GetChannelCount();
		return true;
	}

	uint32 FLuminaAudioContext::RenderOffline(float* OutInterleaved, uint32 FrameCount)
	{
		if (!Router.bOffline.load() || FrameCount == 0)
		{
			return 0;
		}
		Mixer.RenderAudio(OutInterleaved, FrameCount);
		return FrameCount;
	}

	void FLuminaAudioContext::EndOfflineRender()
	{
		Router.bOffline.store(false);
	}

	void FLuminaAudioContext::SetSuspended(bool bInSuspended)
	{
		if (bSuspended.exchange(bInSuspended, Atomic::MemoryOrderAcqRel) == bInSuspended)
		{
			return;
		}

		if (!Device)
		{
			return;
		}

		// Voices keep their state; only the endpoint stops, so playback resumes where it left off.
		if (bInSuspended)
		{
			Device->Stop();
		}
		else
		{
			Device->Start();
		}
	}

	void FLuminaAudioContext::SetMaxVoiceCount(uint32 MaxVoices)
	{
		const uint32 Clamped = Math::Clamp(MaxVoices, 1u, MaxVoiceSlots);
		MaxActiveVoices.store(Clamped, Atomic::MemoryOrderRelaxed);
	}

	void FLuminaAudioContext::ApplyDeviceConfig(uint32 SampleRate, uint32 Channels, uint32 PeriodFrames)
	{
		PendingSampleRate.store(SampleRate, Atomic::MemoryOrderRelaxed);
		PendingChannels.store(Channels, Atomic::MemoryOrderRelaxed);
		PendingPeriodFrames.store(PeriodFrames, Atomic::MemoryOrderRelaxed);
		bDeviceConfigDirty.store(true, Atomic::MemoryOrderRelease);
	}

	FAudioDeviceInfo FLuminaAudioContext::GetDeviceInfo() const
	{
		FAudioDeviceInfo Info;
		Info.SampleRate    = Mixer.GetSampleRate();
		Info.Channels      = Mixer.GetChannelCount();
		Info.PeriodFrames  = Device ? Device->GetPeriodFrames() : 0;
		Info.ListenerCount = FAudioMixer::MaxListeners;
		return Info;
	}

	TSharedPtr<FProceduralAudioStream> FLuminaAudioContext::CreateProceduralStream(uint32 SampleRate, uint32 ChannelCount, uint32 BufferFrames)
	{
		return MakeShared<FProceduralAudioStream>(SampleRate, ChannelCount, BufferFrames);
	}
}
