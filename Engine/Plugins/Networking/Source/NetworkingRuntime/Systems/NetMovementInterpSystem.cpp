#include "RuntimePCH.h"
#include "Systems/NetMovementInterpSystem.h"
#include "World/ECS/Registry.h"

#include "World/Entity/Systems/SystemContext.h"
#include "Config/NetworkSettings.h"
#include "Core/Object/ObjectCore.h"
#include "World/Entity/EntityUtils.h"
#include "Components/RepTransformComponent.h"
#include "Components/NetworkComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/AudioSystem.h"
#include "World/Entity/Systems/EntityScriptSystem.h"

namespace Lumina
{
    void CNetMovementInterpSystem::Configure()
    {
        RequireUpdate(EUpdateStage::PostPhysics);
        // Remote entities are placed before anything reads where they are this frame.
        RunsBefore<CAudioSystem, CEntityScriptSystem>();
    }

    void CNetMovementInterpSystem::OnUpdate(const SSystemContext& Context)
    {
        if (!Clock->bNetworked)
        {
            return;
        }

        //~ Rate-matching avoids the saw-tooth an offset EMA gives on a bursty send cadence.
        const CNetworkSettings* Settings = GetDefault<CNetworkSettings>();
        const double InterpDelay     = Settings ? static_cast<double>(Settings->InterpDelay) : CNetworkSettings::kDefaultInterpDelay;
        const bool   bExtrapolate    = Settings ? Settings->bEnableExtrapolation : CNetworkSettings::kDefaultEnableExtrapolation;
        const double MaxExtrap       = Settings ? static_cast<double>(Settings->MaxExtrapolation) : CNetworkSettings::kDefaultMaxExtrapolation;
        const double BufferIntervals = Settings ? static_cast<double>(Settings->InterpBufferIntervals) : CNetworkSettings::kDefaultInterpBufferIntervals;
        const float  TeleportDistance = Settings ? Settings->TeleportDistance : CNetworkSettings::kDefaultTeleportDistance;

        // Tracks the offset with a gentle EMA so RenderTime stays behind the newest server time.
        FNetInterpClock& State = *Clock;
        const double Dt = Context.GetDeltaTime();
        if (!State.bInitialized)
        {
            State.ServerPlaybackTime = State.LatestServerTime;
            State.bInitialized       = true;
        }
        else
        {
            State.ServerPlaybackTime += Dt;
            const double Error = State.LatestServerTime - State.ServerPlaybackTime;
            if (Error > 0.5 || Error < -0.5)
            {
                State.ServerPlaybackTime = State.LatestServerTime; // join / big hitch -> resync
            }
            else
            {
                const double Rate = Dt * 4.0; // close drift over ~0.25s
                State.ServerPlaybackTime += Error * (Rate < 1.0 ? Rate : 1.0);
            }
        }

        // The per-entity interp delay is subtracted in the parallel body so each proxy stays behind its OWN rate.
        const double ServerRenderNow = State.ServerPlaybackTime;

        Proxies.ParallelForEach([&](ECS::FEntity Entity, ECS::TMut<FRepTransform> RepMut, ECS::TMut<STransformComponent> Transform, const SNetworkComponent& Net)
        {
            const FRepTransform& Rep = RepMut.Get();
            // An AutonomousProxy is locally controlled, and an empty ring has no data yet.
            if (Rep.Ring.Count == 0 || Net.LocalRole == ENetRole::AutonomousProxy)
            {
                return;
            }

            // Eased over time, so a tier change ramps the delay rather than rewinding the render clock.
            const double Interval = Rep.Ring.AverageInterval();
            double TargetDelay = InterpDelay;
            if (Interval > 0.0 && BufferIntervals * Interval > TargetDelay)
            {
                TargetDelay = BufferIntervals * Interval;
            }
            RepMut.SetIfChanged(&FRepTransform::SmoothedInterpDelay, Rep.EasedInterpDelay(TargetDelay, Dt));
            const double RenderTime = ServerRenderNow - Rep.SmoothedInterpDelay;

            FVector3 Pos;
            FQuat    Rot;
            FVector3 Velocity;
            Rep.Ring.Evaluate(RenderTime, Pos, Rot, Velocity, bExtrapolate, MaxExtrap, TeleportDistance);

            // The host's own motion and movement state at the rendered time, since a difference per physics step reads zero on a frame that steps twice.
            if (const SCharacterMovementComponent* Mover = Movers.TryGetUntracked<SCharacterMovementComponent>(Entity))
            {
                const uint8 MoveState = Rep.Ring.MoveStateAt(RenderTime);
                const bool  bGrounded = (MoveState & FNetCharacterMoveState::Grounded) != 0;
                const bool  bCrouched = (MoveState & FNetCharacterMoveState::Crouched) != 0;
                const int32 JumpCount = FNetCharacterMoveState::JumpCountOf(MoveState);
                // The first state only primes the character, so a proxy that appears grounded or mid-jump raises nothing.
                const bool bLanded = Rep.bMoveStateApplied && bGrounded && !Mover->bGrounded;
                const bool bJumped = Rep.bMoveStateApplied && JumpCount > Mover->JumpCount;
                RepMut.SetIfChanged(&FRepTransform::bMoveStateApplied, true);
                if (bLanded || bJumped)
                {
                    FScopeLock Lock(MoveEventLock);
                    if (bLanded)
                    {
                        SCharacterLandedEvent& Event = Landings.EmplaceGetRef();
                        Event.Entity      = Entity;
                        Event.ImpactSpeed = Math::Max(-Mover->Velocity.y, 0.0f);
                    }
                    if (bJumped)
                    {
                        SCharacterJumpedEvent& Event = Jumps.EmplaceGetRef();
                        Event.Entity    = Entity;
                        Event.JumpCount = JumpCount;
                        Event.Velocity  = Velocity;
                    }
                }
                if (Mover->Velocity != Velocity || Mover->bGrounded != bGrounded || Mover->bWantsToCrouch != bCrouched || Mover->JumpCount != JumpCount)
                {
                    // Crouch is asked for rather than set, so the physics step resizes the capsule as it does on the host.
                    SCharacterMovementComponent& Movement = *Movers.TryGet<SCharacterMovementComponent>(Entity);
                    Movement.Velocity       = Velocity;
                    Movement.bGrounded      = bGrounded;
                    Movement.bWantsToCrouch = bCrouched;
                    Movement.JumpCount      = JumpCount;
                }
            }

            // Scale isn't interpolated; apply the latest replicated value, else keep the local scale.
            const STransformComponent& T = Transform.Get();
            const FVector3 Scale = Rep.bHasScale ? Rep.CurrentScaleQ.ToVector(NetQuantize::ScaleQuantum)
                                                 : T.GetScale();
            // A settled proxy would otherwise queue a transform resolve every frame for a pose that did not move.
            if (Pos == T.GetLocation() && Rot == T.GetRotation() && Scale == T.GetScale())
            {
                return;
            }
            Transform->SetLocation(Pos);
            Transform->SetRotation(Rot);
            Transform->SetScale(Scale);
        }, 16u);

        if (!Landings.IsEmpty())
        {
            Landed.Send(TSpan<const SCharacterLandedEvent>(Landings.GetData(), Landings.Num()));
            Landings.Reset();
        }
        if (!Jumps.IsEmpty())
        {
            Jumped.Send(TSpan<const SCharacterJumpedEvent>(Jumps.GetData(), Jumps.Num()));
            Jumps.Reset();
        }
    }
}
