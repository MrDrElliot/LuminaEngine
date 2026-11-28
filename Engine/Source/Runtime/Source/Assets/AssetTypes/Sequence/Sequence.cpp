#include "RuntimePCH.h"
#include "World/ECS/Registry.h"
#include "Sequence.h"

#include "Assets/AssetTypes/Audio/AudioStream.h"
#include "Assets/AssetTypes/Audio/SoundBase.h"
#include "Core/Object/Cast.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Audio/AudioLibrary.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "World/World.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/CameraSystem.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    ECS::FEntity FSequenceEvalContext::Resolve(int32 BindingIndex) const
    {
        if (BoundEntities == nullptr || BindingIndex < 0 || BindingIndex >= BoundEntities->Num())
        {
            return ECS::NullEntity;
        }

        return (*BoundEntities)[BindingIndex];
    }

    bool FSequenceEvalContext::Crossed(float KeyTime) const
    {
        if (bStarted)
        {
            return KeyTime >= PreviousTime && KeyTime <= Time;
        }
        if (bWrapped)
        {
            return KeyTime > PreviousTime || KeyTime <= Time;
        }
        if (bJumped)
        {
            return false;
        }
        return KeyTime > PreviousTime && KeyTime <= Time;
    }

    FVector3 SSequenceVectorCurve::Evaluate(float Time) const
    {
        return FVector3(X.Evaluate(Time), Y.Evaluate(Time), Z.Evaluate(Time));
    }

    void SSequenceVectorCurve::UnwindAngles()
    {
        for (SCurve* Channel : { &X, &Y, &Z })
        {
            TVector<SCurveKey>& Keys = Channel->Curve.Keys;
            for (int32 Index = 1; Index < Keys.Num(); ++Index)
            {
                // Whole turns in one step, since stepping by 360 never moves a value too large for the step to register.
                const float Delta = Keys[Index].Value - Keys[Index - 1].Value;
                if (std::isfinite(Delta) && Math::Abs(Delta) > 180.0f)
                {
                    Keys[Index].Value -= std::round(Delta / 360.0f) * 360.0f;
                }
            }
        }
    }

    void CSequenceTrack_Transform::Evaluate(const FSequenceEvalContext& Context) const
    {
        const ECS::FEntity Entity = Context.Resolve(BindingIndex);
        if (Entity == ECS::NullEntity || Context.World == nullptr || !Context.World->IsValidEntity(Entity))
        {
            return;
        }

        const STransformComponent* Transform = Context.World->TryGetComponent<ECS::Read<STransformComponent>>(Entity);
        if (Transform == nullptr)
        {
            return;
        }

        // Each channel group is opt-in, so a track can drive rotation while gameplay keeps owning position.
        FTransform Local = Transform->LocalTransform;
        if (Location.bEnabled)
        {
            Local.SetLocation(Location.Evaluate(Context.Time));
        }

        if (Rotation.bEnabled)
        {
            Local.SetRotation(Math::FromYawFirstEuler(Math::Radians(Rotation.Evaluate(Context.Time))));
        }

        if (Scale.bEnabled)
        {
            Local.SetScale(Scale.Evaluate(Context.Time));
        }
        ECS::Utils::SetEntityLocalTransformIfChanged(Context.World->GetEntityRegistry(), Entity, Local);
    }

    int32 CSequenceTrack_CameraCut::FindCutAt(float Time) const
    {
        for (int32 i = 0; i < Cuts.Num(); ++i)
        {
            const SSequenceCameraCut& Cut = Cuts[i];
            if (Time >= Cut.StartTime && Time < Cut.EndTime)
            {
                return i;
            }
        }

        return Constants::kIndexNone;
    }

    void CSequenceTrack_CameraCut::Evaluate(const FSequenceEvalContext& Context) const
    {
        if (Context.World == nullptr)
        {
            return;
        }

        const int32 CutIndex = FindCutAt(Context.Time);
        if (CutIndex == Constants::kIndexNone)
        {
            return;
        }

        const ECS::FEntity Camera = Context.Resolve(Cuts[CutIndex].BindingIndex);
        if (Camera == ECS::NullEntity || !Context.World->IsValidEntity(Camera))
        {
            return;
        }

        if (Context.Instance != nullptr && !Context.Instance->bDriveCamera)
        {
            return;
        }

        // SetActiveCamera is a switch, so re-issuing it each frame would stomp anything that took the camera.
        if (Context.bJumped || FindCutAt(Context.PreviousTime) != CutIndex)
        {
            // A jump lands on the shot at once, since easing in from wherever the scrub was would show a blend never authored.
            const float Blend = Context.bJumped ? 0.0f : Cuts[CutIndex].BlendTime;
            Context.World->GetCamera()->SetActiveCamera(Camera, Blend);
        }
    }

    void CSequenceTrack_Event::Evaluate(const FSequenceEvalContext& Context) const
    {
        if (Context.Instance == nullptr)
        {
            return;
        }

        const ECS::FEntity Target = Context.Resolve(BindingIndex);
        for (const SSequenceEventKey& Key : Keys)
        {
            if (Context.Crossed(Key.Time))
            {
                SSequenceFiredEvent& Fired = Context.Instance->FiredEvents.EmplaceGetRef();
                Fired.Name    = Key.Name;
                Fired.Payload = Key.Payload;
                Fired.Time    = Key.Time;
                Fired.Target  = Target;
            }
        }
    }

    namespace
    {
        // Walks a dotted path of reflected fields from a component down to a leaf, stepping into nested structs.
        FProperty* ResolvePropertyPath(CStruct* Struct, void* Container, FStringView Path, void*& OutContainer)
        {
            while (Struct != nullptr && Container != nullptr && !Path.IsEmpty())
            {
                const int32 Dot = Path.Find('.');
                const FStringView Segment = Dot == Constants::kIndexNone ? Path : Path.Mid(0, Dot);
                FProperty* Property = Struct->GetProperty(FName(Segment));
                if (Property == nullptr)
                {
                    return nullptr;
                }

                if (Dot == Constants::kIndexNone)
                {
                    OutContainer = Container;
                    return Property;
                }

                if (!Property->IsA(EPropertyTypeFlags::Struct))
                {
                    return nullptr;
                }

                Container = Property->GetValuePtr<void>(Container);
                Struct = static_cast<FStructProperty*>(Property)->GetStruct();
                Path = Path.Mid(Dot + 1);
            }
            return nullptr;
        }
    }

    void CSequenceTrack_Property::Evaluate(const FSequenceEvalContext& Context) const
    {
        const ECS::FEntity Entity = Context.Resolve(BindingIndex);
        if (Entity == ECS::NullEntity || Context.World == nullptr || !Context.World->IsValidEntity(Entity) || PropertyPath.IsEmpty())
        {
            return;
        }

        const FComponentOps* Ops = FindComponentOps(ComponentType.ToString());
        if (Ops == nullptr)
        {
            return;
        }

        ECS::FRegistry& Registry = Context.World->GetEntityRegistry();
        void* Component = Ops->Get(Registry, Entity);
        if (Component == nullptr)
        {
            return;
        }

        void* Container = nullptr;
        FProperty* Property = ResolvePropertyPath(Ops->StaticStruct(), Component, FStringView(*PropertyPath, PropertyPath.Len()), Container);
        if (Property == nullptr)
        {
            return;
        }

        const float Value = Curve.Evaluate(Context.Time);
        if (Property->IsA(EPropertyTypeFlags::Float))
        {
            *Property->GetValuePtr<float>(Container) = Value;
        }
        else if (Property->IsA(EPropertyTypeFlags::Double))
        {
            *Property->GetValuePtr<double>(Container) = (double)Value;
        }
        else if (Property->IsA(EPropertyTypeFlags::Int32))
        {
            *Property->GetValuePtr<int32>(Container) = (int32)Math::Round(Value);
        }
        else if (Property->IsA(EPropertyTypeFlags::Bool))
        {
            *Property->GetValuePtr<bool>(Container) = Value >= 0.5f;
        }
        else
        {
            return;
        }

        // Systems that only react to changed components would otherwise never see a sequence move the value.
        Ops->Patch(Registry, Entity);
    }

    bool CSequenceTrack_Property::SampleValue(CWorld* World, ECS::FEntity Entity, float& OutValue) const
    {
        if (World == nullptr || Entity == ECS::NullEntity || !World->IsValidEntity(Entity) || PropertyPath.IsEmpty())
        {
            return false;
        }

        const FComponentOps* Ops = FindComponentOps(ComponentType.ToString());
        void* Component = Ops != nullptr ? Ops->GetUnmarked(World->GetEntityRegistry(), Entity) : nullptr;
        if (Component == nullptr)
        {
            return false;
        }

        void* Container = nullptr;
        FProperty* Property = ResolvePropertyPath(Ops->StaticStruct(), Component, FStringView(*PropertyPath, PropertyPath.Len()), Container);
        if (Property == nullptr)
        {
            return false;
        }

        if (Property->IsA(EPropertyTypeFlags::Float))       { OutValue = *Property->GetValuePtr<float>(Container); }
        else if (Property->IsA(EPropertyTypeFlags::Double)) { OutValue = (float)*Property->GetValuePtr<double>(Container); }
        else if (Property->IsA(EPropertyTypeFlags::Int32))  { OutValue = (float)*Property->GetValuePtr<int32>(Container); }
        else if (Property->IsA(EPropertyTypeFlags::Bool))   { OutValue = *Property->GetValuePtr<bool>(Container) ? 1.0f : 0.0f; }
        else
        {
            return false;
        }
        return true;
    }

    void CSequenceTrack_Audio::Evaluate(const FSequenceEvalContext& Context) const
    {
        if (Context.Instance == nullptr)
        {
            return;
        }

        // A scrub or a loop restarts the clips from wherever the playhead now is.
        if ((Context.bJumped && !Context.bStarted) || Context.bWrapped)
        {
            OnRelease(*Context.Instance, Context.World);
        }

        const ECS::FEntity Entity = Context.Resolve(BindingIndex);
        const STransformComponent* Transform = (Entity != ECS::NullEntity && Context.World != nullptr && Context.World->IsValidEntity(Entity))
            ? Context.World->TryGetComponent<ECS::Read<STransformComponent>>(Entity) : nullptr;

        for (int32 ClipIndex = 0; ClipIndex < Clips.Num(); ++ClipIndex)
        {
            const SSequenceAudioClip& Clip = Clips[ClipIndex];
            if (Clip.Sound == nullptr)
            {
                continue;
            }

            // A clip already started keeps playing, or waits with the sequence, and never starts twice.
            FSequenceInstance::FPlayingSound* Playing = nullptr;
            for (FSequenceInstance::FPlayingSound& Sound : Context.Instance->Sounds)
            {
                if (Sound.Track == this && Sound.ClipIndex == ClipIndex)
                {
                    Playing = &Sound;
                    break;
                }
            }
            if (Playing != nullptr)
            {
                if (Playing->bPaused != Context.bPaused)
                {
                    CAudioLibrary::SetPaused(Playing->Handle, Context.bPaused);
                    Playing->bPaused = Context.bPaused;
                }
                continue;
            }
            if (Context.bPaused)
            {
                continue;
            }

            // Without a known length only the moment the playhead crosses the start counts, since a finished clip must not replay.
            const float Offset = Context.Time - Clip.StartTime;
            const float Length = Clip.Sound->GetDuration() / Math::Max(Clip.Pitch, 0.01f);
            const bool bInside = Length > 0.0f ? (Offset >= 0.0f && Offset < Length) : Context.Crossed(Clip.StartTime);
            if (!bInside)
            {
                continue;
            }

            SAudioPlayParams Params = CAudioLibrary::DefaultPlayParams();
            Params.Volume = Clip.Volume;
            Params.Pitch = Clip.Pitch;
            Params.Bus = Clip.Bus;
            if (Transform != nullptr)
            {
                Params.bSpatialized = true;
                Params.Position = ECS::Utils::ComputeWorldTransform(Context.World->GetEntityRegistry(), Entity).GetLocation();
            }
            if (const CAudioStream* Stream = Cast<CAudioStream>(Clip.Sound.Get()); Stream != nullptr && Offset > 0.0f)
            {
                Params.StartFrame = (uint64)(Offset * Clip.Pitch * (float)Stream->SampleRate);
            }

            Context.Instance->Sounds.Emplace(this, CAudioLibrary::PlaySoundEx(Clip.Sound.Get(), Params), ClipIndex, false);
        }
    }

    void CSequenceTrack_Audio::OnRelease(FSequenceInstance& Instance, CWorld* World) const
    {
        for (int32 Index = 0; Index < Instance.Sounds.Num();)
        {
            if (Instance.Sounds[Index].Track == this)
            {
                CAudioLibrary::Stop(Instance.Sounds[Index].Handle, true, 0.3f);
                Instance.Sounds.RemoveAt(Index);
                continue;
            }
            ++Index;
        }
    }

    void CSequenceTrack_CameraShake::Evaluate(const FSequenceEvalContext& Context) const
    {
        if (Context.Instance == nullptr || Context.World == nullptr)
        {
            return;
        }

        ECS::FRegistry& Registry = Context.World->GetEntityRegistry();
        FSequenceInstance::FPlayingShake* Playing = nullptr;
        for (FSequenceInstance::FPlayingShake& Shake : Context.Instance->Shakes)
        {
            if (Shake.Track == this)
            {
                Playing = &Shake;
                break;
            }
        }

        if (Playing == nullptr)
        {
            SCameraShakeParams Params;
            Params.LocationAmplitude = LocationAmplitude;
            Params.RotationAmplitude = RotationAmplitude;
            Params.Frequency = Frequency;
            Params.Duration = 0.0f;
            Params.BlendInTime = 0.0f;
            Params.BlendOutTime = 0.3f;
            Context.Instance->Shakes.Emplace(this, CCameraSystem::PlayCameraShake(Registry, Params));
            Playing = &Context.Instance->Shakes.Last();
        }

        const float Scale = Intensity.Curve.Keys.IsEmpty() && !Intensity.bUseAsset ? 1.0f : Math::Max(Intensity.Evaluate(Context.Time), 0.0f);
        SCameraGlobalState* State = Registry.Ctx().Find<SCameraGlobalState>();
        if (State == nullptr)
        {
            return;
        }
        for (FCameraShakeInstance& Shake : State->Shakes)
        {
            if (Shake.Handle == Playing->Handle)
            {
                Shake.LocationAmplitude = LocationAmplitude * Scale;
                Shake.RotationAmplitude = RotationAmplitude * Scale;
                Shake.Frequency = Frequency;
                break;
            }
        }
    }

    void CSequenceTrack_CameraShake::OnRelease(FSequenceInstance& Instance, CWorld* World) const
    {
        for (int32 Index = 0; Index < Instance.Shakes.Num();)
        {
            if (Instance.Shakes[Index].Track == this)
            {
                if (World != nullptr)
                {
                    CCameraSystem::StopCameraShake(World->GetEntityRegistry(), Instance.Shakes[Index].Handle);
                }
                Instance.Shakes.RemoveAt(Index);
                continue;
            }
            ++Index;
        }
    }

    void CSequenceTrack_Fade::Evaluate(const FSequenceEvalContext& Context) const
    {
        if (Context.Instance == nullptr)
        {
            return;
        }

        const float Value = Math::Clamp(Amount.Evaluate(Context.Time), 0.0f, 1.0f);
        if (Value > Context.Instance->OverlayFade)
        {
            Context.Instance->OverlayFade      = Value;
            Context.Instance->OverlayFadeColor = Color;
        }
    }

    void CSequenceTrack_TimeDilation::Evaluate(const FSequenceEvalContext& Context) const
    {
        if (Context.World != nullptr)
        {
            Context.World->SetTimeDilation(Math::Max(Scale.Evaluate(Context.Time), 0.0f));
        }
    }

    void CSequenceTrack_TimeDilation::OnRelease(FSequenceInstance& Instance, CWorld* World) const
    {
        if (World != nullptr)
        {
            World->SetTimeDilation(Instance.PreviousTimeDilation);
        }
    }

    void CSequenceTrack_LookAt::Evaluate(const FSequenceEvalContext& Context) const
    {
        const ECS::FEntity Entity = Context.Resolve(BindingIndex);
        if (Context.World == nullptr || Entity == ECS::NullEntity || !Context.World->IsValidEntity(Entity))
        {
            return;
        }

        ECS::FRegistry& Registry = Context.World->GetEntityRegistry();
        if (!Registry.HasAll<STransformComponent>(Entity))
        {
            return;
        }

        FVector3 To = TargetOffset;
        if (TargetBindingIndex != Constants::kIndexNone)
        {
            const ECS::FEntity Target = Context.Resolve(TargetBindingIndex);
            if (Target == ECS::NullEntity || !Context.World->IsValidEntity(Target) || !Context.World->HasComponent<STransformComponent>(Target))
            {
                return;
            }
            To += ECS::Utils::ComputeWorldTransform(Registry, Target).GetLocation();
        }

        // An unkeyed weight means a plain aim, so the common case needs no keys at all.
        const float Amount = Weight.Curve.Keys.IsEmpty() && !Weight.bUseAsset ? 1.0f : Math::Clamp(Weight.Evaluate(Context.Time), 0.0f, 1.0f);
        FTransform World = ECS::Utils::ComputeWorldTransform(Registry, Entity);
        const FVector3 From = World.GetLocation();
        if (bAutoFocus)
        {
            if (SCameraComponent* Camera = Context.World->TryGetComponent<SCameraComponent>(Entity))
            {
                Camera->PostProcess.DepthOfFieldFocusDistance = Math::Max(Math::Length(To - From), 0.1f);
            }
        }
        if (Amount <= 0.0f || Math::LengthSquared(To - From) < 1e-6f)
        {
            return;
        }

        // The aim is a world rotation, so it is blended and written in world space and a parented camera aims true.
        const FQuat Aim = Math::FindLookAtRotation(To, From);
        World.SetRotation(Amount >= 1.0f ? Aim : Math::Slerp(World.GetRotation(), Aim, Amount));
        ECS::Utils::SetEntityWorldTransform(Registry, Entity, World);
    }

    void FSequenceInstance::Bind(const CSequence* Sequence, CWorld* World)
    {
        Release(World, true);

        if (Sequence == nullptr || World == nullptr)
        {
            return;
        }

        BoundEntities.Init(ECS::NullEntity, Sequence->Bindings.Num());
        PreviousCamera = World->GetCamera()->GetActiveCameraEntity();
        PreviousTimeDilation = World->GetTimeDilation();

        for (int32 i = 0; i < Sequence->Bindings.Num(); ++i)
        {
            const SSequenceBinding& Binding = Sequence->Bindings[i];

            if (Binding.Kind == ESequenceBindingKind::Camera)
            {
                const ECS::FEntity Camera = World->ConstructEntity(Binding.Name);
                World->GetOrEmplaceComponent<SCameraComponent>(Camera);
                BoundEntities[i] = Camera;
                SpawnedEntities.Add(Camera);
                continue;
            }

            if (Binding.Kind == ESequenceBindingKind::Spawn)
            {
                if (!Binding.SpawnPrefab.IsValid())
                {
                    continue;
                }

                const ECS::FEntity Spawned = Binding.SpawnPrefab->Instantiate(World);
                if (Spawned != ECS::NullEntity)
                {
                    BoundEntities[i] = Spawned;
                    SpawnedEntities.Add(Spawned);
                }
                continue;
            }

            auto View = World->View<SNameComponent>();
            for (ECS::FEntity Entity : View)
            {
                if (View.Get<SNameComponent>(Entity).Name == Binding.Name)
                {
                    BoundEntities[i] = Entity;
                    break;
                }
            }
        }

        // Spawned entities are destroyed outright, so there is nothing to put back for them.
        for (ECS::FEntity Entity : BoundEntities)
        {
            if (Entity == ECS::NullEntity || !World->IsValidEntity(Entity))
            {
                continue;
            }

            bool bSpawned = false;
            for (ECS::FEntity Other : SpawnedEntities)
            {
                if (Other == Entity)
                {
                    bSpawned = true;
                    break;
                }
            }

            if (bSpawned)
            {
                continue;
            }

            if (const STransformComponent* Transform = World->TryGetComponent<ECS::Read<STransformComponent>>(Entity))
            {
                FRestoreEntry Entry;
                Entry.Entity = Entity;
                Entry.Location = Transform->GetLocalLocation();
                Entry.Rotation = Transform->GetLocalRotation();
                Entry.Scale = Transform->GetLocalScale();
                RestoreState.Add(Entry);
            }
        }

        BoundSequence = Sequence;
        bBound = true;
    }

    void FSequenceInstance::Release(CWorld* World, bool bRestore)
    {
        if (World != nullptr && bBound)
        {
            if (BoundSequence != nullptr)
            {
                for (const TStrongObjectPtr<CSequenceTrack>& Track : BoundSequence->Tracks)
                {
                    if (Track.IsValid())
                    {
                        Track->OnRelease(*this, World);
                    }
                }
            }

            CCameraSystem::SetCinematicOverlay(World->GetEntityRegistry(), 0.0f, FVector3(0.0f), 0.0f);

            // Hands the view back when the sequence still owns it, so gameplay resumes on its own camera.
            const ECS::FEntity Active = World->GetCamera()->GetActiveCameraEntity();
            bool bOwnsView = false;
            for (ECS::FEntity Entity : BoundEntities)
            {
                bOwnsView |= Entity != ECS::NullEntity && Entity == Active;
            }
            if (bOwnsView && PreviousCamera != ECS::NullEntity && World->IsValidEntity(PreviousCamera))
            {
                World->GetCamera()->SetActiveCamera(PreviousCamera);
            }

            if (bRestore)
            {
                for (const FRestoreEntry& Entry : RestoreState)
                {
                    if (!World->IsValidEntity(Entry.Entity))
                    {
                        continue;
                    }

                    if (STransformComponent* Transform = World->TryGetComponent<STransformComponent>(Entry.Entity))
                    {
                        Transform->SetLocalLocation(Entry.Location);
                        Transform->SetLocalRotation(Entry.Rotation);
                        Transform->SetLocalScale(Entry.Scale);
                    }
                }
            }

            for (ECS::FEntity Spawned : SpawnedEntities)
            {
                if (World->IsValidEntity(Spawned))
                {
                    World->DestroyEntity(Spawned);
                }
            }
        }

        SpawnedEntities.Reset();
        BoundEntities.Reset();
        RestoreState.Reset();
        Sounds.Reset();
        Shakes.Reset();
        PreviousCamera = ECS::NullEntity;
        BoundSequence = nullptr;
        bBound = false;
    }

    void FSequenceInstance::Evaluate(const CSequence* Sequence, CWorld* World, float Time, float PreviousTime, bool bJumped, bool bStarted, bool bWrapped,
                                     bool bPaused)
    {
        if (Sequence == nullptr || World == nullptr || !bBound)
        {
            return;
        }

        FSequenceEvalContext Context;
        Context.World = World;
        Context.Sequence = Sequence;
        Context.Time = Time;
        Context.PreviousTime = PreviousTime;
        Context.BoundEntities = &BoundEntities;
        Context.bJumped = bJumped || bStarted || bWrapped;
        Context.bStarted = bStarted;
        Context.bWrapped = bWrapped;
        Context.bPaused = bPaused;
        Context.Instance = this;

        OverlayFade = 0.0f;
        Sequence->Evaluate(Context);
        CCameraSystem::SetCinematicOverlay(World->GetEntityRegistry(), OverlayFade, OverlayFadeColor, Sequence->LetterboxAspect);
    }

    int32 CSequence::GetFrameCount() const
    {
        return Math::Max(1, (int32)Math::Floor(Duration * (float)FrameRate + 0.5f));
    }

    float CSequence::FrameToTime(int32 Frame) const
    {
        return FrameRate > 0 ? (float)Frame / (float)FrameRate : 0.0f;
    }

    int32 CSequence::TimeToFrame(float Time) const
    {
        return (int32)Math::Floor(Time * (float)FrameRate + 0.5f);
    }

    float CSequence::SnapToFrame(float Time) const
    {
        return FrameToTime(TimeToFrame(Time));
    }

    void CSequence::Evaluate(const FSequenceEvalContext& Context) const
    {
        // Tracks run in their declared order, so a look-at aims from where the transform put the camera and cuts read both.
        TInlineVector<const CSequenceTrack*, 64> Ordered;
        for (const TStrongObjectPtr<CSequenceTrack>& Track : Tracks)
        {
            if (Track.IsValid() && Track->bEnabled)
            {
                Ordered.Add(Track.Get());
            }
        }

        Algo::StableSort(Ordered.begin(), Ordered.end(), [](const CSequenceTrack* A, const CSequenceTrack* B)
        {
            return A->GetEvaluationOrder() < B->GetEvaluationOrder();
        });

        for (const CSequenceTrack* Track : Ordered)
        {
            Track->Evaluate(Context);
        }
    }
}
