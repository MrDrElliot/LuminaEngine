#include "RuntimePCH.h"

#include "World/Subsystems/PerceptionSubsystem.h"

#include "AI/Perception/PerceptionWorldState.h"
#include "Physics/PhysicsScene.h"
#include "Physics/Ray/RayCast.h"
#include "World/Entity/Components/AIStimuliSourceComponent.h"
#include "World/Entity/Components/PerceptionComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/World.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    namespace
    {
        // Null when the perceiver has no perception component or does not remember the target.
        const FPerceivedTarget* PerceivedOf(CWorld* World, ECS::FEntity Perceiver, ECS::FEntity Target)
        {
            const SPerceptionComponent* Perception = World != nullptr ? World->TryGetComponent<ECS::Read<SPerceptionComponent>>(Perceiver) : nullptr;
            const int32 Index = Perception != nullptr ? Perception->Find(Target) : Constants::kIndexNone;
            return Index >= 0 ? &Perception->PerceivedTargets[Index] : nullptr;
        }
    }

    void CPerceptionSubsystem::GetPerceivedTargets(ECS::FEntity Perceiver,
        TVector<ECS::FEntity>& Out)
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return;
        }

        const SPerceptionComponent* Perception = World->TryGetComponent<ECS::Read<SPerceptionComponent>>(Perceiver);
        if (Perception == nullptr)
        {
            return;
        }

        for (int32 Index = 0; Index < Perception->PerceivedCount; ++Index)
        {
            Out.Add(Perception->PerceivedTargets[Index].Target);
        }
    }

    bool CPerceptionSubsystem::CanSense(ECS::FEntity Perceiver, ECS::FEntity Target,
        EAISenseChannel Senses)
    {
        const FPerceivedTarget* Perceived = PerceivedOf(GetWorld(), Perceiver, Target);
        return Perceived != nullptr && (Perceived->ActiveSenses & (uint8)Senses) != 0;
    }

    SNavPoint CPerceptionSubsystem::GetLastKnownLocation(ECS::FEntity Perceiver,
        ECS::FEntity Target)
    {
        SNavPoint Result;
        if (const FPerceivedTarget* Perceived = PerceivedOf(GetWorld(), Perceiver, Target))
        {
            Result.bFound = true;
            Result.Point = Perceived->LastKnownLocation;
        }
        return Result;
    }

    float CPerceptionSubsystem::GetTimeSinceSensed(ECS::FEntity Perceiver, ECS::FEntity Target)
    {
        const FPerceivedTarget* Perceived = PerceivedOf(GetWorld(), Perceiver, Target);
        return Perceived != nullptr ? Perceived->TimeSinceLastSensed : -1.0f;
    }

    float CPerceptionSubsystem::GetPerceivedStrength(ECS::FEntity Perceiver, ECS::FEntity Target)
    {
        const FPerceivedTarget* Perceived = PerceivedOf(GetWorld(), Perceiver, Target);
        return Perceived != nullptr ? Perceived->LastStrength : 0.0f;
    }

    ECS::FEntity CPerceptionSubsystem::GetClosestPerceivedTarget(ECS::FEntity Perceiver)
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return ECS::NullEntity;
        }
        const SPerceptionComponent* Comp = World->TryGetComponent<ECS::Read<SPerceptionComponent>>(Perceiver);
        return Comp != nullptr ? Comp->GetClosestPerceivedTarget() : ECS::NullEntity;
    }

    bool CPerceptionSubsystem::HasLineOfSight(ECS::FEntity From, ECS::FEntity To)
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return false;
        }

        Physics::IPhysicsScene* Scene = World->GetPhysicsScene();
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (Scene == nullptr || !Registry.HasAll<STransformComponent>(From) || !Registry.HasAll<STransformComponent>(To))
        {
            return false;
        }

        FVector3 Start = ECS::Utils::ComputeWorldTransform(Registry, From).GetLocation();
        FVector3 End = ECS::Utils::ComputeWorldTransform(Registry, To).GetLocation();
        if (const SPerceptionComponent* Comp = Registry.TryGet<ECS::Read<SPerceptionComponent>>(From))
        {
            Start = Start + Comp->EyeOffset;
        }
        if (const SAIStimuliSourceComponent* Source = Registry.TryGet<ECS::Read<SAIStimuliSourceComponent>>(To))
        {
            End = End + Source->SightTargetOffset;
        }

        if (IsVeiled(Start, End))
        {
            return false;
        }

        SRayCastSettings Ray;
        Ray.Start = Start;
        Ray.End = End;
        Ray.LayerMask = ECollisionProfiles::Static | ECollisionProfiles::Dynamic;
        const ECS::FEntity FromBody = From;
        if (FromBody != ECS::NullEntity)
        {
            Ray.IgnoreEntities.Add(FromBody);
        }

        const TOptional<SRayResult> Hit = Scene->CastRay(Ray);
        return !Hit.IsSet() || Hit->Entity == To.Value;
    }

    bool CPerceptionSubsystem::IsVeiled(const FVector3& From, const FVector3& To)
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return false;
        }
        for (const ECS::FEntity Entity : World->View<ECS::Read<SSightVeilComponent>>())
        {
            const SSightVeilComponent& Veil = World->GetComponent<ECS::Read<SSightVeilComponent>>(Entity);
            if (FSightVeil{ World->GetEntityTransform(Entity).GetLocation(), Veil.Radius, Veil.SeenThrough }.Hides(From, To))
            {
                return true;
            }
        }
        return false;
    }

    void CPerceptionSubsystem::ReportNoise(FVector3 Location, float Loudness,
        ECS::FEntity Instigator)
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return;
        }
        FAIStimulusEvent Event;
        Event.Sense = EAISenseChannel::Hearing;
        Event.Instigator = Instigator;
        Event.Target = ECS::NullEntity;
        Event.Location = Location;
        Event.Strength = Loudness;
        Perception::EnqueueStimulus(Perception::GetOrCreateState(World->GetEntityRegistry()), Event);
    }

    void CPerceptionSubsystem::ReportDamage(ECS::FEntity Victim, ECS::FEntity Instigator,
        FVector3 HitLocation, float Amount)
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return;
        }
        FAIStimulusEvent Event;
        Event.Sense = EAISenseChannel::Damage;
        Event.Instigator = Instigator;
        Event.Target = Victim;
        Event.Location = HitLocation;
        Event.Strength = Amount;
        Perception::EnqueueStimulus(Perception::GetOrCreateState(World->GetEntityRegistry()), Event);
    }

    void CPerceptionSubsystem::RegisterSource(ECS::FEntity Entity,
        const FName& AffiliationTag, EAISenseChannel Senses)
    {
        CWorld* World = GetWorld();
        if (World == nullptr || !World->IsValidEntity(Entity))
        {
            return;
        }
        SAIStimuliSourceComponent& Source = World->GetOrEmplaceComponent<SAIStimuliSourceComponent>(Entity);
        if ((uint8)Senses != 0)
        {
            Source.RegisteredSenses = Senses;
        }
        if (!AffiliationTag.IsNone())
        {
            SHierarchicalTag Tag;
            Tag.TagName = AffiliationTag;
            Source.AffiliationTags.AddTag(Tag);
        }
    }

    void CPerceptionSubsystem::AddDetectableTag(ECS::FEntity Perceiver, const FName& Tag)
    {
        CWorld* World = GetWorld();
        if (World == nullptr || Tag.IsNone() || !World->IsValidEntity(Perceiver))
        {
            return;
        }
        SHierarchicalTag Detectable;
        Detectable.TagName = Tag;
        World->GetOrEmplaceComponent<SPerceptionComponent>(Perceiver).DetectableTags.AddTag(Detectable);
    }
}
