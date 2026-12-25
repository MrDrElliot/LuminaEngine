#include "InteractionFocusSystem.h"

#include "Core/Math/Math.h"
#include "Input/InputQuery.h"
#include "World/Entity/Components/InputComponent.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/Subsystems/NetSubsystem.h"
#include "World/Subsystems/PhysicsSubsystem.h"
#include "World/World.h"
#include "World/WorldTypes.h"

namespace Lumina
{
    namespace
    {
        // A body this close to a target can use it whichever way it faces.
        constexpr float kUnderfoot = 0.7f;

        // What a meter costs a target against being nearer the middle of the view.
        constexpr float kFacingPerMeter = 0.05f;

        // A hit this close short of the aimed point is what the target rests on, not something in front of it.
        constexpr float kSightSlack = 0.35f;

        FVector3 AimPoint(const SInteractionTargetComponent& Target, const SGlobalTransformComponent& Transform)
        {
            return Transform.GetLocation() + Transform.Transform.TransformDirection(Target.Offset);
        }

        float ReachOf(const SInteractionFocusComponent& Focus, const SInteractionTargetComponent& Target)
        {
            return Target.Range > 0.0f ? Target.Range : Focus.Range;
        }
    }

    void CInteractionFocusSystem::Configure()
    {
        RequireUpdate(EUpdateStage::PostPhysics);
        ExcludeFromHasWork(Targets);
    }

    void CInteractionFocusSystem::OnExclusiveUpdate(const SExclusiveContext& Context)
    {
        if (Context.GetWorldType() == EWorldType::Editor)
        {
            return;
        }

        CWorld& World = *Context.GetWorld();
        for (const ECS::FEntity Viewer : Players.Collect())
        {
            if (World.GetNet()->IsOwner(Viewer))
            {
                UpdateFocus(World, Viewer);
            }
        }
    }

    void CInteractionFocusSystem::UpdateFocus(CWorld& World, ECS::FEntity Viewer)
    {
        SInteractionFocusComponent& Focus = Players.Get<SInteractionFocusComponent>(Viewer);
        const SInputComponent* Listening = std::as_const(World).TryGetComponent<SInputComponent>(Viewer);
        const bool bLooking = Focus.bEnabled && (Listening == nullptr || Listening->bEnabled);
        const ECS::FEntity Found = bLooking ? FindTarget(World, Viewer, Focus) : ECS::NullEntity;

        const bool bSameTarget = Found == Focus.Target;
        Focus.Target = Found;
        Focus.HoldFraction = 0.0f;

        const SInteractionTargetComponent* Target = Targets.TryGet<SInteractionTargetComponent>(Found);
        if (Target == nullptr)
        {
            Focus.Prompt = FString();
            Focus.bHolding = false;
            return;
        }
        Focus.Prompt = Target->Prompt;
        Focus.PromptLocation = AimPoint(*Target, Targets.Get<SGlobalTransformComponent>(Found));

        const SInputActionState& Press = Input::GetActionState(&World, Focus.Action);
        Focus.bHolding = Press.IsPressed() || (Focus.bHolding && bSameTarget && Press.IsDown());
        if (!Focus.bHolding)
        {
            return;
        }
        if (Press.HeldTime < Target->HoldSeconds)
        {
            Focus.HoldFraction = Press.HeldTime / Target->HoldSeconds;
            return;
        }

        Focus.bHolding = false;
        SInteractionEvent Event;
        Event.Entity = Found;
        Event.Instigator = Viewer;
        Interactions.Send(Event);
    }

    ECS::FEntity CInteractionFocusSystem::FindTarget(CWorld& World, ECS::FEntity Viewer, const SInteractionFocusComponent& Focus) const
    {
        CPhysicsSubsystem& Physics = *World.GetPhysics();
        const FTransform Body = World.GetEntityTransform(Viewer);
        const FVector3 Reach = Body.GetLocation() + FVector3(0.0f, Focus.ReachHeight, 0.0f);
        const bool bByView = Focus.Aim == EInteractionAim::View;

        FVector3 Eye = Reach;
        FVector3 Look = Math::Normalize(Math::Flat(Body.GetForward()));
        if (bByView)
        {
            const ECS::FEntity Camera = World.GetCamera()->GetActiveCameraEntity();
            if (!World.IsValidEntity(Camera))
            {
                return ECS::NullEntity;
            }
            const FTransform View = World.GetEntityTransform(Camera);
            Eye = View.GetLocation();
            Look = View.GetForward();

            // Large targets are looked at far from their aim point, so the body under the crosshair wins outright.
            const SRayResult Hit = Physics.Raycast(Eye, Eye + Look * (Math::Distance(Eye, Reach) + Focus.Range), Viewer);
            const ECS::FEntity Looked = Hit.bHit ? TargetOwning(World, ECS::FEntity(Hit.Entity)) : ECS::NullEntity;
            const SInteractionTargetComponent* Target = Targets.TryGet<SInteractionTargetComponent>(Looked);
            if (Target != nullptr && Target->bEnabled && Math::Distance(Reach, Hit.Location) <= ReachOf(Focus, *Target))
            {
                return Looked;
            }
        }

        ECS::FEntity Best = ECS::NullEntity;
        int32 BestPriority = 0;
        float BestScore = 0.0f;
        Targets.View().ForEach([&](ECS::FEntity Entity, const SInteractionTargetComponent& Target, const SGlobalTransformComponent& Transform)
        {
            if (!Target.bEnabled || Entity == Viewer)
            {
                return;
            }

            const FVector3 Point = AimPoint(Target, Transform);
            const FVector3 Toward = bByView ? Point - Eye : Math::Flat(Point - Eye);
            const float Facing = Math::Dot(Math::Normalize(Toward), Look);
            if (Facing < Focus.MinFacing && (bByView || Math::Length(Toward) > kUnderfoot))
            {
                return;
            }

            const float ToBody = Physics.GetDistanceToEntity(Entity, Reach);
            const float Distance = ToBody >= 0.0f ? ToBody : Math::Distance(Reach, Point);
            if (Distance > ReachOf(Focus, Target))
            {
                return;
            }

            const float Score = bByView ? Facing - Distance * kFacingPerMeter : -Distance;
            if (!Best.IsNull() && (Target.Priority < BestPriority || (Target.Priority == BestPriority && Score <= BestScore)))
            {
                return;
            }

            if (Focus.bNeedsLineOfSight)
            {
                const SRayResult Hit = Physics.Raycast(Eye, Point, Viewer);
                if (Hit.bHit && Hit.Distance < Math::Distance(Eye, Point) - kSightSlack && TargetOwning(World, ECS::FEntity(Hit.Entity)) != Entity)
                {
                    return;
                }
            }

            Best = Entity;
            BestPriority = Target.Priority;
            BestScore = Score;
        });
        return Best;
    }

    ECS::FEntity CInteractionFocusSystem::TargetOwning(CWorld& World, ECS::FEntity Hit) const
    {
        while (!Hit.IsNull() && !Targets.Contains(Hit))
        {
            Hit = World.GetParent(Hit);
        }
        return Hit;
    }
}
